package engine

import (
	"bytes"
	"crypto/ed25519"
	"crypto/hmac"
	"crypto/sha256"
	"crypto/tls"
	"encoding/binary"
	"encoding/hex"
	"encoding/json"
	"errors"
	"io"
	"maps"
	"net"
	"os"
	"path/filepath"
	"sort"
	"time"
)

// Variable-length control frames are bounded independently of file payloads.
func send(w io.Writer, v any) error {
	b, e := json.Marshal(v)
	if e != nil {
		return e
	}
	if len(b) > 128<<10 {
		return denied
	}
	var h [4]byte
	binary.BigEndian.PutUint32(h[:], uint32(len(b)))
	if _, e = w.Write(h[:]); e != nil {
		return e
	}
	_, e = w.Write(b)
	return e
}
func recv(r io.Reader, v any) error {
	var h [4]byte
	if _, e := io.ReadFull(r, h[:]); e != nil {
		return e
	}
	n := binary.BigEndian.Uint32(h[:])
	if n > 128<<10 {
		return denied
	}
	b := make([]byte, n)
	if _, e := io.ReadFull(r, b); e != nil {
		return e
	}
	return json.Unmarshal(b, v)
}
func local(ip net.IP) bool {
	if ip.IsLoopback() {
		return true
	}
	if !ip.IsPrivate() && !ip.IsLinkLocalUnicast() {
		return false
	}
	for _, n := range interfaceNets() {
		if n.Contains(ip) {
			return true
		}
	}
	return false
}
func (d *Device) session(raw net.Conn, client bool, mode, expected, expectedGrant string) (err error) {
	d.mu.Lock()
	if !d.on || len(d.conns) >= 8 {
		d.mu.Unlock()
		return denied
	}
	d.conns[raw] = binding{}
	started := time.Now()
	epoch := d.epoch
	approvals := maps.Clone(d.cfg.Peers) // Snapshot before TLS; a delayed handshake cannot roll a newer grant back.
	d.mu.Unlock()
	defer func() { d.mu.Lock(); delete(d.conns, raw); d.mu.Unlock() }()
	raw.SetDeadline(time.Now().Add(12 * time.Second))
	var peer Peer
	var remaining [2]int
	observed := ""
	defer func() {
		if err != nil && peer.Pin != "" {
			d.recordFailure(epoch, peer, observed, started, err)
		}
	}()
	cfg := &tls.Config{MinVersion: tls.VersionTLS13, Certificates: []tls.Certificate{d.cert}, ClientAuth: tls.RequireAnyClientCert, SessionTicketsDisabled: true, NextProtos: []string{"shiguang/4"},
		// Self-signed device certs: verification is a mandatory out-of-band public-key pin,
		// not the Web PKI or the relay's identity. TLS still verifies proof of possession.
		InsecureSkipVerify: true, VerifyConnection: func(cs tls.ConnectionState) error {
			if len(cs.PeerCertificates) != 1 || cs.NegotiatedProtocol != "shiguang/4" {
				return denied
			}
			key, ok := cs.PeerCertificates[0].PublicKey.(ed25519.PublicKey)
			if !ok {
				return denied
			}
			pin := digest(key)
			if expected != "" && expected != pin {
				return denied
			}
			d.mu.Lock()
			defer d.mu.Unlock()
			p, ok := approvals[pin]
			if !ok || d.cfg.Peers[pin].Grant != p.Grant || !d.on || epoch != d.epoch || (expectedGrant != "" && expectedGrant != p.Grant) {
				return denied
			}
			if mode == "incoming" {
				if p.Mode == "relay" {
					return denied
				}
			} else if p.Mode != mode {
				return denied
			}
			if p.Mode == "lan" {
				if addr, ok := raw.RemoteAddr().(*net.TCPAddr); ok && !local(addr.IP) {
					return denied
				}
			} else if p.Key == "" {
				return denied
			}
			peer = p
			d.conns[raw] = binding{pin: p.Pin, grant: p.Grant}
			return nil
		}}
	wire := &progressConn{Conn: raw}
	var conn *tls.Conn
	if client {
		conn = tls.Client(wire, cfg)
	} else {
		conn = tls.Server(wire, cfg)
	}
	if e := conn.Handshake(); e != nil {
		return e
	}
	state := conn.ConnectionState()
	channelKey, e := state.ExportKeyingMaterial("shiguang/device-auth/v1", nil, 32)
	if e != nil {
		return e
	}
	// Bind both proofs to this authenticated TLS channel, mode and opposite roles.
	proof := func(role string) []byte {
		k, _ := hex.DecodeString(peer.Key)
		h := hmac.New(sha256.New, k)
		h.Write(channelKey)
		io.WriteString(h, peer.Mode+"/"+role)
		return h.Sum(nil)
	}
	verify := func(role string) error {
		b := make([]byte, 32)
		if _, e := io.ReadFull(conn, b); e != nil {
			return e
		}
		if !hmac.Equal(b, proof(role)) {
			return errors.New("共享密钥不匹配")
		}
		return nil
	}
	if client {
		if _, e = conn.Write(proof("client")); e != nil {
			return e
		}
		if e = verify("server"); e != nil {
			return e
		}
	} else {
		if e = verify("client"); e != nil {
			return e
		}
		if _, e = conn.Write(proof("server")); e != nil {
			return e
		}
	}
	// Learn this incarnation only over the fully authenticated connection.
	// Never migrate an old or unbound audience to the newly observed grant.
	var remote string
	if client {
		if e = send(conn, peer.Grant); e == nil {
			e = recv(conn, &remote)
		}
	} else {
		if e = recv(conn, &remote); e == nil {
			e = send(conn, peer.Grant)
		}
	}
	if e != nil {
		return e
	}
	grant, e := hex.DecodeString(remote)
	if e != nil || len(grant) != 16 {
		return denied
	}
	observed = remote
	b := binding{peer.Pin, peer.Grant, remote}
	audience, e := d.prepare(raw, epoch, peer, b)
	if e != nil {
		return e
	}
	wire.idle = 90 * time.Second
	offer := func() error { return d.offer(conn, peer.Pin, peer.Mode, audience, &remaining[1]) }
	pull := func() error {
		return d.pull(conn, peer.Pin, peer.Mode, func() bool { return d.live(epoch, b) }, &remaining[0])
	}
	if client {
		if e = offer(); e == nil {
			e = pull()
		}
	} else {
		if e = pull(); e == nil {
			e = offer()
		}
	}
	if e != nil {
		return e
	}
	// No receipt may leave this endpoint before BOTH transfer directions finished
	// and its completion record is durable. A completion record alone cannot send.
	if e = d.storeCompletion(epoch, b); e != nil {
		return e
	}
	mine := receipt{"stored-and-synced/v3", b.grant, b.remote}
	want := receipt{mine.Stage, b.remote, b.grant}
	check := func() error {
		var got receipt
		if e := recv(conn, &got); e != nil {
			return e
		}
		if got != want {
			return denied
		}
		return nil
	}
	if client {
		if e = send(conn, mine); e == nil {
			e = check()
		}
	} else {
		if e = check(); e == nil {
			e = send(conn, mine)
		}
	}
	if e != nil {
		return e
	}
	return d.activate(epoch, b, remaining)
}

