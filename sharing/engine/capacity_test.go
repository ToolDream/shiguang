package engine

import (
	"errors"
	"fmt"
	"os"
	"path/filepath"
	"strings"
	"testing"
	"time"
)

func TestIndependentRepeatedPathAtItemCeiling(t *testing.T) {
	a, b := device(t), device(t)
	enable(t, a)
	enable(t, b)
	paired(t, a, b)
	handshake(t, a, b, "lan")
	path := tempFile(t, "repeat.bin")
	if e := a.PublishFile(path); e != nil {
		t.Fatal(e)
	}
	handshake(t, a, b, "lan")
	if len(a.items(true)) != 0 || len(b.items(false)) != 1 {
		t.Fatal("baseline")
	}
	if e := a.PublishFile(path); e != nil {
		t.Fatal(e)
	}
	handshake(t, a, b, "lan")
	if len(a.items(true)) != 0 || len(b.items(false)) != 1 {
		t.Fatal("normal repeat")
	}
	for i := 1; i < maxItems; i++ {
		name := fmt.Sprintf("inbox-fixture-%03d.bin", i)
		data := []byte(name)
		if e := b.put("in", Item{ID: contentID(name, data), Name: name, Size: int64(len(data)), LANOnly: true}, data); e != nil {
			t.Fatal(e)
		}
	}
	if e := a.PublishFile(path); e != nil {
		t.Fatal(e)
	}
	handshake(t, a, b, "lan")
	if len(b.items(false)) != maxItems || len(a.items(true)) != 0 {
		t.Fatalf("same bytes already in receiver; inbox=%d sender pending=%d receiver capacity pending=%d", len(b.items(false)), len(a.items(true)), b.remaining[a.Pin][0])
	}
}

func TestDesktopLegacyCapacity(t *testing.T) {
	a, b := device(t), device(t)
	enable(t, a)
	enable(t, b)
	paired(t, a, b)
	handshake(t, a, b, "lan")
	var first string
	peer := a.cfg.Peers[b.Pin]
	grant := "v3:" + peer.Pin + ":" + peer.Grant + ":" + peer.RemoteGrant
	for i := 0; i < maxItems; i++ {
		id := writeV3Record(t, a.root, "out", fmt.Sprintf("legacy-%d", i), grant)
		if i == 0 {
			first = id
		}
	}
	a, e := Open(a.root)
	if e != nil {
		t.Fatal(e)
	}
	panel, e := PanelForHost(a, false)
	if e != nil {
		t.Fatal(e)
	}
	defer panel.Close()
	enable(t, a)
	if e = a.PublishFile(tempFile(t, "new-doc")); e != nil {
		t.Fatalf("old unusable desktop entries prevented path registration: %v", e)
	}
	if len(a.items(true)) != 1 {
		t.Fatal("desktop offered or counted retired entries")
	}
	// No old bytes were purged. Mobile interpreting its own v3 root still sees them.
	if _, e = os.Stat(filepath.Join(a.root, "out", first, "data")); e != nil {
		t.Fatal(e)
	}
	mobile, e := Open(a.root)
	if e != nil {
		t.Fatal(e)
	}
	if len(mobile.items(true)) != maxItems+1 {
		t.Fatal("lost mobile v3 bytes")
	}
}

