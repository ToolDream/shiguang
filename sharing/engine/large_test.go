package engine

import (
	"bytes"
	"crypto/sha256"
	"errors"
	"fmt"
	"io"
	"math"
	"net"
	"os"
	"path/filepath"
	"runtime"
	"strings"
	"testing"
	"time"
)

func TestLargeOfflineLAN(t *testing.T) {
	if os.Getenv("SG_TEST_LARGE") != "1" {
		t.Skip("needs 2 GiB free temp disk; SG_TEST_LARGE=1")
	}
	a, b := device(t), device(t)
	if free, e := freeBytes(a.root); e != nil || free < 2<<30 {
		t.Fatalf("need 2 GiB free: %d, %v", free, e)
	}
	enable(t, a)
	enable(t, b)
	approve(t, a, b, "lan", "")
	approve(t, b, a, "lan", "")
	handshake(t, a, b, "lan")
	roots := []string{a.root, b.root}
	var sums [2]string
	var start, end runtime.MemStats
	runtime.GC()
	runtime.ReadMemStats(&start)
	for i, d := range []*Device{a, b} {
		p := filepath.Join(t.TempDir(), fmt.Sprintf("source%d.bin", i))
		f, e := os.Create(p)
		if e != nil {
			t.Fatal(e)
		}
		h := sha256.New()
		w := io.MultiWriter(f, h)
		buf := make([]byte, 64<<10)
		for j := 0; j < 257*16+1; j++ {
			buf[0] = byte(i + 1)
			buf[1] = byte(j)
			if _, e = w.Write(buf); e != nil {
				t.Fatal(e)
			}
		}
		if e = f.Close(); e != nil {
			t.Fatal(e)
		}
		sums[i] = fmt.Sprintf("%x", h.Sum(nil))
		if i == 0 {
			e = d.PublishFile(p)
		} else {
			f, e2 := os.Open(p)
			if e2 != nil {
				t.Fatal(e2)
			}
			if e = d.mobileBegin(false); e == nil {
				var snap string
				snap, e = d.MobileCapture()
				if e == nil {
					e = d.MobileFile(snap, filepath.Base(p), f)
				}
			}
			f.Close()
			if e == nil {
				e = os.Remove(p)
			}
		}
		if e != nil {
			t.Fatal(e)
		}
		if i == 0 {
			var stored int64
			e = filepath.Walk(filepath.Join(d.root, "out"), func(_ string, info os.FileInfo, e error) error {
				if e == nil && info.Mode().IsRegular() {
					stored += info.Size()
				}
				return e
			})
			t.Logf("desktop offline spool: %d bytes for a %d-byte path", stored, 257<<20+65536)
			if e != nil || stored > 8192 {
				t.Fatalf("offline desktop stored %d bytes, want only a path record: %v", stored, e)
			}
		}
	}
	a, e := Open(roots[0])
	if e != nil {
		t.Fatal(e)
	}
	b, e = Open(roots[1])
	if e != nil {
		t.Fatal(e)
	}
	enable(t, a)
	enable(t, b)
	handshake(t, a, b, "lan")
	for i, d := range []*Device{b, a} {
		items := d.items(false)
		if len(items) != 1 {
			t.Fatal(items)
		}
		path, e := d.Export(items[0].ID)
		if e != nil {
			t.Fatal(e)
		}
		f, e := os.Open(path)
		if e != nil {
			t.Fatal(e)
		}
		h := sha256.New()
		n, e := io.Copy(h, f)
		f.Close()
		if e != nil || fmt.Sprintf("%x", h.Sum(nil)) != sums[i] {
			t.Fatal(n, e)
		}
		t.Logf("export %d bytes sha256 %s", n, sums[i])
	}
	runtime.ReadMemStats(&end)
	t.Logf("Go total allocated during bidirectional stream: %d bytes", end.TotalAlloc-start.TotalAlloc)
	if end.TotalAlloc-start.TotalAlloc > 128<<20 {
		t.Fatal("payload-sized allocations")
	}
}

