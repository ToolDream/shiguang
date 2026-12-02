package engine

import (
	"bytes"
	"encoding/base64"
	"image/png"
	"net/http"
	"os"
	"path/filepath"
	"strings"
	"testing"
)

func mobileSwitch(t *testing.T, p *Panel, action string) {
	t.Helper()
	req, _ := http.NewRequest("POST", p.URL+"control", strings.NewReader(`{"Action":"`+action+`"}`))
	req.Header.Set("Origin", "http://"+req.URL.Host)
	req.Header.Set("Content-Type", "application/json")
	r, e := http.DefaultClient.Do(req)
	if e != nil {
		t.Fatal(e)
	}
	r.Body.Close()
	if r.StatusCode != 200 {
		t.Fatal(r.Status)
	}
}
func TestMobileOfflineBothDirections(t *testing.T) {
	phone, desktop, late := device(t), device(t), device(t)
	open := func() *Panel {
		p, e := PanelForMobile(phone)
		if e != nil {
			t.Fatal(e)
		}
		if phone.Active() {
			t.Fatal("opened in background")
		}
		p.Resume()
		return p
	}
	p := open()
	if phone.Active() {
		t.Fatal("first install enabled")
	}
	mobileSwitch(t, p, "on")
	enable(t, desktop)
	paired(t, phone, desktop)
	handshake(t, phone, desktop, "lan")
	desktop.enable(false)
	snap, e := phone.MobileCapture()
	if e != nil {
		t.Fatal(e)
	}
	enable(t, late)
	paired(t, phone, late)
	handshake(t, phone, late, "lan")
	photo, _ := base64.StdEncoding.DecodeString("iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR4nGP4z8j0HwAFBwICQ13JXAAAAABJRU5ErkJggg==")
	if _, e := png.Decode(bytes.NewReader(photo)); e != nil {
		t.Fatal(e)
	}
	file := []byte("document\x00bytes")
	for i := 0; i < 2; i++ {
		for name, data := range map[string][]byte{"手机.png": photo, "手机.txt": file} {
			if e = phone.MobileSubmit(snap, name, data); e != nil {
				t.Fatal(e)
			}
		}
	}
	handshake(t, phone, late, "lan")
	if len(late.items(false)) != 0 {
		t.Fatal("new recipient added during import")
	}
	p.Suspend()
	if phone.Active() || phone.MobileSubmit(snap, "background", file) == nil {
		t.Fatal("background submit")
	}
	enable(t, desktop)
	if e = desktop.publish("电脑.png", photo); e != nil {
		t.Fatal(e)
	}
	if e = desktop.publish("电脑.txt", file); e != nil {
		t.Fatal(e)
	}
	if x, y := exchange(desktop, phone, "lan"); x == nil || y == nil {
		t.Fatal("background exchange")
	}
	p.Close()
	desktop.enable(false)
	phone, e = Open(phone.root)
	if e != nil {
		t.Fatal(e)
	}
	desktop, e = Open(desktop.root)
	if e != nil {
		t.Fatal(e)
	}
	p = open()
	if !phone.Active() || desktop.Active() {
		t.Fatal("restart preference leaked or lost")
	}
	enable(t, desktop)
	handshake(t, phone, desktop, "lan")
	for d, n := range map[*Device]string{phone: "电脑", desktop: "手机"} {
		if len(d.items(false)) != 2 {
			t.Fatal(n, d.items(false))
		}
		for ext, v := range map[string][]byte{".png": photo, ".txt": file} {
			path, e := d.Export(contentID(n+ext, v))
			if e != nil {
				t.Fatal(e)
			}
			got, e := os.ReadFile(path)
			if e != nil || !bytes.Equal(got, v) {
				t.Fatal(n, ext, e)
			}
		}
	}
	mobileSwitch(t, p, "off")
	p.Close()
	phone, e = Open(phone.root)
	if e != nil {
		t.Fatal(e)
	}
	p = open()
	defer p.Close()
	if phone.Active() {
		t.Fatal("explicit off forgotten")
	}
	mobileSwitch(t, p, "on")
	if phone.MobileSubmit(snap, "stale", file) == nil {
		t.Fatal("old handoff survived explicit disable")
	}

}

// A draft handed off from another process cannot widen an old audience, even
// if local pairing changes while the share sheet or file provider is open.
func TestMobileDraftAcrossProcesses(t *testing.T) {
	d, old, stable, extra := device(t), device(t), device(t), device(t)
	for _, v := range []*Device{d, old, stable, extra} {
		enable(t, v)
	}
	if e := d.mobileBegin(false); e != nil {
		t.Fatal(e)
	}
	path := filepath.Join(t.TempDir(), "recipients")
	if e := d.MobileMirror(path); e != nil {
		t.Fatal(e)
	}
	for _, other := range []*Device{old, stable} {
		paired(t, d, other)
		handshake(t, d, other, "lan")
	}
	saved, e := os.ReadFile(path)
	if e != nil {
		t.Fatal(e)
	}
	if !strings.HasPrefix(string(saved), "{") || strings.Contains(string(saved), stable.Pin) || strings.Contains(string(saved), d.cfg.Peers[old.Pin].Grant) {
		t.Fatal("invalid or sensitive mirror")
	}
	if e = d.Revoke(old.Pin); e != nil {
		t.Fatal(e)
	}
	approve(t, d, old, "lan", "")
	handshake(t, d, old, "lan")
	paired(t, d, extra)
	handshake(t, d, extra, "lan")
	d.enable(false)
	if e := d.mobileCheckpoint(); e != nil {
		t.Fatal(e)
	}
	restored, e := Open(d.root)
	if e != nil {
		t.Fatal(e)
	}
	if e = restored.mobileBegin(true); e != nil {
		t.Fatal(e)
	}
	enable(t, restored)
	if e = restored.MobileSubmit(string(saved), "../unsafe", nil); e == nil {
		t.Fatal("path accepted as name")
	}
	if len(restored.items(true)) != 0 {
		t.Fatal("failed import produced a partial entry")
	}
	if e = restored.MobileSubmit(string(saved), "empty.bin", nil); e != nil {
		t.Fatal(e)
	}
	for _, other := range []*Device{old, stable, extra} {
		handshake(t, restored, other, "lan")
	}
	if len(old.items(false)) != 0 || len(extra.items(false)) != 0 || len(stable.items(false)) != 1 {
		t.Fatal("invalid draft recipients")
	}
}
