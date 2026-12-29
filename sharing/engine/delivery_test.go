package engine

import (
	"bytes"
	"encoding/json"
	"fmt"
	"io"
	"net"
	"net/http"
	"net/url"
	"os"
	"path/filepath"
	"testing"
	"time"
)

type testDelivery struct {
	FileID, ID, Pin, Device, Name, Status string
	Sent, Total                           int64
	Cancelable                            bool
}

func readQueue(t *testing.T, p *Panel) []testDelivery {
	t.Helper()
	r, e := http.Get(p.URL + "state")
	if e != nil {
		t.Fatal(e)
	}
	defer r.Body.Close()
	var state struct{ Outgoing []testDelivery }
	if e = json.NewDecoder(r.Body).Decode(&state); e != nil {
		t.Fatal(e)
	}
	return state.Outgoing
}
func findDelivery(t *testing.T, p *Panel, name, pin, status string) testDelivery {
	t.Helper()
	for _, r := range readQueue(t, p) {
		if r.Name == name && r.Pin == pin && r.Status == status {
			return r
		}
	}
	t.Fatalf("no %s %s for %s; queue=%v", status, name, pin, readQueue(t, p))
	return testDelivery{}
}
func postCancel(t *testing.T, p *Panel, id, pin string) int {
	t.Helper()
	b, _ := json.Marshal(map[string]any{"Action": "cancelDelivery", "ItemID": id, "Peer": map[string]string{"Pin": pin}})
	req, e := http.NewRequest("POST", p.URL+"control", bytes.NewReader(b))
	if e != nil {
		t.Fatal(e)
	}
	u, _ := url.Parse(p.URL)
	req.Header.Set("Origin", "http://"+u.Host)
	req.Header.Set("Content-Type", "application/json")
	res, e := http.DefaultClient.Do(req)
	if e != nil {
		t.Fatal(e)
	}
	defer res.Body.Close()
	io.Copy(io.Discard, res.Body)
	return res.StatusCode
}
func TestDeliveryTargetAndGeneration(t *testing.T) {
	a, b, c := device(t), device(t), device(t)
	for _, d := range []*Device{a, b, c} {
		enable(t, d)
	}
	for _, d := range []*Device{b, c} {
		paired(t, a, d)
		handshake(t, a, d, "lan")
	}
	path := tempFile(t, "doc")
	data := []byte("PNG")
	tk, _ := a.Ticket()
	queue := func() {
		t.Helper()
		if e := a.FileAt(tk, path); e != nil {
			t.Fatal(e)
		}
		if e := a.PNGAt(tk, data); e != nil {
			t.Fatal(e)
		}
	}
	queue()
	p, e := PanelFor(a)
	if e != nil {
		t.Fatal(e)
	}
	defer p.Close()
	doc := findDelivery(t, p, "doc", b.Pin, "waiting")
	pic := findDelivery(t, p, "拾光截图.png", c.Pin, "waiting")
	if !doc.Cancelable || !pic.Cancelable || pic.Total != 3 || pic.Sent != 0 || !validID(pic.ID) || doc.Device != "127.0.0.1:43751" {
		t.Fatal(doc, pic)
	}
	queue() // even immediate, same-path / identical snapshot recapture is a new local event
	for _, r := range []testDelivery{doc, pic} {
		if postCancel(t, p, r.ID, r.Pin) == 200 {
			t.Fatal("stale event cancelled new copy")
		}
	}
	doc = findDelivery(t, p, "doc", b.Pin, "waiting")
	pic = findDelivery(t, p, "拾光截图.png", c.Pin, "waiting")
	if postCancel(t, p, doc.ID, c.Pin) == 200 || postCancel(t, p, pic.ID, b.Pin) == 200 {
		t.Fatal("cross-target ticket")
	}
	for _, r := range []testDelivery{doc, pic} {
		if postCancel(t, p, r.ID, r.Pin) != 200 {
			t.Fatal("cancel failed")
		}
		if findDelivery(t, p, r.Name, r.Pin, "cancelled").Cancelable {
			t.Fatal("cancel still enabled")
		}
		postCancel(t, p, r.ID, r.Pin)
	}
	if _, e = os.Stat(path); e != nil {
		t.Fatal(e)
	}
	a, e = Open(a.root)
	if e != nil {
		t.Fatal(e)
	}
	enable(t, a)
	for _, d := range []*Device{b, c} {
		handshake(t, a, d, "lan")
	}
	if v := b.items(false); len(v) != 1 || v[0].ID != contentID("拾光截图.png", data) {
		t.Fatal("wrong snapshot delivery", v)
	}
	if v := c.items(false); len(v) != 1 || v[0].Name != filepath.Base(path) {
		t.Fatal("wrong path delivery", v)
	}
}

