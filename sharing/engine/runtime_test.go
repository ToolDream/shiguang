package engine

import (
	"context"
	"fmt"
	"net"
	"strings"
	"testing"
	"time"
)

func TestNetworkLifecycle(t *testing.T) {
	a, b := device(t), device(t)
	r := NewRuntime(a)
	s := NewRuntime(b)
	if r.Running() {
		t.Fatal("startup listener")
	}
	if e := r.start("127.0.0.1:0", false); e != nil {
		t.Fatal(e)
	}
	defer r.Stop()
	if e := s.start("127.0.0.1:0", false); e != nil {
		t.Fatal(e)
	}
	defer s.Stop()
	if e := b.Approve(Peer{Pin: a.Pin, Mode: "lan", Address: r.address()}); e != nil {
		t.Fatal(e)
	}
	if e := a.Approve(Peer{Pin: b.Pin, Mode: "lan", Address: s.address()}); e != nil {
		t.Fatal(e)
	}
	handshake(t, a, b, "lan")
	if e := a.publish("a.txt", []byte("network")); e != nil {
		t.Fatal(e)
	}
	s.tick()
	until := time.Now().Add(3 * time.Second)
	for len(b.items(false)) == 0 && time.Now().Before(until) {
		time.Sleep(20 * time.Millisecond)
	}
	if len(b.items(false)) != 1 {
		t.Fatal("no automatic receipt")
	}
	addr := s.address()
	s.Stop()
	if b.Active() {
		t.Fatal("still enabled")
	}
	if c, e := net.DialTimeout("tcp", addr, time.Second); e == nil {
		c.Close()
		t.Fatal("listener survived")
	}
}
func TestDiscoveryRejectsSpoofedAddress(t *testing.T) {
	d := device(t)
	r := NewRuntime(d)
	other := device(t)
	enable(t, d)
	udp := &net.UDPAddr{IP: net.IPv4(127, 0, 0, 1), Port: 45700}
	r.beacon([]byte(fmt.Sprintf("SG1 %s 43751", other.Pin)), udp)
	found := r.Found()
	if len(found) != 1 || found[0].Address != "127.0.0.1:43751" {
		t.Fatal(found)
	}
	r.beacon([]byte("SG1 "+d.Pin+" 22 private-file-name"), udp)
	r.beacon([]byte("SG1 "+device(t).Pin+" 43751"), &net.UDPAddr{IP: net.IPv4(8, 8, 8, 8)})
	if len(r.Found()) != 1 {
		t.Fatal("malformed/non-LAN beacon")
	}
}

func TestDirectPublicSideCanBeReceiveOnlyAddress(t *testing.T) {
	a, b := device(t), device(t)
	r := NewRuntime(a)
	if e := r.start("127.0.0.1:0", false); e != nil {
		t.Fatal(e)
	}
	defer r.Stop()
	enable(t, b)
	key := strings.Repeat("2e", 32)
	if e := a.Approve(Peer{Pin: b.Pin, Mode: "direct", Key: key}); e != nil {
		t.Fatal("public listener should not need the phone's private address", e)
	}
	p := Peer{Pin: a.Pin, Address: r.address(), Mode: "direct", Key: key}
	if e := b.Approve(p); e != nil {
		t.Fatal(e)
	}
	handshake(t, a, b, "direct")
	if e := a.publish("公网端.png", []byte("delivered")); e != nil {
		t.Fatal(e)
	}
	ctx, cancel := context.WithTimeout(context.Background(), 2*time.Second)
	defer cancel()
	if e := NewRuntime(b).connect(ctx, p); e != nil || len(b.items(false)) != 1 {
		t.Fatal(e)
	}
	until := time.Now().Add(time.Second)
	for {
		a.mu.Lock()
		ok := !a.synced[b.Pin].IsZero()
		a.mu.Unlock()
		if ok {
			break
		}
		if time.Now().After(until) {
			t.Fatal("listener did not report successful sync")
		}
		time.Sleep(time.Millisecond)
	}
}

func TestNativeInterfacePrefixBoundaries(t *testing.T) {
	nets := parseNetworks("192.168.8.22/24 10.0.0.1/0 invalid 2001:db8::1/64")
	if len(nets) != 1 || nets[0].IP.String() != "192.168.8.22" || !nets[0].Contains(net.ParseIP("192.168.8.5")) || nets[0].Contains(net.ParseIP("192.168.9.5")) {
		t.Fatal(nets)
	}
}

func TestBeaconDestinationsStayOnLocalIPv4Links(t *testing.T) {
	links := parseNetworks("192.168.2.3/24 192.168.2.5/24 10.0.11.17/28 192.168.5.9/32 fd00::1/64")
	dest := broadcasts(links)
	if len(dest) != 2 || dest[0].String() != "192.168.2.255" || dest[1].String() != "10.0.11.31" {
		t.Fatal(dest)
	}
}

func TestUDPBeaconBecomesCandidateNotGrant(t *testing.T) {
	d, other := device(t), device(t)
	r := NewRuntime(d)
	if e := r.start("127.0.0.1:0", true); e != nil {
		t.Fatal(e)
	}
	defer r.Stop()
	conn, e := net.DialUDP("udp4", nil, &net.UDPAddr{IP: net.IPv4(127, 0, 0, 1), Port: discoveryPort})
	if e != nil {
		t.Fatal(e)
	}
	defer conn.Close()
	if _, e = fmt.Fprintf(conn, "SG1 %s 43751", other.Pin); e != nil {
		t.Fatal(e)
	}
	until := time.Now().Add(time.Second)
	for {
		for _, s := range r.Found() {
			if s.Pin == other.Pin && s.Address == "127.0.0.1:43751" {
				if _, ok := d.Ticket(); ok {
					t.Fatal("discovery created grant")
				}
				return
			}
		}
		if time.Now().After(until) {
			t.Fatal("no UDP candidate")
		}
		time.Sleep(5 * time.Millisecond)
	}
}
func TestScopedIPv6Address(t *testing.T) {
	if !addressOK("[fe80::abc%2]:43751") || !addressOK("[fd42::1]:43751") || addressOK("[fe80::1]:43751") || addressOK("[fd42::1%2]:43751") || addressOK("[fe80::1%]:43751") {
		t.Fatal("scoped IPv6 validation")
	}
}
