package engine

import (
	"bytes"
	"errors"
	"fmt"
	"io"
	"net"
	"os"
	"path/filepath"
	"runtime"
	"testing"
	"time"
)

// Test staged references with a pre-existing ID. The sender may retire this
// grant only if the exported bytes match, not merely if the index still exists.
func TestStagedReceiptMatchesExport(t *testing.T) {
	for _, kind := range []string{"good", "missing", "same-length-wrong", "hard-link", "unsafe-parent", "metadata-failure"} {
		t.Run(kind, func(t *testing.T) {
			a, b := device(t), device(t)
			enable(t, a)
			enable(t, b)
			key := digest([]byte("pair"))
			approve(t, a, b, "direct", key)
			approve(t, b, a, "direct", key)
			handshake(t, a, b, "direct")
			path := tempFile(t, "proof.bin")
			data, e := os.ReadFile(path)
			if e != nil {
				t.Fatal(e)
			}
			name := filepath.Base(path)
			it := Item{ID: contentID(name, data), Name: name, Size: int64(len(data)), LANOnly: true}
			if e = b.put("in", it, data); e != nil {
				t.Fatal(e)
			}
			stored, e := b.Export(it.ID)
			if e != nil {
				t.Fatal(e)
			}
			other := filepath.Join(t.TempDir(), name)
			wrong := bytes.Repeat([]byte{'?'}, len(data))
			if e = os.WriteFile(other, wrong, 0600); e != nil {
				t.Fatal(e)
			}
			switch kind {
			case "missing":
				e = os.Remove(stored)
			case "same-length-wrong":
				e = os.WriteFile(stored, wrong, 0600)
			case "hard-link":
				if e = os.Remove(stored); e == nil {
					e = os.Link(other, stored)
				}
				if e != nil {
					t.Skip(e)
				}
			case "unsafe-parent":
				p := filepath.Dir(stored)
				if e = os.Rename(p, p+".aside"); e == nil {
					e = os.Symlink(filepath.Dir(other), p)
				}
				if e != nil {
					t.Skip(e)
				}
			case "metadata-failure":
				meta := filepath.Join(b.root, "in", it.ID, "meta")
				if e = os.Remove(meta); e == nil {
					e = os.Mkdir(meta, 0700)
				}
			}
			if e != nil {
				t.Fatal(e)
			}
			if e = a.PublishFile(path); e != nil {
				t.Fatal(e)
			}
			x, y := exchange(a, b, "direct")
			bad := kind == "unsafe-parent" || kind == "metadata-failure"
			if bad {
				if len(a.items(true)) != 1 || !b.entries["in"+it.ID].LANOnly {
					t.Fatal("uncommitted slot acknowledged/promoted", x, y)
				}
				if kind == "unsafe-parent" {
					if _, e := b.Export(it.ID); e == nil {
						t.Fatal("exported outside file")
					}
				}
			} else {
				if x != nil || y != nil || len(a.items(true)) != 0 {
					t.Fatal("delivery failed", x, y)
				}
				// Reopen to check the durable charge and payload, not the sender's status.
				r, e := Open(b.root)
				if e != nil {
					t.Fatal(e)
				}
				got, e := r.Export(it.ID)
				if e != nil || r.entries["in"+it.ID].LANOnly {
					t.Fatal("missing WAN commit", e)
				}
				v, e := os.ReadFile(got)
				if e != nil || !bytes.Equal(v, data) {
					t.Fatal("ACK without exported bytes", e)
				}
			}
			if actual, e := os.ReadFile(other); e != nil || !bytes.Equal(actual, wrong) {
				t.Fatal("changed external file", e)
			}
		})
	}
}