// Seed legacy-format fixtures in upgrade/quota tests using the real installer.
func (d *Device) put(dir string, it Item, b []byte) error {
	if !validItem(it) || int64(len(b)) != it.Size || contentID(it.Name, b) != it.ID {
		return denied
	}
	// Tests with legacy-out fixtures may already hold d.mu.
	tmp, e := os.MkdirTemp(filepath.Join(d.root, dir), ".stage-")
	if e != nil {
		return e
	}
	defer os.RemoveAll(tmp)
	p := filepath.Join(tmp, "data")
	if dir == "in" {
		p = filepath.Join(tmp, "payload", it.Name)
		if e = os.Mkdir(filepath.Dir(p), 0700); e != nil {
			return e
		}
	}
	if e = os.WriteFile(p, b, 0600); e != nil {
		return e
	}
	if dir == "in" {
		st, e := os.Stat(p)
		if e != nil {
			return e
		}
		return d.installWithProof(dir, tmp, it, &inboxProof{it.ID, st})
	}
	return d.install(dir, tmp, it)
}

func TestPathDeliveryUsesCurrentFileAndOriginalPeers(t *testing.T) {
	a, b, c, later := device(t), device(t), device(t), device(t)
	for _, p := range []*Device{a, b, c, later} {
		enable(t, p)
	}
	for _, p := range []*Device{b, c} {
		paired(t, a, p)
		handshake(t, a, p, "lan")
	}
	base := t.TempDir()
	dir := filepath.Join(base, "docs")
	os.Mkdir(dir, 0700)
	write := func(name, value string) {
		t.Helper()
		if e := os.WriteFile(filepath.Join(dir, name), []byte(value), 0600); e != nil {
			t.Fatal(e)
		}
	}
	for _, name := range []string{"edit", "move", "deleted", "link"} {
		write(name, "old")
		if e := a.PublishFile(filepath.Join(dir, name)); e != nil {
			t.Fatal(e)
		}
	}
	// Cold reopen with no source fds. Atomic-save editors may replace the inode.
	a, e := Open(a.root)
	if e != nil {
		t.Fatal(e)
	}
	enable(t, a)
	paired(t, a, later)
	handshake(t, a, later, "lan")
	os.Remove(filepath.Join(dir, "edit"))
	write("edit", "for b")
	os.Rename(filepath.Join(dir, "move"), filepath.Join(dir, "elsewhere"))
	os.Remove(filepath.Join(dir, "deleted"))
	os.Remove(filepath.Join(dir, "link"))
	os.Symlink(filepath.Join(dir, "elsewhere"), filepath.Join(dir, "link"))
	check := func(peer *Device, version string) {
		t.Helper()
		handshake(t, a, peer, "lan")
		items := peer.items(false)
		if len(items) != 1 || items[0].ID != contentID("edit", []byte(version)) {
			t.Fatal(items)
		}
	}
	check(b, "for b")
	write("edit", "for c")
	check(c, "for c")
	check(b, "for b")
	// Parent swapped even for a regular replacement leaf: must not disclose it.
	os.Rename(dir, dir+"-saved")
	os.Mkdir(dir, 0700)
	write("deleted", "private replacement")
	check(b, "for b")
	handshake(t, a, later, "lan")
	if len(later.items(false)) != 0 {
		t.Fatal("late grant disclosed")
	}
	if !strings.Contains(a.eventMessage, "不可用") {
		t.Fatal("missing source warning", a.eventMessage)
	}
}

