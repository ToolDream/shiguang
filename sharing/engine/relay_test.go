package engine

import (
	"bytes"
	"context"
	"io"
	"net"
	"os"
	"shiguang/sharing/relay"
	"strings"
	"sync"
	"testing"
	"time"
)

// Observe only bytes entering the actual relay, not the endpoint's plaintext.
type tapListener struct {
	net.Listener
	mu   sync.Mutex
	wire bytes.Buffer
}
type tapConn struct {
	net.Conn
	l *tapListener
}

func (l *tapListener) Accept() (net.Conn, error) {
	c, e := l.Listener.Accept()
	if e != nil {
		return nil, e
	}
	return &tapConn{c, l}, nil
}
func (c *tapConn) Read(b []byte) (int, error) {
	n, e := c.Conn.Read(b)
	c.l.mu.Lock()
	c.l.wire.Write(b[:n])
	c.l.mu.Unlock()
	return n, e
}
func TestBlindRelayDeliversAuthenticatedBytes(t *testing.T) {
	raw, e := net.Listen("tcp", "127.0.0.1:0")
	if e != nil {
		t.Fatal(e)
	}
	l := &tapListener{Listener: raw}
	ctx, cancel := context.WithTimeout(context.Background(), 8*time.Second)
	defer cancel()
	stopped := make(chan struct{})
	go func() {
		permit, _ := relay.Admission(strings.Repeat("7e", 32))
		relay.Serve(ctx, l, []string{permit})
		close(stopped)
	}()
	defer func() { cancel(); <-stopped }()
	a, b := device(t), device(t)
	enable(t, a)
	enable(t, b)
	key := strings.Repeat("7e", 32)
	ap := Peer{Pin: b.Pin, Address: l.Addr().String(), Mode: "relay", Key: key}
	bp := Peer{Pin: a.Pin, Address: ap.Address, Mode: "relay", Key: key}
	if e = a.Approve(ap); e != nil {
		t.Fatal(e)
	}
	if e = b.Approve(bp); e != nil {
		t.Fatal(e)
	}
	handshake(t, a, b, "relay")
	marker := []byte("only the recipient should read this text")
	name := "never-show-the-relay.txt"
	if e = a.publish(name, marker); e != nil {
		t.Fatal(e)
	}
	done := make(chan error, 1)
	go func() { done <- NewRuntime(a).connect(ctx, ap) }()
	e = NewRuntime(b).connect(ctx, bp)
	ae := <-done
	if e != nil || ae != nil {
		t.Fatal(e, ae)
	}
	items := b.items(false)
	if len(items) != 1 {
		t.Fatal(items)
	}
	path, e := b.Export(items[0].ID)
	if e != nil {
		t.Fatal(e)
	}
	data, e := os.ReadFile(path)
	if e != nil || !bytes.Equal(data, marker) {
		t.Fatal("content changed", e)
	}
	l.mu.Lock()
	wire := bytes.Clone(l.wire.Bytes())
	l.mu.Unlock()
	if len(wire) < len(marker)+100 || !bytes.Contains(wire, []byte("SGR1")) {
		t.Fatal("empty wire observation")
	}
	for _, private := range [][]byte{marker, []byte(name), []byte(key), []byte(a.Pin), []byte(b.Pin)} {
		if bytes.Contains(wire, private) {
			t.Fatal("relay observed private material")
		}
	}
}
func TestIncompleteAndExpiredItems(t *testing.T) {
	a := device(t)
	enable(t, a)
	b := []byte("incomplete-data-test")
	m := manifest{contentID("a", b), "a", int64(len(b)), false}
	c, s := net.Pipe()
	go func() {
		defer s.Close()
		send(s, []manifest{m})
		var want []string
		recv(s, &want)
		io.Copy(s, bytes.NewReader(b[:2]))
	}()
	if e := a.pull(c, "test", "direct", func() bool { return true }, new(int)); e == nil || len(a.items(false)) != 0 {
		t.Fatal("partial published")
	}
	c.Close()
	it := Item{ID: m.ID, Name: m.Name, Size: m.Size}
	if e := a.put("in", it, b); e != nil {
		t.Fatal(e)
	}
	p, e := a.Export(it.ID)
	if e != nil {
		t.Fatal(e)
	}
	it = a.entries["in"+it.ID]
	it.Created = time.Now().Add(-retention - time.Minute).Unix()
	a.entries["in"+it.ID] = it
	if _, e = a.Export(it.ID); e == nil {
		t.Fatal("expired item exported")
	}
	if _, e = os.Stat(p); !os.IsNotExist(e) {
		t.Fatal("expired bytes still present")
	}
}
func TestSourceQuotaAndNoRepublishingInbox(t *testing.T) {
	a, b, c := device(t), device(t), device(t)
	for _, d := range []*Device{a, b, c} {
		enable(t, d)
	}
	approve(t, a, b, "lan", "")
	approve(t, b, a, "lan", "")
	approve(t, b, c, "lan", "")
	approve(t, c, b, "lan", "")
	handshake(t, a, b, "lan")
	handshake(t, b, c, "lan")
	if e := a.publish("a", []byte("not forwarded")); e != nil {
		t.Fatal(e)
	}
	if x, y := exchange(b, a, "lan"); x != nil || y != nil {
		t.Fatal(x, y)
	}
	if x, y := exchange(c, b, "lan"); x != nil || y != nil || len(c.items(false)) != 0 {
		t.Fatal("forwarded inbox", x, y)
	}
	for i := 0; i < maxItems-1; i++ {
		if e := a.publish("b", []byte{byte(i)}); e != nil {
			t.Fatal(e)
		}
	}
	if e := a.publish("extra", nil); e == nil {
		t.Fatal("quota bypass")
	}
}
