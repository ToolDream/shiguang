package engine

import (
	"io"
	"net/http"
	"net/url"
	"strings"
	"testing"
)

func TestPanelIsolation(t *testing.T) {
	d := device(t)
	p, e := PanelFor(d)
	if e != nil {
		t.Fatal(e)
	}
	defer p.Close()
	root, _ := url.Parse(p.URL)
	base := root.Scheme + "://" + root.Host
	for _, path := range []string{base + "/", base + "/state", p.URL + "../device.json"} {
		r, e := http.Get(path)
		if e != nil {
			t.Fatal(e)
		}
		r.Body.Close()
		if r.StatusCode == 200 {
			t.Fatal("unguarded route", path)
		}
	}
	req := func(origin string) int {
		q, _ := http.NewRequest("POST", p.URL+"control", strings.NewReader(`{"Action":"on"}`))
		q.Header.Set("Origin", origin)
		q.Header.Set("Content-Type", "application/json")
		r, e := http.DefaultClient.Do(q)
		if e != nil {
			t.Fatal(e)
		}
		defer r.Body.Close()
		io.Copy(io.Discard, r.Body)
		return r.StatusCode
	}
	if req("https://unrelated.example") == 200 || d.Active() {
		t.Fatal("cross-origin toggle")
	}
	if req(base) != 200 || !d.Active() {
		t.Fatal("local owner cannot enable")
	}
	p.Suspend()
	if d.Active() {
		t.Fatal("background network remained enabled")
	}
	p.Resume()
	if !d.Active() {
		t.Fatal("foreground did not resume")
	}
}
func TestDesktopMustCaptureBaselineBeforeEnable(t *testing.T) {
	d := device(t)
	p, e := PanelForHost(d, true)
	if e != nil {
		t.Fatal(e)
	}
	defer p.Close()
	u, _ := url.Parse(p.URL)
	req, _ := http.NewRequest("POST", p.URL+"control", strings.NewReader(`{"Action":"on"}`))
	req.Header.Set("Origin", "http://"+u.Host)
	req.Header.Set("Content-Type", "application/json")
	resp, e := http.DefaultClient.Do(req)
	if e != nil {
		t.Fatal(e)
	}
	resp.Body.Close()
	if resp.StatusCode != 200 || d.Active() || !p.NeedsBaseline() {
		t.Fatal("network enabled before host baseline")
	}
	if !p.ActivateAfterBaseline() || !d.Active() || p.NeedsBaseline() {
		t.Fatal("desktop activation")
	}
}