func TestLargePolicyAndChangedWANReference(t *testing.T) {
	a, b, w := device(t), device(t), device(t)
	for _, d := range []*Device{a, b, w} {
		enable(t, d)
	}
	paired(t, a, b)
	handshake(t, a, b, "lan")
	key := strings.Repeat("aa", 32)
	approve(t, a, w, "direct", key)
	approve(t, w, a, "direct", key)
	handshake(t, a, w, "direct")
	p := filepath.Join(t.TempDir(), "edit")
	os.WriteFile(p, []byte("tiny"), 0600)
	if e := a.PublishFile(p); e != nil {
		t.Fatal(e)
	}
	f, e := os.OpenFile(p, os.O_RDWR, 0)
	if e != nil {
		t.Fatal(e)
	}
	defer f.Close()
	// A previously registered WAN-eligible file grows before its peer connects.
	if e = f.Truncate(MaxFile + 1); e != nil {
		t.Fatal(e)
	}
	handshake(t, a, w, "direct")
	if len(w.items(false)) != 0 {
		t.Fatal("WAN downloaded an enlarged source")
	}
	// Exercise queue, persistent metadata and wire lengths without allocating or
	// truncating a multi-GiB test file (not all filesystems make truncation sparse).
	tk, _ := a.Ticket()
	ref := *a.items(true)[0].Ref
	for _, size := range []int64{1<<31 + 1, 1<<32 + 1} {
		if e = a.queueReference(tk, ref, size); e != nil {
			t.Fatal(e)
		}
		found := false
		for _, it := range a.items(true) {
			if it.Size == size {
				if !it.LANOnly || len(it.Audience) != 1 {
					t.Fatal("WAN large audience", it)
				}
				var wire bytes.Buffer
				if e = send(&wire, manifest{it.ID, it.Name, size, true}); e != nil {
					t.Fatal(e)
				}
				var m manifest
				if e = recv(&wire, &m); e != nil || m.Size != size {
					t.Fatal("wire length", m.Size, e)
				}
				found = true
			}
		}
		if !found || a.wanBytes() != 4 {
			t.Fatal("lost 64-bit length or WAN quota")
		}
	}
	handshake(t, a, w, "direct")
	if len(w.items(false)) != 0 {
		t.Fatal("WAN fetched mixed large file")
	}
	if e = a.publish("small", []byte("ok")); e != nil {
		t.Fatal(e)
	}
	handshake(t, a, w, "direct")
	if len(w.items(false)) != 1 {
		t.Fatal("LAN exhausted WAN byte budget")
	}
	// Changing an approved LAN peer to WAN does not inherit its old generation.
	approve(t, a, b, "direct", key)
	approve(t, b, a, "direct", key)
	handshake(t, a, b, "direct")
	if len(b.items(false)) != 0 {
		t.Fatal("old LAN grant survived mode change")
	}
}
func TestNoVisiblePartialStage(t *testing.T) {
	d := device(t)
	data := []byte("abc")
	id := contentID("doc", data)
	for _, tc := range []struct {
		name string
		wire []byte
		live bool
		sum  string
	}{
		{"short", data[:1], true, id}, {"bad-digest", data, true, strings.Repeat("a", 64)}, {"revoked", data, false, id},
	} {
		t.Run(tc.name, func(t *testing.T) {
			c, s := net.Pipe()
			defer c.Close()
			done := make(chan struct{})
			go func() {
				defer close(done)
				defer s.Close()
				s.SetDeadline(time.Now().Add(time.Second))
				send(s, []manifest{{id, "doc", 3, true}})
				var ids []string
				if recv(s, &ids) != nil {
					return
				}
				s.Write(tc.wire)
				if len(tc.wire) == 3 {
					send(s, tc.sum)
				}
			}()
			// Stop before the final commit, after the manifest and payload have arrived.
			calls := 0
			e := d.pull(c, "test", "lan", func() bool { calls++; return tc.live || calls < 3 }, new(int))
			c.Close()
			<-done
			if e == nil {
				t.Fatal("partial accepted")
			}
			ls, _ := os.ReadDir(filepath.Join(d.root, "in"))
			if len(ls) != 0 || len(d.items(false)) != 0 {
				t.Fatal(ls)
			}
		})
	}
	if _, e := d.reserve(math.MaxInt64); !errors.Is(e, errSpace) {
		t.Fatal(e)
	}
	// Even a duplicate large item cannot evade WAN validation.
	d.entries["in"+id] = Item{ID: id, Name: "doc", LANOnly: true, Size: MaxFile + 1, Created: time.Now().Unix()}
	for _, mode := range []string{"direct", "relay"} {
		c, s := net.Pipe()
		go func() { defer s.Close(); send(s, []manifest{{id, "doc", MaxFile + 1, false}}) }()
		if e := d.pull(c, "test", mode, func() bool { return true }, new(int)); e == nil {
			t.Fatal("oversized WAN duplicate accepted")
		}
		c.Close()
	}
}

