package engine

import (
	"bytes"
	"errors"
	"net"
	"os"
	"path/filepath"
	"strings"
	"testing"
	"time"
)

func device(t *testing.T) *Device {
	t.Helper()
	d, e := Open(t.TempDir())
	if e != nil {
		t.Fatal(e)
	}
	return d
}
func enable(t *testing.T, d *Device) {
	t.Helper()
	if e := d.enable(true); e != nil {
		t.Fatal(e)
	}
}
func approve(t *testing.T, a, b *Device, mode, key string) {
	t.Helper()
	if e := a.Approve(Peer{Pin: b.Pin, Mode: mode, Address: "127.0.0.1:43751", Key: key}); e != nil {
		t.Fatal(e)
	}
}
func exchange(a, b *Device, mode string) (error, error) {
	l, e := net.Listen("tcp4", "127.0.0.1:0")
	if e != nil {
		return e, e
	}
	defer l.Close()
	c, e := net.Dial("tcp4", l.Addr().String())
	if e != nil {
		return e, e
	}
	s, e := l.Accept()
	if e != nil {
		c.Close()
		return e, e
	}
	done := make(chan error, 1)
	go func() { defer s.Close(); done <- b.session(s, false, mode, a.Pin, "") }()
	ce := a.session(c, true, mode, b.Pin, "")
	c.Close()
	return ce, <-done
}
func TestPairOfflinePullAndRevocation(t *testing.T) {
	a, b := device(t), device(t)
	if a.Active() {
		t.Fatal("default on")
	}
	if e := a.publish("secret.txt", []byte("off")); e == nil {
		t.Fatal("published while off")
	}
	enable(t, a)
	enable(t, b)
	approve(t, a, b, "lan", "")
	if x, y := exchange(a, b, "lan"); x == nil || y == nil {
		t.Fatal("one-sided trust", x, y)
	}
	approve(t, b, a, "lan", "")
	handshake(t, a, b, "lan")
	for _, v := range []string{"first", "second", "first"} {
		if e := a.publish("同名.txt", []byte(v)); e != nil {
			t.Fatal(e)
		}
	}
	if e := b.publish("另一端.txt", []byte("reply")); e != nil {
		t.Fatal(e)
	}
	for i := 0; i < 2; i++ {
		if x, y := exchange(a, b, "lan"); x != nil || y != nil {
			t.Fatal(x, y)
		}
	}
	items := b.items(false)
	if len(items) != 2 || len(a.items(false)) != 1 {
		t.Fatal(items)
	}
	got := map[string]bool{}
	for _, it := range items {
		p, e := b.Export(it.ID)
		if e != nil {
			t.Fatal(e)
		}
		v, e := os.ReadFile(p)
		if e != nil {
			t.Fatal(e)
		}
		got[string(v)] = true
	}
	if !got["first"] || !got["second"] {
		t.Fatal(got)
	}
	reopened, e := Open(b.root)
	if e != nil || len(reopened.items(false)) != 2 || reopened.Pin != b.Pin {
		t.Fatal("restart", e)
	}
	if e = a.Revoke(b.Pin); e != nil {
		t.Fatal(e)
	}
	if x, y := exchange(b, a, "lan"); x == nil || y == nil {
		t.Fatal("revoked", x, y)
	}
}
func TestTransportPolicy(t *testing.T) {
	a, b := device(t), device(t)
	enable(t, a)
	enable(t, b)
	key := strings.Repeat("ab", 32)
	wrong := strings.Repeat("ac", 32)
	for _, mode := range []string{"direct", "relay", "lan"} {
		t.Run(mode, func(t *testing.T) {
			if mode != "lan" && a.Approve(Peer{Pin: b.Pin, Mode: mode, Address: "127.0.0.1:43751"}) == nil {
				t.Fatal("accepted missing key")
			}
			approve(t, a, b, mode, key)
			approve(t, b, a, mode, wrong)
			if x, y := exchange(a, b, mode); x == nil || y == nil {
				t.Fatal("wrong key", x, y)
			}
			approve(t, b, a, mode, key)
			if x, y := exchange(a, b, mode); x != nil || y != nil {
				t.Fatal(x, y)
			}
			if a.Approve(Peer{Pin: b.Pin, Mode: "lan", Address: "127.0.0.1:43751"}) == nil {
				t.Fatal("downgraded")
			}
		})
	}
	fake := device(t)
	enable(t, fake)
	approve(t, fake, a, "relay", key)
	l, e := net.Listen("tcp4", "127.0.0.1:0")
	if e != nil {
		t.Fatal(e)
	}
	defer l.Close()
	c, e := net.Dial("tcp4", l.Addr().String())
	if e != nil {
		t.Fatal(e)
	}
	s, e := l.Accept()
	if e != nil {
		t.Fatal(e)
	}
	go func() { defer s.Close(); fake.session(s, false, "relay", a.Pin, "") }()
	if e := a.session(c, true, "relay", b.Pin, ""); e == nil {
		t.Fatal("impersonation")
	}
	c.Close()
}
func TestStorageBoundary(t *testing.T) {
	a, b := device(t), device(t)
	enable(t, a)
	approve(t, a, b, "lan", "")
	for _, n := range []string{"../file", "/tmp/foo", "bad\\foo", "CON.txt", "bad:stream"} {
		if a.publish(n, []byte("x")) == nil {
			t.Fatal(n)
		}
	}
	if _, e := a.Export("../keys"); e == nil {
		t.Fatal("traversal")
	}
	link := filepath.Join(t.TempDir(), "link")
	if e := os.Symlink(filepath.Join(a.root, "device.json"), link); e == nil && a.PublishFile(link) == nil {
		t.Fatal("followed link")
	}
	if a.publish("large", bytes.Repeat([]byte("x"), MaxFile+1)) == nil {
		t.Fatal("oversize")
	}
}