func TestSnapshotManifestNeedsVerifiedBytes(t *testing.T) {
	for _, kind := range []string{"good", "missing", "wrong", "wrong-no-space"} {
		t.Run(kind, func(t *testing.T) {
			d := device(t)
			data := []byte("published")
			it := Item{ID: contentID("photo", data), Name: "photo", Size: int64(len(data)), LANOnly: true}
			if e := d.put("in", it, data); e != nil {
				t.Fatal(e)
			}
			path, e := d.Export(it.ID)
			if e != nil {
				t.Fatal(e)
			}
			switch kind {
			case "missing":
				e = os.Remove(path)
			case "wrong", "wrong-no-space":
				e = os.WriteFile(path, bytes.Repeat([]byte{'x'}, len(data)), 0600)
			}
			if e != nil {
				t.Fatal(e)
			}
			if kind == "wrong-no-space" {
				free, e := freeBytes(d.root)
				if e != nil {
					t.Fatal(e)
				}
				d.stageBytes = free - reserveSpace
			}
			c, s := net.Pipe()
			defer s.Close()
			s.SetDeadline(time.Now().Add(3 * time.Second))
			done := make(chan error, 1)
			go func() { defer c.Close(); done <- d.pull(c, "peer", "direct", func() bool { return true }, new(int)) }()
			if e = send(s, []manifest{{it.ID, it.Name, it.Size, false}}); e != nil {
				t.Fatal(e)
			}
			var ids []string
			if e = recv(s, &ids); e != nil {
				t.Fatal(e)
			}
			if (kind == "missing" || kind == "wrong") != (len(ids) == 1) {
				t.Fatalf("requested %v", ids)
			}
			if len(ids) > 0 {
				if _, e = s.Write(data); e != nil {
					t.Fatal(e)
				}
			}
			var pending int
			if e = recv(s, &pending); e != nil {
				t.Fatal(e)
			}
			if e = <-done; e != nil {
				t.Fatal(e)
			}
			if kind == "wrong-no-space" {
				if pending != 1 || !d.entries["in"+it.ID].LANOnly {
					t.Fatal("skipped without evidence")
				}
				return
			}
			v, e := os.ReadFile(path)
			if e != nil || !bytes.Equal(v, data) || pending != 0 || d.entries["in"+it.ID].LANOnly {
				t.Fatal("no durable match", e, pending)
			}
		})
	}
}

type dropStoredAck struct{ net.Conn }

func (c dropStoredAck) Write(p []byte) (int, error) {
	if string(p) == "true" {
		c.Conn.Close()
		return 0, io.ErrClosedPipe
	}
	return c.Conn.Write(p)
}
func TestLostCommittedReceipt(t *testing.T) {
	a, b := device(t), device(t)
	enable(t, a)
	enable(t, b)
	paired(t, a, b)
	handshake(t, a, b, "lan")
	p := tempFile(t, "lost.bin")
	data, e := os.ReadFile(p)
	if e != nil {
		t.Fatal(e)
	}
	if e = a.PublishFile(p); e != nil {
		t.Fatal(e)
	}
	c, s := net.Pipe()
	c.SetDeadline(time.Now().Add(3 * time.Second))
	s.SetDeadline(time.Now().Add(3 * time.Second))
	done := make(chan error, 1)
	go func() {
		defer s.Close()
		done <- b.pull(dropStoredAck{s}, a.Pin, "lan", func() bool { return true }, new(int))
	}()
	sendErr := a.offer(c, b.Pin, "lan", a.cfg.Peers[b.Pin].audience(), new(int))
	c.Close()
	if sendErr == nil || !errors.Is(<-done, io.ErrClosedPipe) || len(a.items(true)) != 1 {
		t.Fatal("lost ACK retired route")
	}
	check := func() {
		t.Helper()
		it := contentID(filepath.Base(p), data)
		path, e := b.Export(it)
		if e != nil {
			t.Fatal(e)
		}
		out, e := os.ReadFile(path)
		if e != nil || !bytes.Equal(out, data) {
			t.Fatal("inbox mismatch", e)
		}
	}
	check()
	handshake(t, a, b, "lan")
	check()
	if len(a.items(true)) != 0 || len(b.items(false)) != 1 {
		t.Fatal("retry not confirmed")
	}
}

