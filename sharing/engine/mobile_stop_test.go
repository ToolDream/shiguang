package engine

import (
	"io"
	"net/http"
	"os"
	"strings"
	"testing"
	"time"
)

func mobileControl(t *testing.T, p *Panel, action string) (int, string) {
	t.Helper()
	req, _ := http.NewRequest("POST", p.URL+"control", strings.NewReader(`{"Action":"`+action+`"}`))
	req.Header.Set("Origin", "http://"+req.URL.Host)
	req.Header.Set("Content-Type", "application/json")
	r, e := (&http.Client{Timeout: 3 * time.Second}).Do(req)
	if e != nil {
		t.Fatal(e)
	}
	defer r.Body.Close()
	b, e := io.ReadAll(r.Body)
	if e != nil {
		t.Fatal(e)
	}
	return r.StatusCode, string(b)
}
func TestFailedMobileOffCannotRecoverOldPermission(t *testing.T) {
	for _, cold := range []bool{false, true} {
		phone, other := device(t), device(t)
		p, e := PanelForMobile(phone)
		if e != nil {
			t.Fatal(e)
		}
		p.Resume()
		mobileSwitch(t, p, "on")
		enable(t, other)
		paired(t, phone, other)
		handshake(t, phone, other, "lan")
		old, e := phone.MobileCapture()
		if e != nil {
			t.Fatal(e)
		}
		// Exercise the single-use recovery path, not just the initial manual start.
		p.Suspend()
		p.Resume()
		if !phone.Active() {
			t.Fatal("normal resume lost")
		}
		moved := phone.root + ".moved"
		if e = os.Rename(phone.root, moved); e != nil {
			t.Fatal(e)
		}
		code, msg := mobileControl(t, p, "off")
		if e = os.Rename(moved, phone.root); e != nil {
			t.Fatal(e)
		}
		if code == 200 || phone.Active() || !strings.Contains(msg, "关闭") {
			t.Fatal("failed close should stop network and expose failure", code, msg)
		}
		if _, e = phone.MobileCapture(); e == nil {
			t.Error("still issuing import tickets after failed close")
		}
		p.Suspend()
		p.Resume()
		if cold {
			// Reopen the durable bytes *before* the original instance is given any close/checkpoint callback.
			phone, e = Open(phone.root)
			if e != nil {
				t.Fatal(e)
			}
			original := p
			p, e = PanelForMobile(phone)
			if e != nil {
				t.Fatal(e)
			}
			p.Resume()
			original.Close()
		}
		if phone.Active() || phone.MobileSubmit(old, "old", []byte("old")) == nil {
			t.Error("old import recovered after failed off")
		}
		if p.state().(map[string]any)["StopPending"] != true {
			t.Error("retry-off invisible")
		}
		if code, _ := mobileControl(t, p, "on"); code == 200 {
			t.Error("opened network while persistent off uncertain")
		}
		mobileSwitch(t, p, "off")
		if p.state().(map[string]any)["StopPending"] == true {
			t.Error("retry did not confirm off")
		}
		p.Close()
		phone, e = Open(phone.root)
		if e != nil {
			t.Fatal(e)
		}
		p, e = PanelForMobile(phone)
		if e != nil {
			t.Fatal(e)
		}
		p.Resume()
		if phone.Active() {
			t.Error("retried off lost on reboot")
		}
		mobileSwitch(t, p, "on")
		if phone.MobileSubmit(old, "old", nil) == nil {
			t.Error("new explicit on revived old import")
		}
		p.Close()
	}
}

// A failed checkpoint write (going to background) or consume (returning to
// foreground) must not let a later native resume skip the pending-off state.
func TestMobileCheckpointStorageFailure(t *testing.T) {
	for _, atResume := range []bool{false, true} {
		d := device(t)
		p, e := PanelForMobile(d)
		if e != nil {
			t.Fatal(e)
		}
		p.Resume()
		mobileSwitch(t, p, "on")
		if atResume {
			p.Suspend()
		}
		moved := d.root + ".offline"
		if e = os.Rename(d.root, moved); e != nil {
			t.Fatal(e)
		}
		if atResume {
			p.Resume()
		} else {
			p.Suspend()
		}
		if e = os.Rename(moved, d.root); e != nil {
			t.Fatal(e)
		}
		p.Resume()
		if d.Active() || !d.mobileNeedsOff() {
			t.Fatal("uncertain checkpoint activated network")
		}
		if _, e = d.MobileCapture(); e != errRetryMobileOff {
			t.Fatal("native status disagrees", e)
		}
		mobileSwitch(t, p, "off")
		p.Close()
		d, e = Open(d.root)
		if e != nil {
			t.Fatal(e)
		}
		p, e = PanelForMobile(d)
		if e != nil {
			t.Fatal(e)
		}
		p.Resume()
		if d.Active() || d.mobileNeedsOff() {
			t.Fatal("retry did not persist off")
		}
		p.Close()
	}
}