type receipt struct{ Stage, Sender, Recipient string }

// All generation checks are under the same device lock as their writes.
func (d *Device) live(epoch uint64, b binding) bool {
	cur := d.cfg.Peers[b.pin]
	return d.on && epoch == d.epoch && cur.Grant == b.grant && cur.RemoteGrant == b.remote
}
func (d *Device) prepare(raw net.Conn, epoch uint64, snapshot Peer, b binding) (string, error) {
	d.mu.Lock()
	defer d.mu.Unlock()
	cur, ok := d.cfg.Peers[b.pin]
	if !ok || !d.on || d.epoch != epoch || cur.Grant != b.grant || (cur.RemoteGrant != snapshot.RemoteGrant && cur.RemoteGrant != b.remote) {
		return "", denied
	}
	if cur.RemoteGrant != b.remote || (cur.Phase != ready && cur.Phase != prepared && cur.Phase != completed) {
		// Do not restore an obsolete ready generation in memory when storage fails.
		for c, old := range d.conns {
			if c != raw && old.pin == b.pin && old.remote != "" && old.remote != b.remote {
				c.Close()
			}
		}
		cur.RemoteGrant = b.remote
		cur.Phase = prepared
		d.cfg.Peers[b.pin] = cur
		d.revision++
		delete(d.synced, b.pin)
		delete(d.remaining, b.pin)
		delete(d.failures, b.pin)
		if e := d.save(); e != nil {
			cur.Phase = ""
			d.cfg.Peers[b.pin] = cur
			return "", e
		}
	}
	d.conns[raw] = b
	return cur.audience(), nil
}
func (d *Device) storeCompletion(epoch uint64, b binding) error {
	d.mu.Lock()
	defer d.mu.Unlock()
	if !d.live(epoch, b) {
		return denied
	}
	cur := d.cfg.Peers[b.pin]
	if cur.Phase == ready {
		return nil
	}
	if cur.Phase != prepared && cur.Phase != completed {
		return denied
	}
	next := cur
	next.Phase = completed
	d.cfg.Peers[b.pin] = next
	if e := d.save(); e != nil {
		d.cfg.Peers[b.pin] = cur
		return e
	}
	return nil
}
func (d *Device) activate(epoch uint64, b binding, remaining [2]int) error {
	d.mu.Lock()
	defer d.mu.Unlock()
	if !d.live(epoch, b) {
		return denied
	}
	cur := d.cfg.Peers[b.pin]
	if cur.Phase != ready {
		if cur.Phase != completed {
			return denied
		}
		next := cur
		next.Phase = ready
		d.cfg.Peers[b.pin] = next
		if e := d.save(); e != nil {
			d.cfg.Peers[b.pin] = cur
			return e
		}
		d.revision++
	}
	d.synced[b.pin] = time.Now()
	d.remaining[b.pin] = remaining
	delete(d.failures, b.pin)
	return nil
}
func (d *Device) recordFailure(epoch uint64, p Peer, observed string, started time.Time, cause error) {
	d.mu.Lock()
	defer d.mu.Unlock()
	cur, ok := d.cfg.Peers[p.Pin]
	if !ok || !d.on || epoch != d.epoch || cur.Grant != p.Grant || d.synced[p.Pin].After(started) || d.failures[p.Pin].started.After(started) {
		return
	}
	if observed == "" {
		observed = p.RemoteGrant
	}
	if cur.RemoteGrant != observed {
		return
	}
	msg := cause.Error()
	if errors.Is(cause, io.EOF) || errors.Is(cause, io.ErrUnexpectedEOF) {
		msg = "对端中断连接，请核对对方授权、模式或共享密钥"
	}
	d.failures[p.Pin] = problem{started, "未连接 / " + msg}
}