// Multiple path events can refer to different bytes under the same name and
// size. A full inbox must ACK only matches and still offer its reverse transfer.
func TestCeilingProbeBoundAndReverse(t *testing.T) {
	a, b := device(t), device(t)
	enable(t, a)
	enable(t, b)
	paired(t, a, b)
	handshake(t, a, b, "lan")
	const name = "repeat.bin"
	storeInbox := func(name, value string) {
		data := []byte(value)
		if e := b.put("in", Item{ID: contentID(name, data), Name: name, Size: int64(len(data)), LANOnly: true}, data); e != nil {
			t.Fatal(e)
		}
	}
	storeInbox(name, "one")
	storeInbox(name, "two")
	for i := 2; i < maxItems-1; i++ {
		n := fmt.Sprintf("%d", i)
		storeInbox(n, n)
	}
	if e := b.publish("reply.txt", []byte("reverse")); e != nil {
		t.Fatal(e)
	}
	for _, v := range []string{"one", "one", "two", "one", "two", "two", "one", "two", "bad"} {
		path := filepath.Join(t.TempDir(), name)
		if e := os.WriteFile(path, []byte(v), 0600); e != nil {
			t.Fatal(e)
		}
		if e := a.PublishFile(path); e != nil {
			t.Fatal(e)
		}
	}
	handshake(t, a, b, "lan")
	if n := len(a.items(true)); n < 5 || n > 6 {
		t.Fatal("more than 4 probes, or incorrect ACK", n)
	}
	if _, e := a.Export(contentID("reply.txt", []byte("reverse"))); e != nil {
		t.Fatal("reverse path blocked", e)
	}
	for range 3 {
		handshake(t, a, b, "lan")
	}
	rest := a.items(true)
	if len(rest) != 1 || len(b.items(false)) != maxItems-1 {
		t.Fatal("bad full-box ACK", len(rest))
	}
	got, e := os.ReadFile(rest[0].Ref.Path)
	if e != nil || string(got) != "bad" {
		t.Fatal(string(got), e)
	}
}
func TestCeilingChecksWANAndCommittedBytes(t *testing.T) {
	a, b := device(t), device(t)
	enable(t, a)
	enable(t, b)
	key := strings.Repeat("ab", 32)
	approve(t, a, b, "direct", key)
	approve(t, b, a, "direct", key)
	handshake(t, a, b, "direct")
	const name = "file.bin"
	for _, tc := range []struct {
		data string
		lan  bool
	}{{"LAN", true}, {"WAN", false}} {
		v := []byte(tc.data)
		if e := b.put("in", Item{ID: contentID(name, v), Name: name, Size: 3, LANOnly: tc.lan}, v); e != nil {
			t.Fatal(e)
		}
	}
	// Combine full WAN budget with no staging headroom using accounting only.
	for i := 0; i < 8; i++ {
		id := contentID("quota", []byte{byte(i)})
		n := int64(MaxFile)
		if i == 0 {
			n -= 3
		}
		b.entries["in"+id] = Item{ID: id, Name: "quota", Size: n, Created: time.Now().Unix()}
	}
	free, e := freeBytes(b.root)
	if e != nil {
		t.Fatal(e)
	}
	b.stageBytes = free - reserveSpace
	p := filepath.Join(t.TempDir(), name)
	for _, v := range []string{"WAN", "LAN"} {
		os.WriteFile(p, []byte(v), 0600)
		if e := a.PublishFile(p); e != nil {
			t.Fatal(e)
		}
		handshake(t, a, b, "direct")
		want := 0
		if v == "LAN" {
			want = 1
		}
		if n := len(a.items(true)); n != want {
			t.Fatal(v, n)
		}
	}
	// Already-charged WAN object can be ACKed, but not if the actual committed
	// bytes were damaged or replaced, even if its index and length still match.
	stored, e := b.Export(contentID(name, []byte("WAN")))
	if e != nil {
		t.Fatal(e)
	}
	os.WriteFile(stored, []byte("bad"), 0600)
	os.WriteFile(p, []byte("WAN"), 0600)
	handshake(t, a, b, "direct")
	if len(a.items(true)) != 1 {
		t.Fatal("corrupt inbox falsely ACKed")
	}
	if b.wanBytes() != maxBytes {
		t.Fatal("WAN accounting changed")
	}
}

func TestFullInboxConcurrentAcknowledgements(t *testing.T) {
	b := device(t)
	enable(t, b)
	path := tempFile(t, "shared.bin")
	v, e := os.ReadFile(path)
	if e != nil {
		t.Fatal(e)
	}
	for i := 0; i < maxItems; i++ {
		n := fmt.Sprintf("in-%d", i)
		if i == 0 {
			n = filepath.Base(path)
		}
		if e = b.put("in", Item{ID: contentID(n, v), Name: n, Size: int64(len(v)), LANOnly: true}, v); e != nil {
			t.Fatal(e)
		}
	}
	peers := []*Device{device(t), device(t)}
	for _, a := range peers {
		enable(t, a)
		paired(t, a, b)
		handshake(t, a, b, "lan")
		if e := a.PublishFile(path); e != nil {
			t.Fatal(e)
		}
	}
	done := make(chan error, 2)
	for _, a := range peers {
		go func() { x, y := exchange(a, b, "lan"); done <- errors.Join(x, y) }()
	}
	for range peers {
		if e := <-done; e != nil {
			t.Fatal(e)
		}
	}
	for _, a := range peers {
		if len(a.items(true)) != 0 {
			t.Fatal("duplicate not confirmed")
		}
	}
	if len(b.items(false)) != maxItems || b.probeReaders != 0 {
		t.Fatal("leaked slot")
	}
}
func TestMetadataOnlyConfirmationCannotRecreateExpiredCandidate(t *testing.T) {
	d := device(t)
	name := "old"
	b := []byte{1}
	it := Item{ID: contentID(name, b), Name: name, Size: 1, LANOnly: true}
	if e := d.put("in", it, b); e != nil {
		t.Fatal(e)
	}
	it.Created = 1
	d.entries["in"+it.ID] = it
	t.Chdir(t.TempDir())
	if e := d.install("in", "", it); !errors.Is(e, errFull) {
		t.Fatal(e)
	}
	if _, e := os.Stat("meta"); !os.IsNotExist(e) {
		t.Fatal("wrote metadata without a private stage", e)
	}
}