func TestRevokingOneRecipientPreservesOthers(t *testing.T) {
	a, b, c := device(t), device(t), device(t)
	for _, d := range []*Device{a, b, c} {
		enable(t, d)
	}
	for _, d := range []*Device{b, c} {
		approve(t, a, d, "lan", "")
		approve(t, d, a, "lan", "")
		handshake(t, a, d, "lan")
	}
	if e := a.publish("queued", []byte("private")); e != nil {
		t.Fatal(e)
	}
	if e := a.Revoke(b.Pin); e != nil {
		t.Fatal(e)
	}
	approve(t, a, b, "lan", "")
	if x, y := exchange(b, a, "lan"); x != nil || y != nil || len(b.items(false)) != 0 {
		t.Fatal("old grant resurrected", x, y)
	}
	if x, y := exchange(c, a, "lan"); x != nil || y != nil || len(c.items(false)) != 1 {
		t.Fatal("other approved peer lost its file", x, y)
	}
	if e := a.publish("queued", []byte("private")); e != nil {
		t.Fatal(e)
	}
	if x, y := exchange(b, a, "lan"); x != nil || y != nil || len(b.items(false)) != 1 {
		t.Fatal("explicit re-copy not offered", x, y)
	}
}
func TestRejectNetworkFileNameAndTamper(t *testing.T) {
	d := device(t)
	enable(t, d)
	for _, name := range []string{"..", "folder/file", "file:stream", "PRN.txt", "COM¹.bin"} {
		it := Item{ID: contentID(name, []byte("a")), Name: name, Size: 1}
		if e := d.put("in", it, []byte("a")); e == nil {
			t.Fatal("accepted", name)
		}
	}
	it := Item{ID: contentID("ok", []byte("a")), Name: "ok", Size: 1}
	if e := d.put("in", it, []byte("b")); e == nil || len(d.items(false)) != 0 {
		t.Fatal("damaged payload committed")
	}
}

func TestStaleClipboardEventsStayStopped(t *testing.T) {
	a, b := device(t), device(t)
	enable(t, a)
	approve(t, a, b, "lan", "")
	enable(t, b)
	approve(t, b, a, "lan", "")
	handshake(t, a, b, "lan")
	old, ok := a.Ticket()
	if !ok {
		t.Fatal("no grant")
	}
	a.enable(false)
	enable(t, a)
	file := filepath.Join(t.TempDir(), "fresh.txt")
	os.WriteFile(file, []byte("bytes"), 0600)
	if a.FileAt(old, file) == nil || a.PNGAt(old, []byte("capture")) == nil || len(a.items(true)) != 0 {
		t.Fatal("old work escaped into new session")
	}
	if e := a.PublishFile(file); e != nil {
		t.Fatal(e)
	}
}

