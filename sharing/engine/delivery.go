package engine

import (
	"crypto/tls"
	"errors"
	"net"
	"os"
	"path/filepath"
	"slices"
	"sort"
	"sync/atomic"
	"time"
)

// Delivery IDs bind the panel action to a capture AND a specific pairing incarnation.
// The wire still uses the original v4 snapshot content ID / path event ID.
func (it Item) deliveryID(grant string) string {
	return digest([]byte(it.ID + "/" + it.Generation + "/" + grant))
}

func (it Item) canOffer(grant string) bool {
	return has(it.Audience, grant) && !has(it.held, grant) && !has(it.Paused, grant)
}

type deliveryRow struct {
	FileID, ID, Pin, Device, Name, Status string
	Sent, Total                           int64
	Created                               int64 `json:",omitempty"`
	Cancelable                            bool
	Retryable                             bool `json:",omitempty"`
}
type deliveryResult struct {
	deliveryRow
	grant string
}

func (it Item) result(peer Peer, status string, sent int64) deliveryResult {
	grant := peer.audience()
	device := peer.Address
	if device == "" && len(peer.Pin) >= 12 {
		device = peer.Pin[:12]
	}
	// FileID groups targets of the same capture for display only. A cancel always
	// requires the separate, grant-bound ID below.
	fileID := digest([]byte("panel-file/v1/" + it.ID + "/" + it.Generation))
	return deliveryResult{deliveryRow{FileID: fileID, ID: it.deliveryID(grant), Pin: peer.Pin,
		Device: device, Name: it.Name, Status: status, Sent: sent, Total: it.Size,
		Created: it.Created, Cancelable: status != "received" && status != "cancelled"}, grant}
}

// Caller holds mu. Late writer/manifest results must not alter a recapture or
// resurrect a cancelled recipient. Keep live attempts with the spool slot.
func (d *Device) recordAttempt(it Item, p Peer, status string, sent int64, skipped bool) {
	grant := p.audience()
	cur, ok := d.entries["out"+it.ID]
	if !ok || cur.Generation != it.Generation || !cur.canOffer(grant) {
		return
	}
	if skipped && cur.last[grant].Status == "confirming" {
		return
	}
	if cur.last == nil {
		cur.last = make(map[string]deliveryResult)
	}
	cur.last[grant] = it.result(p, status, sent)
	d.entries["out"+it.ID] = cur
}

// Only the newest terminal outcomes are retained, and only in this process. Spool metadata,
// not this view, governs whether an offer or cancellation is still eligible.
func (d *Device) remember(r deliveryResult) {
	d.recent = slices.DeleteFunc(d.recent, func(old deliveryResult) bool { return old.ID == r.ID })
	if len(d.recent) >= maxItems {
		d.recent = slices.Delete(d.recent, 0, 1)
	}
	d.recent = append(d.recent, r)
}

type deliveryStream struct {
	conn           net.Conn
	total, written int64
	published      atomic.Int64
	next           time.Time
	paused         bool // guarded by Device.mu
}

func (s *deliveryStream) Write(p []byte) (int, error) {
	n, e := s.conn.Write(p)
	s.written += int64(n)
	now := time.Now()
	if s.written == s.total || !now.Before(s.next) {
		s.published.Store(s.written)
		s.next = now.Add(100 * time.Millisecond)
	}
	return n, e
}

// Close the transport, not TLS.Close (which can block on a close-notify write).
// v4 has no per-file abort frame. Only this peer's current exchange is interrupted;
// its other offers stay eligible on the next handshake.
func (s *deliveryStream) stop() {
	if c, ok := s.conn.(*tls.Conn); ok {
		c.NetConn().Close()
	} else {
		s.conn.Close()
	}
}
func (d *Device) interruptOld(it Item) {
	for _, grant := range it.Audience {
		if s := d.streams[it.deliveryID(grant)]; s != nil {
			s.stop()
		}
	}
}

func (d *Device) removeTarget(it Item, grant string) error {
	it.Audience = slices.DeleteFunc(slices.Clone(it.Audience), func(a string) bool { return a == grant })
	it.Paused = slices.DeleteFunc(slices.Clone(it.Paused), func(a string) bool { return a == grant })
	if len(it.Audience) > 0 {
		return d.writeRef(it)
	}
	// Unpublish atomically before deleting the private spool. Open cleans up any
	// interrupted .stage- removal. A source reference directory contains no original.
	dir := filepath.Join(d.root, "out")
	retired := filepath.Join(dir, ".stage-done-"+it.ID)
	if e := os.Rename(filepath.Join(dir, it.ID), retired); e != nil {
		// Windows can hold an open snapshot handle during cancellation. Persist an
		// empty audience rather than claiming it stopped when the rename failed.
		return d.writeRef(it)
	}
	delete(d.entries, "out"+it.ID)
	// A cleanup error cannot make the unpublished route eligible again.
	_ = os.RemoveAll(retired)
	return nil
}

