package engine

import (
	"context"
	"net"
	"os"
	"path/filepath"
	"strings"
	"testing"
	"time"
)

// Run by tests/sharing_ipv6_lan.sh inside two isolated IPv6-only network namespaces.
func TestIsolatedIPv6Pair(t *testing.T) {
	dir := os.Getenv("SG6_FIXTURE")
	if dir == "" {
		t.Skip("use tests/sharing_ipv6_lan.sh")
	}
	side := os.Getenv("SG6_SIDE")
	other := "b"
	if side == "b" {
		other = "a"
	}
	path := func(name string) string { return filepath.Join(dir, name) }
	until := time.Now().Add(32 * time.Second)
	wait := func(label string, ready func() bool) {
		t.Helper()
		for !ready() {
			if time.Now().After(until) {
				t.Fatal(label, "timed out")
			}
			time.Sleep(40 * time.Millisecond)
		}
	}
	d := device(t)
	r := NewRuntime(d)
	if e := r.Start(); e != nil {
		t.Fatal(e)
	}
	defer r.Stop()
	if e := os.WriteFile(path(side+".pin"), []byte(d.Pin), 0600); e != nil {
		t.Fatal(e)
	}
	if ads := strings.Join(localAddresses(), " "); !strings.Contains(ads, "[fd28:74::"+side+"]") || !strings.Contains(ads, "[fe80::"+side+"%") {
		t.Fatal("local IPv6 not displayed", ads)
	}
	var p Peer
	wait("IPv6 multicast", func() bool {
		pin, _ := os.ReadFile(path(other + ".pin"))
		for _, v := range r.Found() {
			if v.Pin == string(pin) {
				h, _, _ := net.SplitHostPort(v.Address)
				ip, _ := literal(h)
				if ip == nil || ip.To4() != nil {
					t.Fatal("not IPv6")
				}
				p = Peer{Pin: v.Pin, Mode: "lan", Address: v.Address}
				return true
			}
		}
		return false
	})
	if e := d.Approve(p); e != nil {
		t.Fatal(e)
	}
	wait("mutual grant", func() bool { d.mu.Lock(); defer d.mu.Unlock(); return d.cfg.Peers[p.Pin].Phase == ready })
	if e := d.publish(side, []byte("bytes-"+side)); e != nil {
		t.Fatal(e)
	}
	wait("automatic receipt", func() bool { return len(d.items(false)) > 0 })
	it := d.items(false)[0]
	f, e := d.Export(it.ID)
	if e != nil {
		t.Fatal(e)
	}
	b, e := os.ReadFile(f)
	if e != nil || string(b) != "bytes-"+other {
		t.Fatal("wrong content", e)
	}
	if side == "a" {
		for _, host := range []string{"fd28:74::" + other, "fe80::" + other + "%sg" + side} {
			p.Address = net.JoinHostPort(host, "43751")
			if e := d.Approve(p); e != nil {
				t.Fatal(e)
			}
			ctx, cancel := context.WithTimeout(context.Background(), 3*time.Second)
			e := r.connect(ctx, p)
			cancel()
			if e != nil {
				t.Fatal("manual connection", e)
			}
		}
	}
	os.WriteFile(path(side+".done"), nil, 0600)
	wait("both endpoints", func() bool { _, e := os.Stat(path(other + ".done")); return e == nil })
}
