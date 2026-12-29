// Package engine owns one device's approved peers and private transfer spool.
// Its filesystem APIs are native-host only, never network RPC methods.
package engine

import (
	"bytes"
	"crypto/ed25519"
	"crypto/rand"
	"crypto/sha256"
	"crypto/tls"
	"crypto/x509"
	"crypto/x509/pkix"
	"encoding/hex"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"math/big"
	"net"
	"os"
	"path/filepath"
	"sort"
	"strconv"
	"strings"
	"sync"
	"time"
	"unicode"
	"unicode/utf8"
)

const MaxFile = 32 << 20
const maxBytes = 256 << 20
const maxItems = 128
const retention = 7 * 24 * time.Hour

var errFull = errors.New("收发箱容量不足")
var denied = errors.New("设备未授权、已停止或连接方式不匹配")

type Peer struct{ Pin, Mode, Address, Key, Grant, RemoteGrant, Phase string }

const (
	prepared  = "prepared-v3"  // the authenticated pair was recorded, not yet synchronized
	completed = "completed-v3" // local sync completed durably, not yet acknowledged by peer
	ready     = "ready-v3"     // explicit peer completion receipt received and recorded
)

func (p Peer) audience() string {
	if p.Phase != ready || p.RemoteGrant == "" {
		return ""
	}
	// Never promote pre-v3 queue entries, even if their old grant strings still match.
	return "v3:" + p.Pin + ":" + p.Grant + ":" + p.RemoteGrant
}

type binding struct{ pin, grant, remote string }
type problem struct {
	started time.Time
	message string
}
type EventTicket struct {
	run, revision uint64
	audience      []string
}

var errFirst = errors.New("尚未完成首次双端同步，不发送此前内容；连通后请重新复制")
var errChanged = errors.New("本次复制时的收件授权已失效，未发送；如需共享请重新复制")

type Item struct {
	last        map[string]deliveryResult // transient attempts, bounded by this item’s live recipients
	held        []string                  // failed cancellation writes: pause only these recipients until retry or reopen
	legacyBytes bool                      // parsed exact v3 disk format; never serialized or inferred from a peer

	ID, Name   string
	Size       int64
	Ref        *pathRef `json:",omitempty"`
	Snapshot   bool     `json:",omitempty"`
	LANOnly    bool     `json:",omitempty"` // absent on legacy entries: count conservatively against WAN
	Created    int64
	From       string   `json:",omitempty"` // authenticated sender of the first inbox copy
	Generation string   `json:",omitempty"` // local capture generation; never part of the v4 manifest
	Audience   []string `json:",omitempty"`
	Paused     []string `json:",omitempty"` // local outgoing grants withheld from offers
}
type config struct {
	MobileResume bool   `json:",omitempty"` // written only after mobile networking stops cleanly
	MobileIntent string `json:",omitempty"`
	Seed         []byte
	Peers        map[string]Peer
}
type Device struct {
	appDir, inDir     os.FileInfo // fixed private storage locations for this open lifetime
	desktopHost       bool
	mobileSession     string // unique to a foreground activation; never mirrored or persisted
	mobileStopPending bool
	mobileLive        bool // current foreground run consumed its restore record
	mu                sync.Mutex
	root, Pin, mirror string
	cfg               config
	cert              tls.Certificate
	on                bool
	epoch             uint64
	revision          uint64
	eventMessage      string
	eventRevision     uint64
	failures          map[string]problem
	remaining         map[string][2]int
	synced            map[string]time.Time
	probeReaders      int // aggregate open inbox files for bounded dedup probes
	probeAfter        map[string]string
	streams           map[string]*deliveryStream
	recent            []deliveryResult // bounded, local observations; never authority for delivery
	offering          map[string]bool
	transfers         map[string]int
	conns             map[net.Conn]binding
	stageBytes        int64
	stages            int
	entries           map[string]Item // keyed by direction + ID
}

func atom(path string, b []byte) error {
	f, e := os.CreateTemp(filepath.Dir(path), ".new-")
	if e != nil {
		return e
	}
	defer os.Remove(f.Name())
	if _, e = f.Write(b); e == nil {
		e = f.Sync()
	}
	ce := f.Close()
	if e != nil {
		return e
	}
	if ce != nil {
		return ce
	}
	return os.Rename(f.Name(), path)
}
func digest(b []byte) string { return fmt.Sprintf("%x", sha256.Sum256(b)) }
func validID(s string) bool {
	b, e := hex.DecodeString(s)
	return e == nil && len(b) == 32 && s == strings.ToLower(s)
}

