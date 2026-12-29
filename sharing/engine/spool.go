package engine

import (
	"crypto/rand"
	"crypto/sha256"
	"encoding/hex"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"os"
	"path/filepath"
	"strings"
	"time"
)

const reserveSpace = 32 << 20

var errSpace = errors.New("本机收发箱可用磁盘空间不足")
var errWANSize = errors.New("公网直连和中继每项最多 32 MiB；没有可接收此文件的局域网设备")

// Reserve the full length before reading. Concurrent stages share a disk budget;
// external writers may still exhaust the filesystem, so all write/close errors matter.
func (d *Device) reserve(n int64) (func(), error) {
	d.mu.Lock()
	defer d.mu.Unlock()
	if d.stages >= 8 {
		return nil, errors.New("暂存区忙，请稍后重试")
	}
	free, e := freeBytes(d.root)
	if e != nil {
		return nil, e
	}
	if n < 0 || n > free-reserveSpace-d.stageBytes {
		return nil, errSpace
	}
	d.stages++
	d.stageBytes += n
	return func() { d.mu.Lock(); d.stages--; d.stageBytes -= n; d.mu.Unlock() }, nil
}

// stage is never visible to a reader. Hash the same chunks we write, including
// the original filename prefix used by v3 content IDs. No payload-sized allocations.
func (d *Device) stage(dir, name string, n int64, r io.Reader, check func() error, commit func(string, string, os.FileInfo) error) error {
	if !nameOK(name) || n < 0 {
		return errors.New("文件名或长度无效")
	}
	release, e := d.reserve(n)
	if e != nil {
		return e
	}
	defer release()
	if dir == "in" {
		r, e := d.inboxRoot()
		if e != nil {
			return e
		}
		r.Close()
	}
	tmp, e := os.MkdirTemp(filepath.Join(d.root, dir), ".stage-")
	if e != nil {
		return e
	}
	defer os.RemoveAll(tmp)
	path := filepath.Join(tmp, "data")
	if dir == "in" {
		p := filepath.Join(tmp, "payload")
		if e = os.Mkdir(p, 0700); e != nil {
			return e
		}
		path = filepath.Join(p, name)
	}
	f, e := os.OpenFile(path, os.O_WRONLY|os.O_CREATE|os.O_EXCL, 0600)
	if e != nil {
		return e
	}
	defer f.Close()
	h := sha256.New()
	io.WriteString(h, name)
	h.Write([]byte{0})
	buf := make([]byte, 64<<10)
	for left := n; left > 0; {
		if (n-left)%(8<<20) == 0 {
			free, err := freeBytes(d.root)
			if err != nil {
				return err
			}
			if free-reserveSpace < min(left, int64(8<<20)) {
				return errSpace
			}
		}
		if e = check(); e != nil {
			return e
		}
		count, e := io.ReadFull(r, buf[:min(left, int64(len(buf)))])
		if e != nil {
			return e
		}
		if _, e = f.Write(buf[:count]); e != nil {
			return fmt.Errorf("暂存文件写入失败，请检查磁盘空间：%w", e)
		}
		h.Write(buf[:count])
		left -= int64(count)
	}
	if e = f.Sync(); e != nil {
		return e
	}
	st, e := f.Stat()
	if e != nil {
		return e
	}
	if st.Size() != n {
		return io.ErrUnexpectedEOF
	}
	if e = f.Close(); e != nil {
		return e
	}
	return commit(tmp, hex.EncodeToString(h.Sum(nil)), st)
}