func TestDeliveryBlockedWriterAndLostAck(t *testing.T) {
	for _, ref := range []bool{false, true} {
		for _, phase := range []string{"manifest", "blocked", "full"} {
			t.Run(fmt.Sprintf("ref=%v/%s", ref, phase), func(t *testing.T) {
				a, b := device(t), device(t)
				enable(t, a)
				enable(t, b)
				paired(t, a, b)
				handshake(t, a, b, "lan")
				data := bytes.Repeat([]byte{0xc7}, 256<<10)
				path := filepath.Join(t.TempDir(), "bytes")
				if e := os.WriteFile(path, data, 0600); e != nil {
					t.Fatal(e)
				}
				var e error
				if ref {
					e = a.PublishFile(path)
				} else {
					e = a.publish("bytes", data)
				}
				if e != nil {
					t.Fatal(e)
				}
				p, e := PanelFor(a)
				if e != nil {
					t.Fatal(e)
				}
				defer p.Close()
				before := findDelivery(t, p, "bytes", b.Pin, "waiting")
				c, s := net.Pipe()
				defer s.Close()
				c.SetDeadline(time.Now().Add(4 * time.Second))
				done := make(chan error, 1)
				go func() { defer c.Close(); done <- a.offer(c, b.Pin, "lan", a.cfg.Peers[b.Pin].audience(), new(int)) }()
				var m []manifest
				if e = recv(s, &m); e != nil || len(m) != 1 {
					t.Fatal(m, e)
				}
				if phase == "manifest" {
					if postCancel(t, p, before.ID, b.Pin) != 200 {
						t.Fatal("cancel after manifest")
					}
					if e = send(s, []string{m[0].ID}); e != nil {
						t.Fatal(e)
					}
					if n, _ := s.Read(make([]byte, 1)); n != 0 {
						t.Fatal("stale manifest sent payload")
					}
				} else {
					if e = send(s, []string{m[0].ID}); e != nil {
						t.Fatal(e)
					}
					if phase == "blocked" {
						if _, e = io.CopyN(io.Discard, s, 48<<10); e != nil {
							t.Fatal(e)
						}
						r := findDelivery(t, p, "bytes", b.Pin, "sending")
						if r.Sent <= 0 || r.Sent >= r.Total || r.Total != int64(len(data)) {
							t.Fatal("wrong payload counter", r)
						}
					} else {
						if _, e = io.CopyN(io.Discard, s, int64(len(data))); e != nil {
							t.Fatal(e)
						}
						if ref {
							var h string
							if e = recv(s, &h); e != nil {
								t.Fatal(e)
							}
						}
						deadline := time.Now().Add(time.Second)
						for time.Now().Before(deadline) {
							rows := readQueue(t, p)
							if len(rows) == 1 && rows[0].Status == "confirming" {
								break
							}
						}
						row := findDelivery(t, p, "bytes", b.Pin, "confirming")
						if row.Sent != row.Total || row.Sent != int64(len(data)) {
							t.Fatal(row)
						}
					}
					if postCancel(t, p, before.ID, b.Pin) != 200 {
						t.Fatal("cancel failed")
					}
					if phase == "full" && !ref {
						_ = send(s, 0)
					} // v4 snapshot has no per-file ack
				}
				select {
				case <-done:
				case <-time.After(1200 * time.Millisecond):
					t.Fatal("cancel blocked on wire")
				}
				r := findDelivery(t, p, "bytes", b.Pin, "cancelled")
				if r.Cancelable {
					t.Fatal(r)
				}
				handshake(t, a, b, "lan")
				if len(b.items(false)) != 0 {
					t.Fatal("retried cancelled stream")
				}
			})
		}
	}
}

