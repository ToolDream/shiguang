package engine

import (
	"fmt"
	"net"
	"os"
	"path/filepath"
	"strings"
	"sync"
	"testing"
	"time"
)

func paired(t *testing.T, a, b *Device) {
	t.Helper()
	approve(t, a, b, "lan", "")
	approve(t, b, a, "lan", "")
}
func tempFile(t *testing.T, name string) string {
	t.Helper()
	p := filepath.Join(t.TempDir(), name)
	if e := os.WriteFile(p, []byte(name), 0600); e != nil {
		t.Fatal(e)
	}
	return p
}
func statusOf(p *Panel, pin string) string {
	for _, v := range p.state().(map[string]any)["Peers"].([]publicPeer) {
		if v.Pin == pin {
			return v.Status
		}
	}
	return ""
}

func TestPeerStorageOutageNeverEnablesEarlyPublication(t *testing.T) {
	a, b := device(t), device(t)
	enable(t, a)
	enable(t, b)
	paired(t, a, b)
	moved := b.root + ".unavailable"
	if e := os.Rename(b.root, moved); e != nil {
		t.Fatal(e)
	}
	x, y := exchange(a, b, "lan")
	if e := os.Rename(moved, b.root); e != nil {
		t.Fatal(e)
	}
	if x == nil || y == nil {
		t.Fatal("first session should fail", x, y)
	}
	a2, e := Open(a.root)
	if e != nil {
		t.Fatal(e)
	}
	enable(t, a2)
	ticket, _ := a2.Ticket()
	if e := a2.PublishFile(tempFile(t, "before-confirmation")); e == nil {
		t.Error("failed first session granted offline permission")
	}
	handshake(t, a2, b, "lan")
	if e := a2.PNGAt(ticket, []byte("captured too early")); e == nil {
		t.Fatal("first successful sync retrospectively authorized a screenshot")
	}
	if len(b.items(false)) != 0 {
		t.Fatal("first successful sync disclosed pre-confirmation file")
	}
	if e := a2.PublishFile(tempFile(t, "after-confirmation")); e != nil {
		t.Fatal(e)
	}
	handshake(t, a2, b, "lan")
	if len(b.items(false)) != 1 || b.items(false)[0].Name != "after-confirmation" {
		t.Fatal("confirmed send lost")
	}
}
func TestCapturedRecipientsCanShrinkButNeverGrow(t *testing.T) {
	a, b, c, d := device(t), device(t), device(t), device(t)
	for _, v := range []*Device{a, b, c, d} {
		enable(t, v)
	}
	paired(t, a, b)
	handshake(t, a, b, "lan")
	paired(t, a, d)
	handshake(t, a, d, "lan")
	ticket, _ := a.Ticket()
	src := tempFile(t, "copied")
	paired(t, a, c)
	handshake(t, a, c, "lan")
	if e := a.Revoke(d.Pin); e != nil {
		t.Fatal(e)
	}
	approve(t, a, d, "lan", "")
	handshake(t, a, d, "lan")
	if e := a.FileAt(ticket, src); e != nil {
		t.Fatal("stable recipient lost file", e)
	}
	if e := a.PNGAt(ticket, []byte("png")); e != nil {
		t.Fatal("stable recipient lost screenshot", e)
	}
	for _, v := range []*Device{b, c, d} {
		handshake(t, a, v, "lan")
	}
	if len(b.items(false)) != 2 || len(c.items(false)) != 0 || len(d.items(false)) != 0 {
		t.Fatal("wrong file/screenshot audience")
	}
}
func TestCurrentConfigurationStatus(t *testing.T) {
	a, b := device(t), device(t)
	enable(t, a)
	enable(t, b)
	paired(t, a, b)
	p, e := PanelFor(a)
	if e != nil {
		t.Fatal(e)
	}
	defer p.Close()
	p.Report(a.PublishFile(tempFile(t, "before")))
	handshake(t, a, b, "lan")
	p.Report(a.PublishFile(tempFile(t, "after")))
	handshake(t, a, b, "lan")
	msg := p.state().(map[string]any)["Notice"].(string)
	if strings.Contains(msg, "尚未完成") || !strings.Contains(msg, "已加入") {
		t.Errorf("contradictory status: %s", msg)
	}
	old, _ := a.Ticket()
	approve(t, a, b, "lan", strings.Repeat("21", 32))
	if e := a.PNGAt(old, []byte("old config")); e == nil {
		t.Error("old key's ticket valid under new key")
	}
	if msg := statusOf(p, b.Pin); strings.Contains(msg, "上次同步") || !strings.Contains(msg, "待") {
		t.Errorf("untested config shown as ready: %s", msg)
	}
	if x, y := exchange(b, a, "lan"); x == nil || y == nil {
		t.Fatal("key mismatch accepted")
	}
	if msg := statusOf(p, b.Pin); !strings.Contains(msg, "密钥") {
		t.Errorf("missing current authentication error: %s", msg)
	}
}

// Hold the encrypted server write *after* local completion was persisted but
// before its peer can receive the receipt. Both sides run the normal TLS protocol.
type heldReceipt struct {
	net.Conn
	device      *Device
	pin         string
	at, release chan struct{}
	once        sync.Once
}