// V2 wrote a nonempty list of local:remote grants, each 16 bytes in lowercase hex.
// Unknown and mixed audiences are not proof that an entire cached copy is obsolete.
func onlyV2Audience(aud []string) bool {
	for _, pair := range aud {
		if len(pair) != 65 || pair[32] != ':' || !validID(pair[:32]+pair[33:]) {
			return false
		}
	}
	return len(aud) > 0
}

const retiredV2 = ".retired-v2-"

func removeRetiredV2(path string) error {
	if err := os.RemoveAll(path); err != nil {
		return fmt.Errorf("清理旧版发件缓存 %s 失败；请检查存储权限后重开共享：%w", filepath.Base(path), err)
	}
	return nil
}
func Open(root string) (*Device, error) {
	if !filepath.IsAbs(root) {
		return nil, errors.New("需要应用专用存储")
	}
	d := &Device{root: root, failures: map[string]problem{}, remaining: map[string][2]int{}, synced: map[string]time.Time{}, probeAfter: map[string]string{}, streams: map[string]*deliveryStream{}, offering: map[string]bool{}, transfers: map[string]int{}, conns: map[net.Conn]binding{}, entries: map[string]Item{}}
	for _, dir := range []string{root, filepath.Join(root, "in"), filepath.Join(root, "out")} {
		if e := os.MkdirAll(dir, 0700); e != nil {
			return nil, e
		}
	}
	var err error
	d.appDir, err = os.Lstat(root)
	if err != nil || !d.appDir.IsDir() {
		return nil, errors.New("需要真实的应用专用目录")
	}
	d.inDir, err = os.Lstat(filepath.Join(root, "in"))
	if err != nil || !d.inDir.IsDir() {
		return nil, errors.New("收件箱必须是应用专用目录")
	}
	path := filepath.Join(root, "device.json")
	b, e := os.ReadFile(path)
	if os.IsNotExist(e) {
		d.cfg.Seed = make([]byte, 32)
		if _, e = rand.Read(d.cfg.Seed); e != nil {
			return nil, e
		}
		d.cfg.Peers = map[string]Peer{}
		if e = d.save(); e != nil {
			return nil, e
		}
	} else if e != nil {
		return nil, e
	} else if e = json.Unmarshal(b, &d.cfg); e != nil {
		return nil, e
	}
	if len(d.cfg.Seed) != 32 || d.cfg.Peers == nil {
		return nil, errors.New("设备配置损坏")
	}
	key := ed25519.NewKeyFromSeed(d.cfg.Seed)
	pub := key.Public().(ed25519.PublicKey)
	d.Pin = digest(pub)
	cert := &x509.Certificate{SerialNumber: big.NewInt(1), Subject: pkix.Name{CommonName: "Shiguang device"}, NotBefore: time.Now().Add(-24 * time.Hour), NotAfter: time.Now().AddDate(10, 0, 0), KeyUsage: x509.KeyUsageDigitalSignature}
	der, e := x509.CreateCertificate(rand.Reader, cert, cert, pub, key)
	if e != nil {
		return nil, e
	}
	d.cert = tls.Certificate{Certificate: [][]byte{der}, PrivateKey: key}
	for _, dir := range []string{"in", "out"} {
		base := filepath.Join(root, dir)
		if dir == "out" {
			info, err := os.Lstat(base)
			if err != nil {
				return nil, err
			}
			if !info.IsDir() {
				return nil, fmt.Errorf("发件缓存必须是应用专用目录：%s", base)
			}
		}
		ls, e := os.ReadDir(base)
		if e != nil {
			return nil, e
		}
		for _, f := range ls {
			if id, retired := strings.CutPrefix(f.Name(), retiredV2); dir == "out" && retired && validID(id) && f.IsDir() {
				if e := removeRetiredV2(filepath.Join(base, f.Name())); e != nil {
					return nil, e
				}
				continue
			}
			// Only the app-private, unpublished stage can remain after a crash.
			if f.IsDir() && strings.HasPrefix(f.Name(), ".stage-") {
				if e := os.RemoveAll(filepath.Join(base, f.Name())); e != nil {
					return nil, e
				}
				continue
			}
			if !f.IsDir() || !validID(f.Name()) {
				continue
			}
			var it Item
			b, e := os.ReadFile(filepath.Join(base, f.Name(), "meta"))
			if e != nil || json.Unmarshal(b, &it) != nil || it.ID != f.Name() || !validItem(it) {
				return nil, errors.New("共享存储索引损坏")
			}
			if dir == "out" && onlyV2Audience(it.Audience) {
				// Rename before unlinking meta or data. Even a partially removed
				// directory can then be recognized and retried on the next Open.
				retired := filepath.Join(base, retiredV2+it.ID)
				if e := os.Rename(filepath.Join(base, it.ID), retired); e != nil {
					return nil, fmt.Errorf("退役旧版发件缓存 %s 失败；请检查存储权限后重开共享：%w", it.ID, e)
				}
				if e := removeRetiredV2(retired); e != nil {
					return nil, e
				}
				continue
			}
			if dir == "out" {
				it.legacyBytes = isV3ByteRecord(filepath.Join(base, it.ID), it, b)
			}
			d.entries[dir+it.ID] = it
		}
	}
	d.prune()
	return d, nil
}
func (d *Device) save() error {
	b, e := json.Marshal(d.cfg)
	if e != nil {
		return e
	}
	if e := atom(filepath.Join(d.root, "device.json"), b); e != nil {
		return e
	}
	d.refreshMirror()
	return nil
}
func (d *Device) Active() bool { d.mu.Lock(); defer d.mu.Unlock(); return d.on }

