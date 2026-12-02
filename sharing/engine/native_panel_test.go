package engine

import (
	"encoding/hex"
	"encoding/json"
	"strings"
	"testing"
)

func TestNativePanelHasNoHTTPAndControlsDirectly(t *testing.T) {
	a, b := device(t), device(t)
	p, e := NativeForHost(a, false)
	if e != nil {
		t.Fatal(e)
	}
	defer p.Close()
	if p.URL != "" {
		t.Fatalf("native panel must not expose loopback HTTP URL, got %q", p.URL)
	}
	raw, e := p.StateJSON()
	if e != nil {
		t.Fatal(e)
	}
	var st struct {
		Pin         string
		On          bool
		StopPending bool
		Peers       []publicPeer
		Items       []Item
		Outgoing    []deliveryRow
	}
	if e := json.Unmarshal(raw, &st); e != nil {
		t.Fatal(e)
	}
	if st.Pin != a.Pin || st.On {
		t.Fatalf("unexpected initial state: %+v", st)
	}

	// Enable via ControlJSON
	res := p.ControlJSON(`{"Action":"on"}`)
	var ctrl struct {
		OK     bool   `json:"ok"`
		Permit string `json:"permit"`
		Error  string `json:"error"`
	}
	if e := json.Unmarshal([]byte(res), &ctrl); e != nil || !ctrl.OK {
		t.Fatalf("enable failed: %s", res)
	}
	if !a.Active() {
		t.Fatal("device should be active after native on")
	}

	// Approve peer with shared key and verify StateJSON never leaks key or seed
	secretKey := strings.Repeat("a1", 32)
	approveReq, _ := json.Marshal(map[string]any{
		"Action": "approve",
		"Peer": map[string]any{
			"Pin":     b.Pin,
			"Address": "127.0.0.1:43751",
			"Mode":    "lan",
			"Key":     secretKey,
		},
	})
	res = p.ControlJSON(string(approveReq))
	if e := json.Unmarshal([]byte(res), &ctrl); e != nil || !ctrl.OK {
		t.Fatalf("approve failed: %s", res)
	}
	raw, e = p.StateJSON()
	if e != nil {
		t.Fatal(e)
	}
	if strings.Contains(string(raw), secretKey) {
		t.Fatal("StateJSON leaked peer shared key")
	}
	if strings.Contains(string(raw), hex.EncodeToString(a.cfg.Seed)) {
		t.Fatal("StateJSON leaked device private seed")
	}

	// Permit derivation returns derived admission, never raw key
	permitReq, _ := json.Marshal(map[string]any{
		"Action": "permit",
		"Peer":   map[string]any{"Key": secretKey},
	})
	res = p.ControlJSON(string(permitReq))
	ctrl = struct {
		OK     bool   `json:"ok"`
		Permit string `json:"permit"`
		Error  string `json:"error"`
	}{}
	if e := json.Unmarshal([]byte(res), &ctrl); e != nil || !ctrl.OK || ctrl.Permit == "" || ctrl.Permit == secretKey {
		t.Fatalf("unexpected permit response: %s", res)
	}

	// Unknown fields & oversized payloads must be rejected
	res = p.ControlJSON(`{"Action":"on","Extra":1}`)
	if e := json.Unmarshal([]byte(res), &ctrl); e != nil || ctrl.OK || ctrl.Error == "" {
		t.Fatalf("unknown field must be rejected: %s", res)
	}
	res = p.ControlJSON(`{"Action":"` + strings.Repeat("x", 2100) + `"}`)
	if e := json.Unmarshal([]byte(res), &ctrl); e != nil || ctrl.OK || ctrl.Error == "" {
		t.Fatalf("oversized request must be rejected: %s", res)
	}

	// Suspend blocks control actions
	p.Suspend()
	res = p.ControlJSON(`{"Action":"off"}`)
	if e := json.Unmarshal([]byte(res), &ctrl); e != nil || ctrl.OK || !strings.Contains(ctrl.Error, "前台") {
		t.Fatalf("suspended panel must reject control: %s", res)
	}
	p.Resume()

	// Revoke & off
	revokeReq, _ := json.Marshal(map[string]any{
		"Action": "revoke",
		"Peer":   map[string]any{"Pin": b.Pin},
	})
	res = p.ControlJSON(string(revokeReq))
	if e := json.Unmarshal([]byte(res), &ctrl); e != nil || !ctrl.OK {
		t.Fatalf("revoke failed: %s", res)
	}
	res = p.ControlJSON(`{"Action":"off"}`)
	if e := json.Unmarshal([]byte(res), &ctrl); e != nil || !ctrl.OK || a.Active() {
		t.Fatalf("off failed: %s", res)
	}
}