func (d *Device) pauseDelivery(id, pin string, pause bool) error {
	d.mu.Lock()
	defer d.mu.Unlock()
	peer := d.cfg.Peers[pin]
	grant := peer.audience()
	if grant == "" || !validID(id) {
		return denied
	}
	for k, it := range d.entries {
		if k != "out"+it.ID || !has(it.Audience, grant) || it.deliveryID(grant) != id || has(it.held, grant) {
			continue
		}
		if pause == has(it.Paused, grant) {
			return nil
		}
		it.Paused = slices.Clone(it.Paused)
		if pause {
			it.Paused = append(it.Paused, grant)
		} else {
			it.Paused = slices.DeleteFunc(it.Paused, func(a string) bool { return a == grant })
		}
		if e := d.writeRef(it); e != nil {
			return errors.New("无法保存投递状态，请检查存储并重试")
		}
		if pause {
			if s := d.streams[id]; s != nil {
				s.paused = true
				if it.last == nil {
					it.last = make(map[string]deliveryResult)
				}
				r := it.result(peer, "paused", s.published.Load())
				r.Total = s.total
				it.last[grant] = r
				d.entries[k] = it
				s.stop()
			}
		} else {
			delete(it.last, grant)
		}
		return nil
	}
	return errors.New("本次投递已结束或失效，请刷新")
}

func (d *Device) cancelDelivery(id, pin string) error {
	d.mu.Lock()
	defer d.mu.Unlock()
	grant := d.cfg.Peers[pin].audience()
	if grant == "" || !validID(id) {
		return denied
	}
	for k, it := range d.entries {
		if k != "out"+it.ID || !has(it.Audience, grant) || it.deliveryID(grant) != id {
			continue
		}
		// Never promise durability on write failure; fail closed for this open lifetime.
		if e := d.removeTarget(it, grant); e != nil {
			if !has(it.held, grant) {
				it.held = append(slices.Clone(it.held), grant)
				d.entries[k] = it
			}
			if s := d.streams[id]; s != nil {
				s.stop()
			}
			return errors.New("本次运行已暂停向该设备投递，但取消未能保存；请检查存储并重试，重开后可能再次投递")
		}
		r := it.result(d.cfg.Peers[pin], "cancelled", 0)
		if old, ok := it.last[grant]; ok {
			r.Sent = old.Sent
			r.Total = old.Total
		}
		if s := d.streams[id]; s != nil {
			r.Total = s.total
			r.Sent = s.published.Load()
			s.stop()
		}
		d.remember(r)
		return nil
	}
	for _, r := range d.recent {
		if r.ID == id && r.grant == grant {
			switch r.Status {
			case "cancelled":
				return nil
			case "received":
				return errors.New("对方已确认接收，不能撤回")
			}
		}
	}
	return errors.New("本次投递已失效，请刷新；不会取消新的投递")
}

func (d *Device) outgoing() []deliveryRow {
	d.mu.Lock()
	// Copy view first; filesystem metadata checks never hold up cancellation or sends.
	rows := []deliveryRow{}

	for _, r := range d.recent {
		if r.grant == "" || d.cfg.Peers[r.Pin].audience() != r.grant {
			continue
		}
		rows = append(rows, r.deliveryRow)
	}
	type check struct {
		it    Item
		index int
		mode  string
	}
	var checks []check
	for _, it := range d.list(true) {
		for _, p := range d.cfg.Peers {
			grant := p.audience()
			if grant == "" || !has(it.Audience, grant) {
				continue
			}
			row := it.result(p, "waiting", 0).deliveryRow
			if r, ok := it.last[grant]; ok {
				row = r.deliveryRow
			}
			if has(it.held, grant) {
				row.Status = "error"
			} else if has(it.Paused, grant) {
				row.Status = "paused"
			} else if s := d.streams[row.ID]; s != nil && !s.paused {
				row.Total = s.total
				row.Sent = s.published.Load()
				row.Status = "sending"
				if row.Sent == row.Total {
					row.Status = "confirming"
				}
			} else {
				checks = append(checks, check{it, len(rows), p.Mode})
			}
			rows = append(rows, row)
		}
	}
	d.mu.Unlock()
	sizes := map[string]int64{}
	for _, v := range checks {
		it := v.it
		n, ok := sizes[it.ID]
		if !ok {
			n = -1
			if it.Ref != nil {
				root, st, e := it.Ref.locate()
				if e == nil {
					n = st.Size()
					root.Close()
				}
			} else if !d.desktopHost || it.Snapshot {
				st, e := os.Lstat(filepath.Join(d.root, "out", it.ID, "data"))
				if e == nil && st.Mode().IsRegular() && st.Size() == it.Size {
					n = it.Size
				}
			}
			sizes[it.ID] = n
		}
		row := &rows[v.index]
		if n < 0 || (v.mode != "lan" && n > MaxFile) {
			row.Status = "unavailable"
			row.Sent = 0
			row.Total = n
		} else if row.Status == "waiting" || row.Total != n {
			row.Total = n
			row.Sent = 0
			row.Status = "waiting"
		}
		row.Retryable = row.Status == "error" || row.Status == "unavailable"
	}
	sort.Slice(rows, func(i, j int) bool {
		if rows[i].Name != rows[j].Name {
			return rows[i].Name < rows[j].Name
		}
		if rows[i].Pin != rows[j].Pin {
			return rows[i].Pin < rows[j].Pin
		}
		return rows[i].ID < rows[j].ID
	})
	return rows
}