func TestRejectPublicAddressAsLAN(t *testing.T) {
	a, b := device(t), device(t)
	enable(t, a)
	if e := a.Approve(Peer{Pin: b.Pin, Mode: "lan", Address: "203.0.113.12:43751"}); e == nil {
		t.Fatal("public address accepted as LAN")
	}
}

func handshake(t *testing.T, a, b *Device, mode string) {
	t.Helper()
	if x, y := exchange(a, b, mode); x != nil || y != nil {
		t.Fatal(x, y)
	}
}
func TestReceiverReapprovalAndOfflineGrant(t *testing.T) {
	a, b := device(t), device(t)
	enable(t, a)
	enable(t, b)
	approve(t, a, b, "lan", "")
	approve(t, b, a, "lan", "")
	if a.publish("before", []byte("unknown generation")) == nil {
		t.Error("queued before peer generation known")
	}
	handshake(t, a, b, "lan")
	if e := a.publish("old", []byte("pending")); e != nil {
		t.Fatal(e)
	}
	if e := b.Revoke(a.Pin); e != nil {
		t.Fatal(e)
	}
	approve(t, b, a, "lan", "")
	handshake(t, b, a, "lan")
	if len(b.items(false)) != 0 {
		t.Fatal("receiver's old queue was disclosed")
	}
	a2, e := Open(a.root)
	if e != nil {
		t.Fatal(e)
	}
	enable(t, a2)
	if e = a2.publish("new", []byte("offline")); e != nil {
		t.Fatal(e)
	}
	handshake(t, b, a2, "lan")
	if len(b.items(false)) != 1 || b.items(false)[0].Name != "new" {
		t.Fatal("lost offline delivery")
	}
}
func TestPartialQuotaAllowsReverseSync(t *testing.T) {
	a, b := device(t), device(t)
	enable(t, a)
	enable(t, b)
	approve(t, a, b, "lan", "")
	approve(t, b, a, "lan", "")
	handshake(t, a, b, "lan")
	for i := 0; i < maxItems-2; i++ {
		v := []byte{byte(i)}
		if e := b.put("in", Item{ID: contentID("x", v), Name: "x", Size: 1}, v); e != nil {
			t.Fatal(e)
		}
	}
	for _, x := range []string{"one", "two"} {
		if e := a.publish(x, []byte(x)); e != nil {
			t.Fatal(e)
		}
	}
	if e := b.publish("reply", []byte("back")); e != nil {
		t.Fatal(e)
	}
	handshake(t, a, b, "lan")
	if len(b.items(false)) != maxItems-1 || len(a.items(false)) != 1 {
		t.Fatal("forward subset/reverse reply missing")
	}
	if a.remaining[b.Pin][1] != 1 || b.remaining[a.Pin][0] != 1 {
		t.Fatal("pending status missing")
	}
}

func TestByteBudgetSkipsOversizedOfferBeforeSmall(t *testing.T) {
	d := device(t)
	enable(t, d)
	// Seed only the receiver's accounting index; the pull will never request those payloads.
	for i := 0; i < 8; i++ {
		size := MaxFile
		if i == 0 {
			size -= 3
		}
		id := contentID("kept", []byte{byte(i)})
		d.entries["in"+id] = Item{ID: id, Name: "kept", Created: time.Now().Unix(), Size: int64(size)}
	}
	big := manifest{contentID("big", []byte("1234")), "big", 4, false}
	small := manifest{contentID("ok", []byte("123")), "ok", 3, false}
	c, s := net.Pipe()
	defer c.Close()
	done := make(chan error, 1)
	go func() {
		defer s.Close()
		s.SetDeadline(time.Now().Add(2 * time.Second))
		if e := send(s, []manifest{big, small}); e != nil {
			done <- e
			return
		}
		var ids []string
		if e := recv(s, &ids); e != nil {
			done <- e
			return
		}
		if len(ids) != 1 || ids[0] != small.ID {
			done <- errors.New("wrong requested subset")
			return
		}
		if _, e := s.Write([]byte("123")); e != nil {
			done <- e
			return
		}
		var n int
		if e := recv(s, &n); e != nil || n != 1 {
			done <- errors.New("pending status lost")
			return
		}
		done <- nil
	}()
	pending := 0
	if e := d.pull(c, "test", "direct", func() bool { return true }, &pending); e != nil {
		t.Fatal(e)
	}
	if e := <-done; e != nil || pending != 1 {
		t.Fatal(e, pending)
	}
}
