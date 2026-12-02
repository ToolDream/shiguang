// Package relay joins two outbound TCP streams. Only the endpoints run TLS.
package relay

import (
	"bytes"
	"context"
	"crypto/hmac"
	"crypto/rand"
	"crypto/sha256"
	"encoding/hex"
	"errors"
	"io"
	"net"
	"sync"
	"time"
)

const helloSize = 37 // protocol magic, opaque room, side
// Admission is a domain-separated server credential, not the endpoint PSK.
func Admission(key string) (string, error) {
	k, e := hex.DecodeString(key)
	if e != nil || len(k) != 32 {
		return "", errors.New("需要 256 位共享密钥")
	}
	m := hmac.New(sha256.New, k)
	io.WriteString(m, "shiguang/relay/admission/v1")
	return hex.EncodeToString(m.Sum(nil)), nil
}
func auth(permit, nonce, header []byte) []byte {
	m := hmac.New(sha256.New, permit)
	m.Write(nonce)
	m.Write(header)
	return m.Sum(nil)
}
func Join(ctx context.Context, addr, key, own, peer string) (net.Conn, error) {
	k, e := hex.DecodeString(key)
	if e != nil || len(k) != 32 || own == peer {
		return nil, errors.New("中继要求独立设备和 256 位共享密钥")
	}
	a, b := own, peer
	side := byte(0)
	if a > b {
		a, b = b, a
		side = 1
	}
	m := hmac.New(sha256.New, k)
	io.WriteString(m, "shiguang/relay/v1:"+a+b)
	c, e := (&net.Dialer{Timeout: 4 * time.Second}).DialContext(ctx, "tcp", addr)
	if e != nil {
		return nil, e
	}
	stop := context.AfterFunc(ctx, func() { c.Close() })
	defer stop()
	c.SetDeadline(time.Now().Add(22 * time.Second))
	h := append([]byte("SGR1"), m.Sum(nil)...)
	h = append(h, side)
	var nonce [32]byte
	if _, e = io.ReadFull(c, nonce[:]); e != nil {
		c.Close()
		return nil, e
	}
	code, _ := Admission(key)
	token, _ := hex.DecodeString(code)
	if _, e = c.Write(append(h, auth(token, nonce[:], h)...)); e == nil {
		var ok [1]byte
		_, e = io.ReadFull(c, ok[:])
		if ok[0] != 1 && e == nil {
			e = errors.New("中继拒绝")
		}
	}
	if e != nil {
		c.Close()
		return nil, e
	}
	c.SetDeadline(time.Time{})
	return c, nil
}

type waiting struct {
	side byte
	mate chan net.Conn
	done chan struct{}
}

func Serve(ctx context.Context, l net.Listener, permits []string) error {
	if len(permits) == 0 || len(permits) > 32 {
		return errors.New("中继必须配置 1–32 个准入值")
	}
	tokens := make([][]byte, 0, len(permits))
	for _, v := range permits {
		b, e := hex.DecodeString(v)
		if e != nil || len(b) != 32 {
			return errors.New("中继准入值无效")
		}
		tokens = append(tokens, b)
	}
	stop := context.AfterFunc(ctx, func() { l.Close() })
	defer stop()
	var mu sync.Mutex
	rooms := map[string]*waiting{}
	slots := make(chan struct{}, 64)
	var wg sync.WaitGroup
	defer wg.Wait()
	for {
		c, e := l.Accept()
		if e != nil {
			return e
		}
		select {
		case slots <- struct{}{}:
		default:
			c.Close()
			continue
		}
		wg.Add(1)
		go func(c net.Conn) {
			defer wg.Done()
			defer func() { <-slots }()
			defer c.Close()
			end := context.AfterFunc(ctx, func() { c.Close() })
			defer end()
			c.SetDeadline(time.Now().Add(4 * time.Second))
			var nonce [32]byte
			if _, e := rand.Read(nonce[:]); e != nil {
				return
			}
			if _, e := c.Write(nonce[:]); e != nil {
				return
			}
			var h [helloSize]byte
			if _, e := io.ReadFull(c, h[:]); e != nil || !bytes.Equal(h[:4], []byte("SGR1")) || h[36] > 1 {
				return
			}
			var proof [32]byte
			if _, e := io.ReadFull(c, proof[:]); e != nil {
				return
			}
			group := -1
			for i, t := range tokens {
				if hmac.Equal(proof[:], auth(t, nonce[:], h[:])) {
					group = i
				}
			}
			if group < 0 {
				return
			}
			room := string([]byte{byte(group)}) + string(h[4:36])
			mu.Lock()
			w := rooms[room]
			if w != nil {
				if w.side == h[36] {
					mu.Unlock()
					return
				}
				delete(rooms, room)
				w.mate <- c
				mu.Unlock()
				select {
				case <-ctx.Done():
				case <-w.done:
				}
				return
			}
			w = &waiting{h[36], make(chan net.Conn, 1), make(chan struct{})}
			rooms[room] = w
			mu.Unlock()
			defer close(w.done)
			defer func() {
				mu.Lock()
				if rooms[room] == w {
					delete(rooms, room)
				}
				mu.Unlock()
			}()
			var other net.Conn
			select {
			case <-ctx.Done():
				return
			case <-time.After(20 * time.Second):
				return
			case other = <-w.mate:
			}
			deadline := time.Now().Add(110 * time.Second)
			c.SetDeadline(deadline)
			other.SetDeadline(deadline)
			if _, e := c.Write([]byte{1}); e != nil {
				return
			}
			if _, e := other.Write([]byte{1}); e != nil {
				return
			}
			// Both transfers share a lifetime. No file data is stored or decoded.
			done := make(chan struct{})
			go func() { forward(c, other); c.Close(); close(done) }()
			forward(other, c)
			other.Close()
			<-done
		}(c)
	}
}

// A one-way file can occupy both sockets for much longer than 110 seconds.
// Progress in either direction keeps the quiet reverse pump alive.
func forward(dst, src net.Conn) {
	buf := make([]byte, 32<<10)
	for {
		n, e := src.Read(buf)
		if n > 0 {
			if _, err := dst.Write(buf[:n]); err != nil {
				return
			}
			deadline := time.Now().Add(110 * time.Second)
			src.SetDeadline(deadline)
			dst.SetDeadline(deadline)
		}
		if e != nil {
			return
		}
	}
}