type manifest struct {
	ID, Name  string
	Size      int64
	Reference bool `json:",omitempty"`
}

func (d *Device) offer(c net.Conn, pin, mode, grant string, pending *int) error {
	// Both peers can dial at once. Let only one session per grant advertise
	// payloads; the other can still complete authentication and reverse sync.
	d.mu.Lock()
	if grant != "" && d.offering[grant] {
		grant = ""
	} else if grant != "" {
		d.offering[grant] = true
	}
	d.mu.Unlock()
	if grant != "" {
		defer func() { d.mu.Lock(); delete(d.offering, grant); d.mu.Unlock() }()
	}
	sent := map[string]Item{}
	v := []manifest{}
	for _, it := range d.items(true) {
		if (mode == "lan" || (!it.LANOnly && it.Size <= MaxFile)) && grant != "" && has(it.Audience, grant) && !has(it.held, grant) {
			if it.Ref != nil {
				root, st, e := it.Ref.locate()
				if e != nil {
					d.sourceWarning(it, e)
					continue
				}
				root.Close()
				if e = d.refState(it, grant, mode, st.Size(), false); e != nil {
					d.sourceWarning(it, e)
					continue
				}
				it.Size = st.Size()
			} else if d.desktopHost && !it.Snapshot {
				d.sourceWarning(it, errors.New("旧版缓存没有源路径，请重新复制"))
				continue
			}
			sent[it.ID] = it
			v = append(v, manifest{it.ID, it.Name, it.Size, it.Ref != nil})
		}
	}
	if e := send(c, v); e != nil {
		return e
	}
	var ids []string
	if e := recv(c, &ids); e != nil {
		return e
	}
	if len(ids) > len(sent) {
		return denied
	}
	if len(ids) > 0 {
		defer d.transferring(pin)()
	}
	for _, id := range ids {
		it, ok := sent[id]
		if !ok {
			return denied
		}
		delete(sent, id)
		if e := d.sendPayload(c, it, pin, grant, mode); e != nil {
			return e
		}
	}
	if e := recv(c, pending); e != nil {
		return e
	}
	if *pending < 0 || *pending > len(v) {
		return denied
	}
	// A v4 peer can skip an already-present snapshot. Even a clean batch with
	// nothing pending is not an individual store receipt, nor a payload write.
	if *pending == 0 && len(sent) > 0 {
		d.mu.Lock()
		peer := d.cfg.Peers[pin]
		if grant != "" && peer.audience() == grant {
			for _, it := range sent {
				if it.Ref == nil {
					d.recordAttempt(it, peer, "confirming", 0, true)
				}
			}
		}
		d.mu.Unlock()
	}
	return nil
}
func (d *Device) pull(c net.Conn, pin, mode string, live func() bool, pending *int) error {
	var offers []manifest
	if e := recv(c, &offers); e != nil {
		return e
	}
	if len(offers) > maxItems {
		return denied
	}
	ids := []string{}
	want := map[string]Item{}
	refs := map[string]bool{}
	probe := map[string]bool{}
	lan := mode == "lan"
	check := func() error {
		d.mu.Lock()
		defer d.mu.Unlock()
		if !live() {
			return denied
		}
		return nil
	}
	// A snapshot manifest carries a content ID, not an inbox receipt. Verify
	// known private bytes outside mu before skipping the transfer or charging WAN.
	proofs := map[string]*inboxProof{}
	until := time.Now().Add(10 * time.Second)
	for _, m := range offers {
		it := Item{ID: m.ID, Name: m.Name, Size: m.Size, LANOnly: lan}
		if !validItem(it) || (!lan && it.Size > MaxFile) {
			return denied
		}
		if m.Reference {
			continue
		}
		d.mu.Lock()
		old, ok := d.entries["in"+m.ID]
		d.mu.Unlock()
		if ok {
			if old.Name != it.Name || old.Size != it.Size {
				return denied
			}
			if _, seen := proofs[m.ID]; !seen {
				p, e := d.inspectPayload(it, check, until)
				if e != nil {
					return e
				}
				proofs[m.ID] = p
			}
		}
	}
	plan := func() error {
		d.mu.Lock()
		defer d.mu.Unlock()
		if !live() {
			return denied
		}
		d.prune()
		count := d.activeCount()
		var candidates []Item
		used := d.wanBytes()
		free, e := freeBytes(d.root)
		if e != nil {
			return e
		}
		free -= reserveSpace + d.stageBytes
		for _, m := range offers {
			it := Item{ID: m.ID, Name: m.Name, Size: m.Size, LANOnly: lan}
			// Validate BEFORE checking for a duplicate already in the LAN inbox.
			if !validItem(it) || (!lan && it.Size > MaxFile) {
				return denied
			}
			if _, ok := want[m.ID]; ok {
				continue
			}
			old, exists := d.entries["in"+m.ID]
			existing := exists && !m.Reference
			charge := !lan && (!existing || old.LANOnly)
			if existing {
				if old.Size != it.Size || old.Name != it.Name {
					return denied
				}
				if charge && it.Size > maxBytes-used {
					(*pending)++
					continue
				}
				if p := proofs[m.ID]; p != nil {
					e := d.installWithProof("in", "", it, p)
					if e == nil {
						if charge {
							used += it.Size
						}
						continue
					}
					if !errors.Is(e, errFull) {
						return e
					}
				}
				// Missing or changed: request verified bytes for this existing slot,
				// not a second count or a second WAN charge.
			}
			if (!existing && count >= maxItems) || it.Size > free || (charge && it.Size > maxBytes-used) {
				if m.Reference && d.hasCandidate(it, lan, used) {
					candidates = append(candidates, it)
				}
				(*pending)++
				continue
			}
			if !existing {
				count++
			}
			free -= it.Size
			if charge {
				used += it.Size
			}
			ids = append(ids, m.ID)
			want[m.ID] = it
			refs[m.ID] = m.Reference
		}
		// Bound extra transfers per session; rotate by opaque ID so a non-match
		// cannot permanently prevent a later duplicate from being checked.
		sort.Slice(candidates, func(i, j int) bool { return candidates[i].ID < candidates[j].ID })
		start := sort.Search(len(candidates), func(i int) bool { return candidates[i].ID > d.probeAfter[pin] })
		for i := 0; i < min(4, len(candidates)); i++ {
			it := candidates[(start+i)%len(candidates)]
			if _, exists := want[it.ID]; exists {
				continue
			}
			d.probeAfter[pin] = it.ID
			ids = append(ids, it.ID)
			want[it.ID] = it
			refs[it.ID] = true
			probe[it.ID] = true
			(*pending)--
		}
		return nil
	}
	if e := plan(); e != nil {
		return e
	}
	if e := send(c, ids); e != nil {
		return e
	}
	if len(ids) > 0 {
		defer d.transferring(pin)()
	}
	for _, id := range ids {
		it := want[id]
		var e error
		if probe[id] {
			e = d.verifyReference(c, it, check, live)
		} else {
			e = d.stage("in", it.Name, it.Size, c, check, func(tmp, got string, st os.FileInfo) error {
				expected := id
				if refs[id] {
					if e := recv(c, &expected); e != nil {
						return e
					}
					it.ID = got
				}
				if got != expected {
					return errors.New("文件内容摘要无效")
				}
				proof := &inboxProof{got, st}
				d.mu.Lock()
				defer d.mu.Unlock()
				if !live() || (!lan && it.Size > MaxFile) {
					return denied
				}
				return d.installWithProof("in", tmp, it, proof)
			})
		}
		if refs[id] && (e == nil || errors.Is(e, errFull)) {
			if err := send(c, e == nil); err != nil {
				return err
			}
		}
		if errors.Is(e, errFull) {
			(*pending)++
			continue
		}
		if e != nil {
			return e
		}
	}
	return send(c, *pending)
}