func TestDeliveryFailedCancellationHoldsOnlyOneTarget(t *testing.T) {
	a, b, c := device(t), device(t), device(t)
	for _, d := range []*Device{a, b, c} {
		enable(t, d)
	}
	for _, d := range []*Device{b, c} {
		paired(t, a, d)
		handshake(t, a, d, "lan")
	}
	if e := a.publish("doc", []byte("snapshot")); e != nil {
		t.Fatal(e)
	}
	p, e := PanelFor(a)
	if e != nil {
		t.Fatal(e)
	}
	defer p.Close()
	row := findDelivery(t, p, "doc", b.Pin, "waiting")
	meta := filepath.Join(a.root, "out", a.items(true)[0].ID, "meta")
	if e = os.Rename(meta, meta+".old"); e != nil {
		t.Fatal(e)
	}
	if e = os.Mkdir(meta, 0700); e != nil {
		t.Fatal(e)
	}
	if postCancel(t, p, row.ID, b.Pin) == 200 {
		t.Fatal("false durable cancellation")
	}
	r := findDelivery(t, p, "doc", b.Pin, "error")
	if !r.Cancelable {
		t.Fatal("no retry")
	}
	handshake(t, a, b, "lan")
	handshake(t, a, c, "lan")
	if len(b.items(false)) != 0 || len(c.items(false)) != 1 {
		t.Fatal("wrong hold scope")
	}
	if e = os.Remove(meta); e != nil {
		t.Fatal(e)
	}
	if e = os.Rename(meta+".old", meta); e != nil {
		t.Fatal(e)
	}
	if postCancel(t, p, row.ID, b.Pin) != 200 {
		t.Fatal("failed to persist retry")
	}
	a, e = Open(a.root)
	if e != nil {
		t.Fatal(e)
	}
	enable(t, a)
	handshake(t, a, b, "lan")
	if len(b.items(false)) != 0 {
		t.Fatal("restarted failed hold")
	}
}

