package relay

import (
	"bytes"
	"context"
	"encoding/hex"
	"io"
	"net"
	"strings"
	"testing"
	"time"
)

func TestRendezvous(t *testing.T) {
	l, e := net.Listen("tcp", "127.0.0.1:0")
	if e != nil {
		t.Fatal(e)
	}
	ctx, cancel := context.WithCancel(context.Background())
	defer cancel()
	defer l.Close()
	key := strings.Repeat("ca", 32)
	permit, _ := Admission(key)
	go Serve(ctx, l, []string{permit})
	a, b := strings.Repeat("10", 32), strings.Repeat("20", 32)
	type result struct {
		c net.Conn
		e error
	}
	ch := make(chan result, 1)
	go func() { c, e := Join(ctx, l.Addr().String(), key, a, b); ch <- result{c, e} }()
	c, e := Join(ctx, l.Addr().String(), key, b, a)
	if e != nil {
		t.Fatal(e)
	}
	defer c.Close()
	x := <-ch
	if x.e != nil {
		t.Fatal(x.e)
	}
	defer x.c.Close()
	x.c.SetDeadline(time.Now().Add(time.Second))
	go c.Write([]byte{0, 2, 255})
	buf := make([]byte, 3)
	if _, e = io.ReadFull(x.c, buf); e != nil || !bytes.Equal(buf, []byte{0, 2, 255}) {
		t.Fatal(buf, e)
	}
	if _, e = Join(ctx, l.Addr().String(), "", a, b); e == nil {
		t.Fatal("no key")
	}
}

func TestServerRequiresFreshAdmissionProof(t *testing.T) {
	l, e := net.Listen("tcp", "127.0.0.1:0")
	if e != nil {
		t.Fatal(e)
	}
	ctx, cancel := context.WithCancel(context.Background())
	defer cancel()
	key := strings.Repeat("aa", 32)
	permit, e := Admission(key)
	if e != nil {
		t.Fatal(e)
	}
	if permit == key {
		t.Fatal("relay was given endpoint key")
	}
	go Serve(ctx, l, []string{permit})
	a, b := strings.Repeat("12", 32), strings.Repeat("34", 32)
	if c, e := Join(ctx, l.Addr().String(), strings.Repeat("bb", 32), a, b); e == nil {
		c.Close()
		t.Fatal("unknown relay key accepted")
	}
	dial := func() (net.Conn, []byte) {
		c, e := net.DialTimeout("tcp", l.Addr().String(), time.Second)
		if e != nil {
			t.Fatal(e)
		}
		c.SetDeadline(time.Now().Add(time.Second))
		nonce := make([]byte, 32)
		if _, e = io.ReadFull(c, nonce); e != nil {
			t.Fatal(e)
		}
		return c, nonce
	}
	c, n := dial()
	c.Close()
	d, m := dial()
	defer d.Close()
	if bytes.Equal(n, m) {
		t.Fatal("reused nonce")
	}
	h := append([]byte("SGR1"), make([]byte, 33)...)
	token, _ := hex.DecodeString(permit)
	replay := auth(token, n, h)
	d.Write(append(h, replay...))
	one := make([]byte, 1)
	if count, err := d.Read(one); count != 0 || err != io.EOF {
		t.Fatal("replay authenticated")
	}
}