func TestReceiptAtFinalSlot(t *testing.T) {
	a, b := device(t), device(t)
	enable(t, a)
	enable(t, b)
	paired(t, a, b)
	handshake(t, a, b, "lan")
	p := filepath.Join(t.TempDir(), "last.bin")
	data := bytes.Repeat([]byte("last"), 128<<10)
	if e := os.WriteFile(p, data, 0600); e != nil {
		t.Fatal(e)
	}
	id := contentID(filepath.Base(p), data)
	if e := a.PublishFile(p); e != nil {
		t.Fatal(e)
	}
	handshake(t, a, b, "lan")
	dest, e := b.Export(id)
	if e != nil {
		t.Fatal(e)
	}
	if e = os.Remove(dest); e != nil {
		t.Fatal(e)
	}
	fill := func(i int) {
		n := fmt.Sprintf("f%d", i)
		v := []byte(n)
		if e := b.put("in", Item{ID: contentID(n, v), Name: n, Size: int64(len(v)), LANOnly: true}, v); e != nil {
			t.Fatal(e)
		}
	}
	for i := 0; i < maxItems-2; i++ {
		fill(i)
	}
	if e = a.PublishFile(p); e != nil {
		t.Fatal(e)
	}
	c, s := net.Pipe()
	c.SetDeadline(time.Now().Add(4 * time.Second))
	s.SetDeadline(time.Now().Add(4 * time.Second))
	paused, resume := make(chan struct{}), make(chan struct{})
	g := &gatedWriter{Conn: c, paused: paused, resume: resume}
	done := make(chan error, 2)
	go func() { defer c.Close(); done <- a.offer(g, b.Pin, "lan", a.cfg.Peers[b.Pin].audience(), new(int)) }()
	go func() { defer s.Close(); done <- b.pull(s, a.Pin, "lan", func() bool { return true }, new(int)) }()
	select {
	case <-paused:
	case <-time.After(3 * time.Second):
		close(resume)
		t.Fatal("not streaming")
	}
	b.mu.Lock()
	fill(maxItems)
	count := b.activeCount()
	b.mu.Unlock()
	close(resume)
	for range 2 {
		if e = <-done; e != nil {
			t.Fatal(e)
		}
	}
	out, e := os.ReadFile(dest)
	if count != maxItems || e != nil || !bytes.Equal(out, data) || len(a.items(true)) != 0 {
		t.Fatal("wrong commit/receipt", e, count)
	}
}
func TestReceiptFailureDoesNotRetireGrant(t *testing.T) {
	if runtime.GOOS == "windows" || os.Geteuid() == 0 {
		t.Skip("unprivileged Unix permissions")
	}
	for _, block := range []string{"payload", "promotion"} {
		t.Run(block, func(t *testing.T) {
			a, b := device(t), device(t)
			enable(t, a)
			enable(t, b)
			key := digest([]byte("pair"))
			approve(t, a, b, "direct", key)
			approve(t, b, a, "direct", key)
			handshake(t, a, b, "direct")
			p := tempFile(t, "retry")
			data, e := os.ReadFile(p)
			if e != nil {
				t.Fatal(e)
			}
			it := Item{ID: contentID("retry", data), Name: "retry", Size: int64(len(data)), LANOnly: true}
			if e = b.put("in", it, data); e != nil {
				t.Fatal(e)
			}
			dest, e := b.Export(it.ID)
			if e != nil {
				t.Fatal(e)
			}
			wrong := bytes.Repeat([]byte{'?'}, len(data))
			if e = os.WriteFile(dest, wrong, 0600); e != nil {
				t.Fatal(e)
			}
			dir := filepath.Dir(dest)
			if block == "promotion" {
				dir = filepath.Dir(dir)
			}
			if e = os.Chmod(dir, 0500); e != nil {
				t.Fatal(e)
			}
			defer os.Chmod(dir, 0700)
			if e = a.PublishFile(p); e != nil {
				t.Fatal(e)
			}
			x, y := exchange(a, b, "direct")
			if x == nil || y == nil || len(a.items(true)) != 1 || !b.entries["in"+it.ID].LANOnly {
				t.Fatal("failed commit acknowledged", x, y)
			}
			got, e := os.ReadFile(dest)
			if e != nil {
				t.Fatal(e)
			}
			if block == "payload" && !bytes.Equal(got, wrong) || block == "promotion" && !bytes.Equal(got, data) {
				t.Fatal("unexpected commit order")
			}
			if e = os.Chmod(dir, 0700); e != nil {
				t.Fatal(e)
			}
			handshake(t, a, b, "direct")
			got, e = os.ReadFile(dest)
			if e != nil || !bytes.Equal(got, data) || len(a.items(true)) != 0 {
				t.Fatal("retry not committed", e)
			}
		})
	}
}