// Caller holds mu. Other peers' sessions and previously captured events remain usable.
func (d *Device) invalidate(pin string) {
	d.revision++
	delete(d.probeAfter, pin)
	delete(d.synced, pin)
	delete(d.remaining, pin)
	delete(d.failures, pin)
	for c, b := range d.conns {
		if b.pin == pin {
			c.Close()
		}
	}
}
func (d *Device) enable(v bool) error {
	d.mu.Lock()
	defer d.mu.Unlock()
	d.on = v
	if !v {
		clear(d.synced)
		clear(d.remaining)
		d.epoch++
		d.revision++
		clear(d.failures)
		for c := range d.conns {
			c.Close()
		}
	}
	return nil
}
func addressOK(s string) bool {
	h, p, e := net.SplitHostPort(s)
	n, err := strconv.Atoi(p)
	ip, _ := literal(h)
	return e == nil && ip != nil && err == nil && n > 0 && n <= 65535
}
func (d *Device) Approve(p Peer) error {
	d.mu.Lock()
	defer d.mu.Unlock()
	if !d.on || !validID(p.Pin) || p.Pin == d.Pin || (!addressOK(p.Address) && !(p.Mode == "direct" && p.Address == "")) || (p.Mode != "lan" && p.Mode != "relay" && p.Mode != "direct") {
		return denied
	}
	if p.Mode == "lan" {
		host, _, _ := net.SplitHostPort(p.Address)
		if !onLAN(host) {
			return errors.New("不是本地子网地址，请选择公网直连并设置共享密钥")
		}
	}
	if p.Key != "" && !validID(p.Key) {
		return errors.New("共享密钥须为 64 位小写十六进制")
	}
	old, exists := d.cfg.Peers[p.Pin]
	if p.Key == "" && (p.Mode != "lan" || old.Key != "") {
		return errors.New("此连接要求共享密钥，不能降级")
	}
	if !exists && len(d.cfg.Peers) >= 32 {
		return errors.New("设备数已达上限")
	}
	// A changed key, mode or explicit address is a new configuration, not a
	// continuation of the previous success. Ignore all client-supplied internal fields.
	if exists && old.Key == p.Key && old.Mode == p.Mode && old.Address == p.Address {
		return nil
	}
	var token [16]byte
	if _, e := rand.Read(token[:]); e != nil {
		return e
	}
	p.Grant = hex.EncodeToString(token[:])
	p.RemoteGrant = ""
	p.Phase = ""
	d.cfg.Peers[p.Pin] = p
	if e := d.save(); e != nil {
		if exists {
			d.cfg.Peers[p.Pin] = old
		} else {
			delete(d.cfg.Peers, p.Pin)
		}
		return e
	}
	d.invalidate(p.Pin)
	return nil
}
func (d *Device) Revoke(pin string) error {
	d.mu.Lock()
	defer d.mu.Unlock()
	old, ok := d.cfg.Peers[pin]
	if !ok {
		return denied
	}
	delete(d.cfg.Peers, pin)
	if e := d.save(); e != nil {
		d.cfg.Peers[pin] = old
		return e
	}
	d.invalidate(pin)

	return nil
}
func has(list []string, s string) bool {
	for _, v := range list {
		if v == s {
			return true
		}
	}
	return false
}
func nameOK(s string) bool {
	if !utf8.ValidString(s) || len(s) == 0 || len(s) > 200 || strings.ContainsAny(s, `/\:*?"<>|`) || strings.HasPrefix(s, ".") || strings.TrimRight(s, " .") != s || strings.IndexFunc(s, func(r rune) bool { return unicode.IsControl(r) || unicode.In(r, unicode.Cf) }) >= 0 {
		return false
	}
	base := strings.ToUpper(strings.TrimRight(strings.SplitN(s, ".", 2)[0], " "))
	switch base {
	case "CON", "AUX", "NUL", "PRN", "CONIN$", "CONOUT$":
		return false
	}
	r := []rune(base)
	return !(len(r) == 4 && (strings.HasPrefix(base, "COM") || strings.HasPrefix(base, "LPT")) && strings.ContainsRune("0123456789¹²³", r[3]))
}
func validItem(it Item) bool {
	return validID(it.ID) && nameOK(it.Name) && it.Size >= 0
}
func contentID(name string, b []byte) string {
	h := sha256.New()
	io.WriteString(h, name)
	h.Write([]byte{0})
	h.Write(b)
	return hex.EncodeToString(h.Sum(nil))
}
func (d *Device) prune() {
	for k, it := range d.entries {
		if time.Since(time.Unix(it.Created, 0)) > retention {
			dir := "in"
			if strings.HasPrefix(k, "out") {
				dir = "out"
			}
			if os.RemoveAll(filepath.Join(d.root, dir, it.ID)) == nil {
				delete(d.entries, k)
			}
		}
	}
}