func TestDeliveryEvidenceAndUnavailable(t *testing.T) {
	a, b := device(t), device(t)
	enable(t, a)
	enable(t, b)
	paired(t, a, b)
	handshake(t, a, b, "lan")
	p, e := PanelFor(a)
	if e != nil {
		t.Fatal(e)
	}
	defer p.Close()
	path := tempFile(t, "receipt")
	data, e := os.ReadFile(path)
	if e != nil {
		t.Fatal(e)
	}
	if e = a.PublishFile(path); e != nil {
		t.Fatal(e)
	}
	if e = os.Remove(path); e != nil {
		t.Fatal(e)
	}
	missing := findDelivery(t, p, "receipt", b.Pin, "unavailable")
	if !missing.Cancelable || missing.Total != -1 {
		t.Fatal(missing)
	}
	if e = os.WriteFile(path, data, 0600); e != nil {
		t.Fatal(e)
	}
	c, s := net.Pipe()
	done := make(chan error, 1)
	c.SetDeadline(time.Now().Add(3 * time.Second))
	go func() {
		defer s.Close()
		done <- b.pull(dropStoredAck{s}, a.Pin, "lan", func() bool { return true }, new(int))
	}()
	if e = a.offer(c, b.Pin, "lan", a.cfg.Peers[b.Pin].audience(), new(int)); e == nil {
		t.Fatal("should have lost ack")
	}
	c.Close()
	<-done
	r := findDelivery(t, p, "receipt", b.Pin, "confirming")
	if r.Sent != int64(len(data)) || postCancel(t, p, r.ID, b.Pin) != 200 {
		t.Fatal(r)
	}
	check := func() {
		dest, e := b.Export(contentID("receipt", data))
		if e != nil {
			t.Fatal(e)
		}
		v, e := os.ReadFile(dest)
		if e != nil || !bytes.Equal(v, data) {
			t.Fatal("received bytes withdrawn", e)
		}
	}
	check()
	if e = a.PublishFile(path); e != nil {
		t.Fatal(e)
	}
	if postCancel(t, p, r.ID, b.Pin) == 200 { // idempotent response for the old terminal row is allowed
		findDelivery(t, p, "receipt", b.Pin, "waiting")
	}
	handshake(t, a, b, "lan")
	r = findDelivery(t, p, "receipt", b.Pin, "received")
	if r.Cancelable || postCancel(t, p, r.ID, b.Pin) == 200 {
		t.Fatal("revoked committed receipt")
	}
	check()
	if e = a.Revoke(b.Pin); e != nil {
		t.Fatal(e)
	}
	if len(readQueue(t, p)) != 0 || postCancel(t, p, r.ID, b.Pin) == 200 {
		t.Fatal("obsolete grant visible or actionable")
	}
}

func TestDeliveryCancelOneAuthenticatedStream(t *testing.T) {
	a, b, c := device(t), device(t), device(t)
	for _, d := range []*Device{a, b, c} {
		enable(t, d)
	}
	for _, d := range []*Device{b, c} {
		paired(t, a, d)
		handshake(t, a, d, "lan")
	}
	p, e := PanelFor(a)
	if e != nil {
		t.Fatal(e)
	}
	defer p.Close()
	src := filepath.Join(t.TempDir(), "active")
	if e = os.WriteFile(src, bytes.Repeat([]byte{1}, 512<<10), 0600); e != nil {
		t.Fatal(e)
	}
	if e = a.PublishFile(src); e != nil {
		t.Fatal(e)
	}
	type session struct {
		resume chan struct{}
		done   chan error
	}
	pause := func(d *Device) session {
		t.Helper()
		left, right := net.Pipe()
		left.SetDeadline(time.Now().Add(5 * time.Second))
		right.SetDeadline(time.Now().Add(5 * time.Second))
		paused, resume := make(chan struct{}), make(chan struct{})
		g := &gatedWriter{Conn: left, paused: paused, resume: resume}
		done := make(chan error, 2)
		go func() { defer left.Close(); done <- a.session(g, true, "lan", d.Pin, "") }()
		go func() { defer right.Close(); done <- d.session(right, false, "lan", a.Pin, "") }()
		select {
		case <-paused:
		case <-time.After(3 * time.Second):
			close(resume)
			t.Fatal("no active stream")
		}
		return session{resume, done}
	}
	first, other := pause(b), pause(c)
	row := findDelivery(t, p, "active", b.Pin, "sending")
	// Another queued item for this same peer must survive its exchange abort.
	if e = a.publish("later", []byte("kept")); e != nil {
		t.Fatal(e)
	}
	code := postCancel(t, p, row.ID, b.Pin)
	close(first.resume)
	close(other.resume)
	for range 2 {
		if err := <-first.done; err == nil {
			t.Fatal("cancelled exchange succeeded")
		}
		if err := <-other.done; err != nil {
			t.Fatal("other active peer interrupted", err)
		}
	}
	if code != 200 || len(b.items(false)) != 0 || len(c.items(false)) != 1 {
		t.Fatal("wrong target")
	}
	handshake(t, a, b, "lan")
	if v := b.items(false); len(v) != 1 || v[0].Name != "later" {
		t.Fatal("other file lost", v)
	}
	if r := findDelivery(t, p, "active", c.Pin, "received"); r.Sent != 512<<10 || r.Cancelable {
		t.Fatal(r)
	}
}

