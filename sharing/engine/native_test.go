package engine

import (
	"bufio"
	"bytes"
	"context"
	"encoding/base64"
	"encoding/json"
	"image"
	"image/color"
	"image/png"
	"net/http"
	"net/url"
	"os"
	"os/exec"
	"path/filepath"
	"strings"
	"testing"
	"time"
)

func TestNativeHostToPeer(t *testing.T) {
	lib := os.Getenv("SG_NATIVE_TEST_LIB")
	if lib == "" {
		t.Skip("set SG_NATIVE_TEST_LIB to a freshly built c-shared library")
	}
	root := t.TempDir()
	src := filepath.Join(root, "普通文件.txt")
	content := []byte("copied bytes, not a path")
	if e := os.WriteFile(src, content, 0600); e != nil {
		t.Fatal(e)
	}
	img := image.NewRGBA(image.Rect(0, 0, 6, 3))
	img.Set(1, 1, color.RGBA{R: 255, A: 255})
	var encoded bytes.Buffer
	if e := png.Encode(&encoded, img); e != nil {
		t.Fatal(e)
	}
	ctx, cancel := context.WithTimeout(context.Background(), 12*time.Second)
	defer cancel()
	cmd := exec.CommandContext(ctx, "python3", "-u", "-c", `
import ctypes as C,sys,os,base64
lib=C.CDLL(sys.argv[1]);lib.SGPanel.argtypes=[C.c_char_p];lib.SGPanel.restype=C.c_void_p;lib.SGExport.argtypes=[C.c_char_p];lib.SGExport.restype=C.c_void_p;lib.SGFree.argtypes=[C.c_void_p]
lib.SGPNG.argtypes=[C.c_void_p,C.c_size_t]
p=lib.SGPanel(os.fsencode(sys.argv[2]));assert p;print(C.string_at(p).decode());lib.SGFree(p)
for line in sys.stdin:
 x=line.strip()
 if x.startswith("png "):
  b=base64.b64decode(x[4:]);lib.SGPNG(C.c_char_p(b),len(b));lib.SGFile(os.fsencode(sys.argv[3]));print("queued")
 else:
  p=lib.SGExport(x.encode());assert p
  with open(os.fsdecode(C.string_at(p)),"rb") as f:print(base64.b64encode(f.read()).decode())
  lib.SGFree(p)
lib.SGClose()
`, lib, filepath.Join(root, "host"), src)
	in, e := cmd.StdinPipe()
	if e != nil {
		t.Fatal(e)
	}
	out, e := cmd.StdoutPipe()
	if e != nil {
		t.Fatal(e)
	}
	cmd.Stderr = os.Stderr
	if e = cmd.Start(); e != nil {
		t.Fatal(e)
	}
	defer func() {
		in.Close()
		if e := cmd.Wait(); e != nil && !t.Failed() {
			t.Fatal(e)
		}
	}()
	scan := bufio.NewScanner(out)
	line := func() string {
		t.Helper()
		if !scan.Scan() {
			t.Fatal("host exited", scan.Err())
		}
		return scan.Text()
	}
	base := line()
	u, e := url.Parse(base)
	if e != nil {
		t.Fatal("no panel")
	}
	httpc := http.Client{Timeout: 2 * time.Second}
	state := func() (s struct {
		Pin    string
		Out    int
		Notice string
		Peers  []publicPeer
	}) {
		t.Helper()
		r, e := httpc.Get(base + "state")
		if e != nil {
			t.Fatal("panel unavailable")
		}
		defer r.Body.Close()
		if e = json.NewDecoder(r.Body).Decode(&s); e != nil {
			t.Fatal(e)
		}
		return
	}
	control := func(action string, p Peer) {
		t.Helper()
		q, _ := json.Marshal(map[string]any{"Action": action, "Peer": p})
		req, _ := http.NewRequest("POST", base+"control", bytes.NewReader(q))
		req.Header.Set("Content-Type", "application/json")
		req.Header.Set("Origin", "http://"+u.Host)
		r, e := httpc.Do(req)
		if e != nil {
			t.Fatal("control unavailable")
		}
		r.Body.Close()
		if r.StatusCode != 200 {
			t.Fatal(action, r.StatusCode)
		}
	}
	b := device(t)
	key := strings.Repeat("cd", 32)
	control("on", Peer{})
	control("approve", Peer{Pin: b.Pin, Mode: "direct", Key: key})
	enable(t, b)
	p := Peer{Pin: state().Pin, Address: "127.0.0.1:43751", Mode: "direct", Key: key}
	if e = b.Approve(p); e != nil {
		t.Fatal(e)
	}
	// Use the real C exports while the first authenticated exchange cannot persist at B.
	moved := b.root + ".unavailable"
	if e = os.Rename(b.root, moved); e != nil {
		t.Fatal(e)
	}
	err := NewRuntime(b).connect(ctx, p)
	if e = os.Rename(moved, b.root); e != nil {
		t.Fatal(e)
	}
	if err == nil {
		t.Fatal("expected failed first sync")
	}
	in.Write([]byte("png " + base64.StdEncoding.EncodeToString([]byte("before authorization")) + "\n"))
	if line() != "queued" {
		t.Fatal("native call failed")
	}
	if s := state(); s.Out != 0 || !strings.Contains(s.Notice, "尚未完成") {
		t.Fatal("premature native eligibility", s.Out, s.Notice)
	}
	if e = NewRuntime(b).connect(ctx, p); e != nil {
		t.Fatal(e)
	}
	untilReady := time.Now().Add(2 * time.Second)
	for !strings.Contains(state().Peers[0].Status, "上次同步") && time.Now().Before(untilReady) {
		time.Sleep(5 * time.Millisecond)
	}
	if len(b.items(false)) != 0 || state().Out != 0 {
		t.Fatal("first sync recovered files captured during failure")
	}
	// C is approved, but has no receipt when SGFile and SGPNG capture these events.
	third := device(t)
	enable(t, third)
	control("approve", Peer{Pin: third.Pin, Mode: "direct", Key: key})
	if e = third.Approve(p); e != nil {
		t.Fatal(e)
	}
	in.Write([]byte("png " + base64.StdEncoding.EncodeToString(encoded.Bytes()) + "\n"))
	if line() != "queued" {
		t.Fatal("native queue")
	}
	until := time.Now().Add(2 * time.Second)
	for state().Out != 2 && time.Now().Before(until) {
		time.Sleep(15 * time.Millisecond)
	}
	if state().Out != 2 {
		t.Fatal("native files not queued while peer offline")
	}
	if n := state().Notice; n != "已加入发送队列" {
		t.Fatalf("native notice: %q", n)
	}
	if e = NewRuntime(third).connect(ctx, p); e != nil {
		t.Fatal(e)
	}
	if e = NewRuntime(third).connect(ctx, p); e != nil {
		t.Fatal(e)
	}
	if len(third.items(false)) != 0 {
		t.Fatal("native event retroactively added third peer")
	}
	control("revoke", Peer{Pin: third.Pin})
	ack := []byte("other desktop")
	if e = b.publish("reply.txt", ack); e != nil {
		t.Fatal(e)
	}
	if e = NewRuntime(b).connect(ctx, p); e != nil {
		t.Fatal(e)
	}
	got := b.items(false)
	if len(got) != 2 {
		t.Fatal(got)
	}
	for _, it := range got {
		path, e := b.Export(it.ID)
		if e != nil {
			t.Fatal(e)
		}
		v, e := os.ReadFile(path)
		if e != nil {
			t.Fatal(e)
		}
		switch it.Name {
		case "普通文件.txt":
			if !bytes.Equal(v, content) {
				t.Fatal("file bytes")
			}
		case "拾光截图.png":
			if !bytes.Equal(v, encoded.Bytes()) {
				t.Fatal("PNG bytes")
			}
		default:
			t.Fatal(it.Name)
		}
	}
	in.Write([]byte(contentID("reply.txt", ack) + "\n"))
	if line() != base64.StdEncoding.EncodeToString(ack) {
		t.Fatal("reverse native export")
	}
	control("approve", Peer{Pin: b.Pin, Mode: "direct", Key: strings.Repeat("ef", 32)})
	if e = NewRuntime(b).connect(ctx, p); e == nil {
		t.Fatal("old key still connects")
	}
	if s := state(); !strings.Contains(s.Peers[0].Status, "等待首次") || strings.Contains(s.Peers[0].Status, "上次同步") || s.Notice != "" {
		t.Fatal("panel retained stale configuration status", s)
	}

}