// Handshakes remain time-bounded. After authentication allow steady progress
// indefinitely, including when a TLS record arrives in many short TCP reads.
type progressConn struct {
	net.Conn
	idle time.Duration
}

func (c *progressConn) Read(p []byte) (int, error) {
	if c.idle > 0 {
		c.SetReadDeadline(time.Now().Add(c.idle))
	}
	return c.Conn.Read(p)
}
func (c *progressConn) Write(p []byte) (int, error) {
	if c.idle > 0 {
		c.SetWriteDeadline(time.Now().Add(c.idle))
	}
	return c.Conn.Write(p)
}

var errNotStored = errors.New("对端未能入箱，等待下次同步")

func (d *Device) sendPayload(c net.Conn, it Item, pin, grant, mode string) (err error) {
	id := it.deliveryID(grant)
	stream := &deliveryStream{conn: c, total: it.Size}
	d.mu.Lock()
	cur, ok := d.entries["out"+it.ID]
	peer := d.cfg.Peers[pin]
	if !ok || !d.on || peer.audience() != grant || cur.Generation != it.Generation || has(cur.held, grant) || !has(cur.Audience, grant) || d.streams[id] != nil {
		d.mu.Unlock()
		return denied
	}
	d.streams[id] = stream
	d.mu.Unlock()
	defer func() {
		d.mu.Lock()
		defer d.mu.Unlock()
		delete(d.streams, id)
		if err == nil && it.Ref != nil {
			d.remember(it.result(peer, "received", it.Size))
		} else {
			status := "confirming"
			if errors.Is(err, errNotStored) {
				status = "waiting"
			} else if errors.Is(err, errSource) {
				status = "unavailable"
			} else if err != nil && stream.written != it.Size {
				status = "error"
			}
			d.recordAttempt(it, peer, status, stream.written, false)
		}
		if errors.Is(err, errNotStored) {
			err = nil
		}
	}()
	if it.Ref != nil {
		return d.sendReference(stream, it, grant, mode)
	}
	f, e := os.Open(filepath.Join(d.root, "out", it.ID, "data"))
	if e != nil {
		return e
	}
	defer f.Close()
	_, e = io.CopyN(stream, f, it.Size)
	return e
}