func TestDeliveryV4SnapshotWithoutReceipt(t *testing.T) {
	a, b := device(t), device(t)
	enable(t, a)
	enable(t, b)
	paired(t, a, b)
	handshake(t, a, b, "lan")
	if e := a.publish("photo.png", []byte("payload")); e != nil {
		t.Fatal(e)
	}
	handshake(t, a, b, "lan")
	a, e := Open(a.root)
	if e != nil {
		t.Fatal(e)
	}
	enable(t, a)
	p, e := PanelFor(a)
	if e != nil {
		t.Fatal(e)
	}
	defer p.Close()
	handshake(t, a, b, "lan") // old v4 peer skips matching private payload; no per-file receipt
	r := findDelivery(t, p, "photo.png", b.Pin, "confirming")
	if !r.Cancelable || r.Sent != 0 || r.Total != 7 {
		t.Fatal("invented byte count or receipt", r)
	}
}

func TestDeliveryDisplayGroupIsNotAnActionKey(t *testing.T) {
	a, b, c := device(t), device(t), device(t)
	for _, d := range []*Device{a, b, c} {
		enable(t, d)
	}
	for _, d := range []*Device{b, c} {
		paired(t, a, d)
		handshake(t, a, d, "lan")
	}
	p, e := PanelFor(a)
	if e != nil {
		t.Fatal(e)
	}
	defer p.Close()
	// Two independent path events with the same basename, neither path exposed.
	for range 2 {
		path := tempFile(t, "same.bin")
		if e = a.PublishFile(path); e != nil {
			t.Fatal(e)
		}
	}
	rows := readQueue(t, p)
	if len(rows) != 4 {
		t.Fatal("expected four deliveries", len(rows))
	}
	groups := map[string]map[string]testDelivery{}
	actions := map[string]bool{}
	for _, r := range rows {
		if !validID(r.FileID) || r.Name != "same.bin" || !validID(r.ID) || r.ID == r.FileID || actions[r.ID] {
			t.Fatal("invalid opaque grouping/action IDs")
		}
		actions[r.ID] = true
		if groups[r.FileID] == nil {
			groups[r.FileID] = map[string]testDelivery{}
		}
		groups[r.FileID][r.Pin] = r
	}
	if len(groups) != 2 {
		t.Fatal("same-name captures merged", len(groups))
	}
	for gid, g := range groups {
		if len(g) != 2 || g[b.Pin].Pin != b.Pin || g[c.Pin].Pin != c.Pin {
			t.Fatal("one item split by device")
		}
		if postCancel(t, p, gid, b.Pin) == 200 || postCancel(t, p, g[b.Pin].ID, c.Pin) == 200 {
			t.Fatal("display group or wrong grant became actionable")
		}
	}
	row := rows[0]
	if postCancel(t, p, row.ID, row.Pin) != 200 {
		t.Fatal("cancel")
	}
	handshake(t, a, b, "lan")
	handshake(t, a, c, "lan")
	rows = readQueue(t, p)
	if len(rows) != 4 {
		t.Fatal("terminal sibling lost", len(rows))
	}
	for _, r := range rows {
		want := "received"
		if r.ID == row.ID {
			want = "cancelled"
		}
		if r.Status != want || groups[r.FileID][r.Pin].ID != r.ID {
			t.Fatal("terminal group or target changed", r)
		}
	}
}