func (d *Device) captureLocked() EventTicket {
	t := EventTicket{run: d.epoch, revision: d.revision}
	if d.on {
		for _, p := range d.cfg.Peers {
			if a := p.audience(); a != "" {
				t.audience = append(t.audience, a)
			}
		}
	}
	return t
}
func (d *Device) Ticket() (EventTicket, bool) {
	d.mu.Lock()
	defer d.mu.Unlock()
	return d.captureLocked(), d.on && len(d.cfg.Peers) > 0
}
func (t EventTicket) Eligible() error {
	if len(t.audience) == 0 {
		return errFirst
	}
	return nil
}
func (d *Device) recipients(t EventTicket) ([]string, error) {
	if !d.on || t.run != d.epoch {
		return nil, denied
	}
	if e := t.Eligible(); e != nil {
		return nil, e
	}
	var aud []string
	for _, p := range d.cfg.Peers {
		if current := p.audience(); current != "" && has(t.audience, current) {
			aud = append(aud, current)
		}
	}
	if len(aud) == 0 {
		return nil, errChanged
	}
	return aud, nil
}
func (d *Device) publish(name string, b []byte) error {
	t, _ := d.Ticket()
	return d.outStream(t, name, bytes.NewReader(b), int64(len(b)), nil)
}
func (d *Device) PublishFile(path string) error { t, _ := d.Ticket(); return d.FileAt(t, path) }
func unchanged(a, b os.FileInfo) bool {
	return b != nil && b.Mode().IsRegular() && os.SameFile(a, b) && a.Size() == b.Size() && a.ModTime().Equal(b.ModTime())
}
func (d *Device) items(out bool) []Item {
	d.mu.Lock()
	defer d.mu.Unlock()
	d.prune()
	return d.list(out)
}
func (d *Device) list(out bool) []Item {
	v := []Item{}
	for k, it := range d.entries {
		if strings.HasPrefix(k, "out") == out && !d.retiredDesktop(k, it) {
			v = append(v, it)
		}
	}
	sort.Slice(v, func(i, j int) bool { return v[i].Created > v[j].Created })
	return v
}
func (d *Device) Export(id string) (string, error) {
	d.mu.Lock()
	defer d.mu.Unlock()
	d.prune()
	it, ok := d.entries["in"+id]
	if !ok {
		return "", denied
	}
	f, _, e := d.openPayload(it)
	if e != nil {
		return "", e
	}
	f.Close()
	// Keep the original name for native share sheets, separate directories for collisions.
	return filepath.Join(d.root, "in", it.ID, "payload", it.Name), nil
}