// Send bytes once, hash as they leave, then validate the open handle AND current
// path. Without the digest trailer the receiver discards the entire private stage.
func (d *Device) sendReference(stream *deliveryStream, it Item, grant, mode string) error {
	c := stream.conn
	root, st, e := it.Ref.locate()
	if e != nil {
		return e
	}
	defer root.Close()
	if st.Size() != it.Size {
		return errSource
	}
	f, e := openRegular(root, it.Name)
	if e != nil {
		return errSource
	}
	defer f.Close()
	before, _ := f.Stat()
	if !unchanged(st, before) {
		return errSource
	}
	if e = d.refState(it, grant, mode, it.Size, false); e != nil {
		return e
	}
	h := sha256.New()
	io.WriteString(h, it.Name)
	h.Write([]byte{0})
	if _, e = io.CopyN(io.MultiWriter(stream, h), f, it.Size); e != nil {
		return e
	}
	after, _ := f.Stat()
	end, now, e := it.Ref.locate()
	if e != nil {
		return e
	}
	end.Close()
	if !unchanged(st, after) || !unchanged(st, now) {
		return errSource
	}
	if e = send(c, hex.EncodeToString(h.Sum(nil))); e != nil {
		return e
	}
	var stored bool
	if e = recv(c, &stored); e != nil {
		return e
	}
	if stored {
		return d.refState(it, grant, mode, it.Size, true)
	}
	return errNotStored
}