func TestNativePauseDeliveryResendsOnlyTheSelectedTarget(t *testing.T) {
	a, b, c := device(t), device(t), device(t)
	for _, d := range []*Device{a, b, c} {
		enable(t, d)
	}
	for _, d := range []*Device{b, c} {
		paired(t, a, d)
		handshake(t, a, d, "lan")
	}
	path := filepath.Join(t.TempDir(), "paused.txt")
	data := bytes.Repeat([]byte("synthetic transfer\n"), 16<<10)
	if e := os.WriteFile(path, data, 0600); e != nil {
		t.Fatal(e)
	}
	if e := a.PublishFile(path); e != nil {
		t.Fatal(e)
	}
	p, e := NativeForHost(a, false)
	if e != nil {
		t.Fatal(e)
	}
	defer p.Close()
	rows := a.outgoing()
	var target deliveryRow
	for _, r := range rows {
		if r.Pin == b.Pin {
			target = r
		}
	}
	control := func(panel *Panel, action, id, pin string) bool {
		t.Helper()
		raw, _ := json.Marshal(controlCommand{Action: action, ItemID: id, Peer: Peer{Pin: pin}})
		var reply struct{ OK bool }
		if err := json.Unmarshal([]byte(panel.ControlJSON(string(raw))), &reply); err != nil {
			t.Fatal(err)
		}
		return reply.OK
	}
	if target.ID == "" || control(p, "pauseDelivery", target.ID, c.Pin) {
		t.Fatal("pause did not enforce the target")
	}
	tx, rx := net.Pipe()
	defer rx.Close()
	if err := rx.SetDeadline(time.Now().Add(4 * time.Second)); err != nil {
		t.Fatal(err)
	}
	grant := a.cfg.Peers[b.Pin].audience()
	done := make(chan error, 1)
	go func() {
		defer tx.Close()
		done <- a.offer(tx, b.Pin, "lan", grant, new(int))
	}()
	var offered []manifest
	if err := recv(rx, &offered); err != nil || len(offered) != 1 {
		t.Fatal(offered, err)
	}
	if err := send(rx, []string{offered[0].ID}); err != nil {
		t.Fatal(err)
	}
	if _, err := io.CopyN(io.Discard, rx, 48<<10); err != nil {
		t.Fatal(err)
	}
	if !control(p, "pauseDelivery", target.ID, b.Pin) {
		t.Fatal("running delivery could not be paused")
	}
	select {
	case err := <-done:
		if err == nil {
			t.Fatal("paused stream reported completion")
		}
	case <-time.After(time.Second):
		t.Fatal("pause left the original connection blocked")
	}

	handshake(t, a, c, "lan")
	if len(c.items(false)) != 1 {
		t.Fatal("pause prevented the other device from receiving")
	}
	reopened, e := Open(a.root)
	if e != nil {
		t.Fatal(e)
	}
	resumed, e := NativeForHost(reopened, false)
	if e != nil {
		t.Fatal(e)
	}
	defer resumed.Close()
	enable(t, reopened)
	handshake(t, reopened, b, "lan")
	rows = reopened.outgoing()
	if len(b.items(false)) != 0 || len(rows) != 1 || rows[0].Status != "paused" {
		t.Fatal("pause did not survive reopen", rows)
	}
	if !control(resumed, "resumeDelivery", target.ID, b.Pin) {
		t.Fatal("cannot continue a paused delivery")
	}
	handshake(t, reopened, b, "lan")
	items := b.items(false)
	if len(items) != 1 || items[0].From != a.Pin {
		t.Fatal("delivery was not stored with its authenticated source", items)
	}
	preview, err := b.ReceiptPreview(items[0].ID)
	if err != nil || !bytes.Equal(preview, data) {
		t.Fatal("continued delivery did not restart from byte zero", err)
	}
	payload, err := b.Export(items[0].ID)
	if err != nil {
		t.Fatal(err)
	}
	if err := os.WriteFile(payload, bytes.Repeat([]byte{0}, len(data)), 0600); err != nil {
		t.Fatal(err)
	}
	if _, err := b.ReceiptPreview(items[0].ID); err == nil {
		t.Fatal("modified receipt was exposed as a preview")
	}
}