func TestNativeDeliveryCancelIsolationAndCreatedFact(t *testing.T) {
	a, b, c := device(t), device(t), device(t)
	for _, d := range []*Device{a, b, c} {
		enable(t, d)
	}
	for _, d := range []*Device{b, c} {
		paired(t, a, d)
		handshake(t, a, d, "lan")
	}
	path := tempFile(t, "report.pdf")
	tk, _ := a.Ticket()
	if e := a.FileAt(tk, path); e != nil {
		t.Fatal(e)
	}
	p, e := NativeForHost(a, false)
	if e != nil {
		t.Fatal(e)
	}
	defer p.Close()

	raw, e := p.StateJSON()
	if e != nil {
		t.Fatal(e)
	}
	var st struct {
		Outgoing []deliveryRow
	}
	if e := json.Unmarshal(raw, &st); e != nil {
		t.Fatal(e)
	}
	if len(st.Outgoing) != 2 {
		t.Fatalf("expected 2 target rows, got %d", len(st.Outgoing))
	}
	if st.Outgoing[0].FileID == "" || st.Outgoing[0].FileID != st.Outgoing[1].FileID {
		t.Fatalf("expected shared FileID for same capture: %+v", st.Outgoing)
	}
	if st.Outgoing[0].Created <= 0 || st.Outgoing[1].Created != st.Outgoing[0].Created {
		t.Fatalf("expected real positive Created timestamp from Item: %+v", st.Outgoing)
	}

	var rowB, rowC deliveryRow
	for _, r := range st.Outgoing {
		if r.Pin == b.Pin {
			rowB = r
		} else if r.Pin == c.Pin {
			rowC = r
		}
	}
	if rowB.ID == "" || rowC.ID == "" || rowB.ID == rowC.ID {
		t.Fatalf("expected distinct delivery IDs per target: B=%+v C=%+v", rowB, rowC)
	}

	// Mismatched (rowB.ID, c.Pin) must fail
	badCancel, _ := json.Marshal(map[string]any{
		"Action": "cancelDelivery",
		"ItemID": rowB.ID,
		"Peer":   map[string]any{"Pin": c.Pin},
	})
	var ctrl struct {
		OK    bool   `json:"ok"`
		Error string `json:"error"`
	}
	res := p.ControlJSON(string(badCancel))
	if e := json.Unmarshal([]byte(res), &ctrl); e != nil || ctrl.OK {
		t.Fatalf("cross-peer cancel must fail: %s", res)
	}

	// Exact (rowB.ID, b.Pin) cancels only B, leaving C waiting
	okCancel, _ := json.Marshal(map[string]any{
		"Action": "cancelDelivery",
		"ItemID": rowB.ID,
		"Peer":   map[string]any{"Pin": b.Pin},
	})
	res = p.ControlJSON(string(okCancel))
	if e := json.Unmarshal([]byte(res), &ctrl); e != nil || !ctrl.OK {
		t.Fatalf("cancel B failed: %s", res)
	}
	raw, _ = p.StateJSON()
	_ = json.Unmarshal(raw, &st)
	var bStatus, cStatus string
	for _, r := range st.Outgoing {
		if r.Pin == b.Pin {
			bStatus = r.Status
		} else if r.Pin == c.Pin {
			cStatus = r.Status
		}
	}
	if bStatus != "cancelled" || cStatus != "waiting" {
		t.Fatalf("expected B=cancelled C=waiting, got B=%s C=%s", bStatus, cStatus)
	}
}

func TestNativeMobileLifecycle(t *testing.T) {
	d := device(t)
	p, e := NativeForMobile(d)
	if e != nil {
		t.Fatal(e)
	}
	defer p.Close()
	if p.URL != "" {
		t.Fatalf("native mobile panel must not open HTTP listener: %q", p.URL)
	}
	// Mobile starts paused until Resume (foreground)
	res := p.ControlJSON(`{"Action":"on"}`)
	var ctrl struct {
		OK    bool   `json:"ok"`
		Error string `json:"error"`
	}
	if e := json.Unmarshal([]byte(res), &ctrl); e != nil || ctrl.OK {
		t.Fatalf("paused mobile panel must reject on: %s", res)
	}
	p.Resume()
	res = p.ControlJSON(`{"Action":"on"}`)
	if e := json.Unmarshal([]byte(res), &ctrl); e != nil || !ctrl.OK || !d.Active() {
		t.Fatalf("resumed mobile panel on failed: %s", res)
	}
	p.Suspend()
	if d.Active() {
		t.Fatal("suspend must stop mobile networking")
	}
	p.Resume()
	if !d.Active() {
		t.Fatal("resume must restore clean checkpointed mobile sharing")
	}
	res = p.ControlJSON(`{"Action":"off"}`)
	if e := json.Unmarshal([]byte(res), &ctrl); e != nil || !ctrl.OK || d.Active() {
		t.Fatalf("mobile off failed: %s", res)
	}
}