func (d *Device) transferring(pin string) func() {
	d.mu.Lock()
	d.transfers[pin]++
	d.mu.Unlock()
	return func() {
		d.mu.Lock()
		d.transfers[pin]--
		if d.transfers[pin] == 0 {
			delete(d.transfers, pin)
		}
		d.mu.Unlock()
	}
}

// Called under mu. Only already committed inbox objects can justify a probe;
// a WAN probe cannot import or promote an unbudgeted LAN-only object.
func (d *Device) hasCandidate(it Item, lan bool, used int64) bool {
	for k, old := range d.entries {
		if k == "in"+old.ID && old.Size == it.Size && old.Name == it.Name && (lan || !old.LANOnly || it.Size <= maxBytes-used) {
			return true
		}
	}
	return false
}

// Compare committed candidates in lockstep with the wire. A second file-sized
// disk pass *after* the trailer could leave a slow but healthy sender waiting
// for its ACK past the idle deadline. Discard nonmatches on their first block.
func (d *Device) verifyReference(c net.Conn, it Item, check func() error, live func() bool) error {
	type candidate struct {
		id   string
		file *os.File
		info os.FileInfo
	}
	var pool []candidate
	d.mu.Lock()
	available := int64(maxBytes) - d.wanBytes()
	for k, old := range d.entries {
		if k == "in"+old.ID && old.Size == it.Size && old.Name == it.Name && (it.LANOnly || !old.LANOnly || it.Size <= available) {
			pool = append(pool, candidate{id: old.ID})
		}
	}
	if len(pool) > maxItems-d.probeReaders {
		pool = nil
	}
	slots := len(pool)
	d.probeReaders += slots
	d.mu.Unlock()
	defer func() {
		for _, p := range pool {
			if p.file != nil {
				p.file.Close()
			}
		}
		d.mu.Lock()
		d.probeReaders -= slots
		d.mu.Unlock()
	}()
	for i := range pool {
		p := &pool[i]
		cand := it
		cand.ID = p.id
		f, info, e := d.openPayload(cand)
		if e != nil {
			continue
		}
		p.file = f
		p.info = info
	}
	h := sha256.New()
	io.WriteString(h, it.Name)
	h.Write([]byte{0})
	wire, local := make([]byte, 64<<10), make([]byte, 64<<10)
	for left := it.Size; left > 0; {
		if e := check(); e != nil {
			return e
		}
		n := min(int64(len(wire)), left)
		if _, e := io.ReadFull(c, wire[:n]); e != nil {
			return e
		}
		h.Write(wire[:n])
		for i := range pool {
			p := &pool[i]
			if p.file == nil {
				continue
			}
			if _, e := io.ReadFull(p.file, local[:n]); e != nil || !bytes.Equal(wire[:n], local[:n]) {
				p.file.Close()
				p.file = nil
			}
		}
		left -= n
	}
	it.ID = hex.EncodeToString(h.Sum(nil))
	var trailer string
	if e := recv(c, &trailer); e != nil {
		return e
	}
	if trailer != it.ID {
		return errors.New("文件内容摘要无效")
	}
	d.mu.Lock()
	defer d.mu.Unlock()
	if !live() {
		return denied
	}
	d.prune()
	old, ok := d.entries["in"+it.ID]
	if !ok || old.Size != it.Size || old.Name != it.Name {
		return errFull
	}
	for _, p := range pool {
		if p.id == it.ID && p.file != nil {
			return d.installWithProof("in", "", it, &inboxProof{it.ID, p.info})
		}
	}
	return errFull
}