func TestSteadyProgressOutlivesIdleWindow(t *testing.T) {
	c, s := net.Pipe()
	defer c.Close()
	defer s.Close()
	conn := progressConn{Conn: c, idle: 150 * time.Millisecond}
	done := make(chan struct{})
	go func() {
		defer close(done)
		for range 8 {
			time.Sleep(35 * time.Millisecond)
			if _, e := s.Write([]byte{1}); e != nil {
				return
			}
		}
	}()
	buf := make([]byte, 8)
	if _, e := io.ReadFull(&conn, buf); e != nil {
		t.Fatal(e)
	}
	<-done
	if _, e := conn.Read(buf); e == nil {
		t.Fatal("stalled read did not time out")
	}
}

func TestReplacedDuringPathStreamHasNoDigestTrailer(t *testing.T) {
	a, b := device(t), device(t)
	enable(t, a)
	enable(t, b)
	paired(t, a, b)
	handshake(t, a, b, "lan")
	p := filepath.Join(t.TempDir(), "doc")
	if e := os.WriteFile(p, make([]byte, 256<<10), 0600); e != nil {
		t.Fatal(e)
	}
	if e := a.PublishFile(p); e != nil {
		t.Fatal(e)
	}
	it := a.items(true)[0]
	c, s := net.Pipe()
	defer s.Close()
	s.SetDeadline(time.Now().Add(2 * time.Second))
	done := make(chan error, 1)
	go func() { defer c.Close(); done <- a.sendPayload(c, it, b.Pin, it.Audience[0], "lan") }()
	var first [1]byte
	if _, e := io.ReadFull(s, first[:]); e != nil {
		t.Fatal(e)
	}
	if e := os.Rename(p, p+".old"); e != nil {
		s.Close()
		<-done
		t.Skip("platform locks open files")
	}
	os.WriteFile(p, []byte("replacement"), 0600)
	if _, e := io.CopyN(io.Discard, s, it.Size-1); e != nil {
		t.Fatal(e)
	}
	var digest string
	if e := recv(s, &digest); e == nil {
		t.Fatal("sent digest after replacement")
	}
	if e := <-done; !errors.Is(e, errSource) {
		t.Fatal(e)
	}
}

func TestWANCapacityRecheckedAfterRequest(t *testing.T) {
	d := device(t)
	data := []byte("abc")
	id := contentID("doc", data)
	c, s := net.Pipe()
	defer c.Close()
	done := make(chan error, 1)
	go func() {
		defer s.Close()
		s.SetDeadline(time.Now().Add(2 * time.Second))
		send(s, []manifest{{id, "doc", 3, false}})
		var ids []string
		if e := recv(s, &ids); e != nil || len(ids) != 1 {
			done <- fmt.Errorf("no request: %v", e)
			return
		}
		d.mu.Lock()
		for i := 0; i < 8; i++ {
			key := contentID("other", []byte{byte(i)})
			d.entries["out"+key] = Item{ID: key, Name: "other", Size: MaxFile, Created: time.Now().Unix()}
		}
		d.mu.Unlock()
		s.Write(data)
		var n int
		e := recv(s, &n)
		if e == nil && n != 1 {
			e = fmt.Errorf("pending=%d", n)
		}
		done <- e
	}()
	if e := d.pull(c, "test", "direct", func() bool { return true }, new(int)); e != nil {
		t.Fatal(e)
	}
	if e := <-done; e != nil {
		t.Fatal(e)
	}
	if _, e := d.Export(id); e == nil {
		t.Fatal("concurrent WAN quota bypass")
	}
	ls, _ := os.ReadDir(filepath.Join(d.root, "in"))
	if len(ls) != 0 {
		t.Fatal("stage leaked", ls)
	}
}