// V3 desktop bytes without a source cannot be offered. Exclude only the exact
// historical format, at desktop runtime. Keep the bytes and normal TTL: a mobile
// host opening its own store must not lose a valid v3 snapshot.
func (d *Device) retiredDesktop(key string, it Item) bool {
	return d.desktopHost && it.legacyBytes && strings.HasPrefix(key, "out")
}
func isV3ByteRecord(dir string, it Item, raw []byte) bool {
	if it.Ref != nil || it.Snapshot || it.LANOnly || it.Size > MaxFile || len(it.Audience) == 0 {
		return false
	}
	for _, a := range it.Audience {
		parts := strings.Split(a, ":")
		if len(parts) != 4 || parts[0] != "v3" || !validID(parts[1]) || len(parts[2]) != 32 || len(parts[3]) != 32 || !validID(parts[2]+parts[3]) {
			return false
		}
	}
	var fields map[string]json.RawMessage
	if json.Unmarshal(raw, &fields) != nil || len(fields) != 5 {
		return false
	}
	for _, k := range []string{"ID", "Name", "Size", "Created", "Audience"} {
		if _, ok := fields[k]; !ok {
			return false
		}
	}
	files, e := os.ReadDir(dir)
	if e != nil || len(files) != 2 {
		return false
	}
	for _, f := range files {
		if !f.Type().IsRegular() || (f.Name() != "meta" && f.Name() != "data") {
			return false
		}
	}
	st, e := os.Lstat(filepath.Join(dir, "data"))
	return e == nil && st.Mode().IsRegular() && st.Size() == it.Size
}
func (d *Device) activeCount() int {
	n := len(d.entries)
	if d.desktopHost {
		for k, it := range d.entries {
			if d.retiredDesktop(k, it) {
				n--
			}
		}
	}
	return n
}
func (d *Device) wanBytes() int64 {
	var used int64
	for k, it := range d.entries {
		if !it.LANOnly && !d.retiredDesktop(k, it) {
			if it.Size > maxBytes-used {
				return maxBytes
			}
			used += it.Size
		}
	}
	return used
}
func (d *Device) outPolicy(t EventTicket, n int64) (aud []string, lanOnly bool, err error) {
	all, e := d.recipients(t)
	if e != nil {
		return nil, false, e
	}
	lanOnly = true
	for _, p := range d.cfg.Peers {
		a := p.audience()
		if a == "" || !has(all, a) {
			continue
		}
		if p.Mode != "lan" {
			if n > MaxFile {
				continue
			}
			lanOnly = false
		}
		aud = append(aud, a)
	}
	if len(aud) == 0 {
		return nil, false, errWANSize
	}
	return
}
func (d *Device) outStream(t EventTicket, name string, r io.Reader, n int64, verify func() error) error {
	var revision uint64
	var checked bool
	check := func() error {
		d.mu.Lock()
		defer d.mu.Unlock()
		if checked && d.on && t.run == d.epoch && d.revision == revision {
			return nil
		}
		_, _, e := d.outPolicy(t, n)
		revision = d.revision
		checked = e == nil
		return e
	}
	if e := check(); e != nil {
		return e
	}
	return d.stage("out", name, n, r, check, func(tmp, id string, _ os.FileInfo) error {
		if verify != nil {
			if e := verify(); e != nil {
				return e
			}
		}
		d.mu.Lock()
		defer d.mu.Unlock()
		aud, lan, e := d.outPolicy(t, n)
		if e != nil {
			return e
		}
		return d.install("out", tmp, Item{ID: id, Name: name, Size: n, Audience: aud, Snapshot: true, LANOnly: lan})
	})
}

// Under mu. A LAN-only copy does not spend WAN quota. Adding WAN eligibility
// to an existing LAN copy spends quota exactly once, including after restart.
func (d *Device) install(dir, tmp string, it Item) error {
	return d.installWithProof(dir, tmp, it, nil)
}
func writeItemMeta(dir string, it Item) error {
	m, e := json.Marshal(it)
	if e != nil {
		return e
	}
	return atom(filepath.Join(dir, "meta"), m)
}
func (d *Device) installWithProof(dir, tmp string, it Item, p *inboxProof) error {
	d.prune()
	old, exists := d.entries[dir+it.ID]
	if !exists && tmp == "" {
		return errFull
	} // a metadata-only promotion must never create a payload
	charged := exists && !d.retiredDesktop(dir+it.ID, old)
	if !charged && d.activeCount() >= maxItems {
		return errFull
	}
	if charged && !old.LANOnly {
		it.LANOnly = false
	}
	if !it.LANOnly && (!charged || old.LANOnly) && (it.Size > MaxFile || it.Size > maxBytes-d.wanBytes()) {
		if dir != "out" {
			return errFull
		}
		// WAN budget is full. Keep any eligible LAN recipients, without making
		// this entry available to WAN now or after restart.
		var local []string
		for _, p := range d.cfg.Peers {
			if p.Mode == "lan" && p.audience() != "" && has(it.Audience, p.audience()) {
				local = append(local, p.audience())
			}
		}
		if len(local) == 0 {
			return errFull
		}
		it.Audience = local
		it.LANOnly = true
	}
	if exists && dir == "in" {
		return d.commitExisting(it, old, tmp, p)
	}
	it.Created = time.Now().Unix()
	if charged && dir == "out" {
		for _, p := range d.cfg.Peers {
			if a := p.audience(); a != "" && has(old.Audience, a) && !has(it.Audience, a) {
				it.Audience = append(it.Audience, a)
				if has(old.held, a) {
					it.held = append(it.held, a)
				}
				if has(old.Paused, a) {
					it.Paused = append(it.Paused, a)
				}
			}
		}
	}
	base := filepath.Join(d.root, dir, it.ID)
	if exists {
		tmp = base
	}
	if dir == "in" {
		return d.publishInbox(tmp, it, p)
	}
	it.Generation = rand.Text()
	if e := writeItemMeta(tmp, it); e != nil {
		return e
	}
	if !exists {
		if e := os.Rename(tmp, base); e != nil {
			return e
		}
	}
	if exists {
		d.interruptOld(old)
	}
	d.entries[dir+it.ID] = it
	return nil
}