func (c *heldReceipt) Write(p []byte) (int, error) {
	c.device.mu.Lock()
	waiting := c.device.cfg.Peers[c.pin].Phase == completed
	c.device.mu.Unlock()
	if waiting {
		c.once.Do(func() { close(c.at); <-c.release })
	}
	return c.Conn.Write(p)
}
func TestInterruptedReceiptAndStaleConfiguration(t *testing.T) {
	for _, replace := range []bool{false, true} {
		a, b := device(t), device(t)
		enable(t, a)
		enable(t, b)
		paired(t, a, b)
		client, server := net.Pipe()
		gate := &heldReceipt{Conn: server, device: b, pin: a.Pin, at: make(chan struct{}), release: make(chan struct{})}
		done := make(chan error, 2)
		go func() { defer client.Close(); done <- a.session(client, true, "lan", b.Pin, "") }()
		go func() { defer server.Close(); done <- b.session(gate, false, "lan", a.Pin, "") }()
		select {
		case <-gate.at:
		case <-time.After(2 * time.Second):
			client.Close()
			close(gate.release)
			t.Fatal("receipt not reached")
		}
		if e := a.publish("before", []byte("early")); e == nil {
			t.Error("local completion alone grants permission")
		}
		if replace {
			approve(t, a, b, "lan", strings.Repeat("23", 32))
			approve(t, b, a, "lan", strings.Repeat("23", 32))
			handshake(t, a, b, "lan")
		} else {
			client.Close()
		}
		close(gate.release)
		if x, y := <-done, <-done; x == nil || y == nil {
			t.Fatal("old session completed", x, y)
		}
		reopened, e := Open(a.root)
		if e != nil {
			t.Fatal(e)
		}
		enable(t, reopened)
		if replace {
			if e := reopened.publish("authorized", []byte("new-key")); e != nil {
				t.Fatal("old interrupted session disturbed newer success", e)
			}
			handshake(t, reopened, b, "lan")
			if len(b.items(false)) != 1 {
				t.Fatal("new configuration lost")
			}
		} else {
			if e := reopened.publish("unconfirmed", []byte("no receipt")); e == nil {
				t.Fatal("restart promoted interrupted completion")
			}
			handshake(t, reopened, b, "lan")
			if len(b.items(false)) != 0 {
				t.Fatal("interrupted event disclosed")
			}
		}
	}
}
func TestLegacyObservedGrantIsNotReady(t *testing.T) {
	a, b := device(t), device(t)
	enable(t, a)
	enable(t, b)
	paired(t, a, b)
	p := a.cfg.Peers[b.Pin]
	p.RemoteGrant = b.cfg.Peers[a.Pin].Grant
	a.cfg.Peers[b.Pin] = p
	if e := a.save(); e != nil {
		t.Fatal(e)
	}
	data := []byte("from fix1")
	for i := 0; i < maxItems; i++ {
		name := fmt.Sprintf("old-%03d", i)
		if e := a.put("out", Item{ID: contentID(name, data), Name: name, Size: int64(len(data)), Audience: []string{p.Grant + ":" + p.RemoteGrant}}, data); e != nil {
			t.Fatal(e)
		}
	}
	a2, e := Open(a.root)
	if e != nil {
		t.Fatal(e)
	}
	enable(t, a2)
	if e := a2.publish("before", data); e == nil {
		t.Fatal("legacy observed grant promoted on open")
	}
	handshake(t, a2, b, "lan")
	handshake(t, a2, b, "lan")
	if len(b.items(false)) != 0 {
		t.Fatal("legacy queue promoted")
	}
	panel, e := PanelFor(a2)
	if e != nil {
		t.Fatal(e)
	}
	defer panel.Close()
	if out := panel.state().(map[string]any)["Out"]; out != 0 {
		t.Fatal("retired entries visible in send quota", out)
	}
	if e := a2.publish("fresh", data); e != nil {
		t.Fatal(e)
	}
	if e := b.publish("reverse", data); e != nil {
		t.Fatal(e)
	}
	handshake(t, a2, b, "lan")
	if len(b.items(false)) != 1 || b.items(false)[0].Name != "fresh" || len(a2.items(false)) != 1 || a2.items(false)[0].Name != "reverse" {
		t.Fatal("fresh two-way exchange failed")
	}

}

func TestDuplicateCopyDoesNotReplaceNewerAudience(t *testing.T) {
	a, b, c := device(t), device(t), device(t)
	for _, v := range []*Device{a, b, c} {
		enable(t, v)
	}
	paired(t, a, b)
	handshake(t, a, b, "lan")
	first, _ := a.Ticket()
	paired(t, a, c)
	handshake(t, a, c, "lan")
	second, _ := a.Ticket()
	for _, ticket := range []EventTicket{second, first} {
		if e := a.PNGAt(ticket, []byte("same image")); e != nil {
			t.Fatal(e)
		}
	}
	handshake(t, a, b, "lan")
	handshake(t, a, c, "lan")
	if len(b.items(false)) != 1 || len(c.items(false)) != 1 {
		t.Fatal("delayed duplicate removed recipient of a separate authorized copy")
	}
}