type gatedWriter struct {
	net.Conn
	written        int
	paused, resume chan struct{}
}

func (g *gatedWriter) Write(p []byte) (int, error) {
	if g.written >= 96<<10 && g.paused != nil {
		close(g.paused)
		g.paused = nil
		<-g.resume
	}
	n, e := g.Conn.Write(p)
	g.written += n
	return n, e
}
func TestInterruptAuthenticatedPathTransfer(t *testing.T) {
	for _, stop := range []string{"revoke-sender", "close-receiver"} {
		t.Run(stop, func(t *testing.T) {
			a, b := device(t), device(t)
			enable(t, a)
			enable(t, b)
			paired(t, a, b)
			handshake(t, a, b, "lan")
			path := filepath.Join(t.TempDir(), "doc.bin")
			if e := os.WriteFile(path, make([]byte, 512<<10), 0600); e != nil {
				t.Fatal(e)
			}
			if e := a.PublishFile(path); e != nil {
				t.Fatal(e)
			}
			c, s := net.Pipe()
			paused, resume := make(chan struct{}), make(chan struct{})
			g := &gatedWriter{Conn: c, paused: paused, resume: resume}
			done := make(chan error, 2)
			go func() { e := a.session(g, true, "lan", b.Pin, ""); g.Close(); done <- e }()
			go func() { e := b.session(s, false, "lan", a.Pin, ""); s.Close(); done <- e }()
			select {
			case <-paused:
			case <-time.After(3 * time.Second):
				close(resume)
				c.Close()
				s.Close()
				t.Fatal("never began transfer")
			}
			if stop == "revoke-sender" {
				if e := a.Revoke(b.Pin); e != nil {
					t.Fatal(e)
				}
			} else {
				b.enable(false)
			}
			close(resume)
			for range 2 {
				if e := <-done; e == nil {
					t.Fatal("unexpected successful sync")
				}
			}
			entries, e := os.ReadDir(filepath.Join(b.root, "in"))
			if e != nil || len(entries) != 0 || len(b.items(false)) != 0 {
				t.Fatal(entries, e)
			}
			if items := a.items(true); len(items) != 1 || len(items[0].Audience) != 1 {
				t.Fatal("path marked delivered without commit")
			}
		})
	}
}

func TestRegisterUnreadableSourceWithoutOpeningIt(t *testing.T) {
	if runtime.GOOS == "windows" {
		t.Skip("POSIX permission fixture")
	}
	a, b := device(t), device(t)
	enable(t, a)
	enable(t, b)
	paired(t, a, b)
	handshake(t, a, b, "lan")
	p := filepath.Join(t.TempDir(), "private")
	if e := os.WriteFile(p, []byte("live"), 0000); e != nil {
		t.Fatal(e)
	}
	if f, e := os.Open(p); e == nil {
		f.Close()
		t.Skip("fixture requires unprivileged process")
	}
	if e := a.PublishFile(p); e != nil {
		t.Fatal("capture opened file contents", e)
	}
	if e := os.Chmod(p, 0600); e != nil {
		t.Fatal(e)
	}
	handshake(t, a, b, "lan")
	if len(b.items(false)) != 1 {
		t.Fatal("no delivery once readable")
	}
}
