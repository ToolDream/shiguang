package engine

import (
	"encoding/json"
	"errors"
	"os"
	"strings"
	"testing"
)

func chooseIDs(ids ...string) string {
	if ids == nil {
		return "[]"
	}
	b, _ := json.Marshal(ids)
	return string(b)
}

func TestMobileChooseDelivery(t *testing.T) {
	phone, one, two := device(t), device(t), device(t)
	for _, d := range []*Device{phone, one, two} {
		enable(t, d)
		if e := d.mobileBegin(false); e != nil {
			t.Fatal(e)
		}
	}
	for _, d := range []*Device{one, two} {
		paired(t, phone, d)
		handshake(t, phone, d, "lan")
	}
	snapshot, e := phone.MobileCapture()
	if e != nil {
		t.Fatal(e)
	}
	for _, d := range []*Device{one, two} {
		d.enable(false)
	}
	id := func(p *Device) string { return digest([]byte(phone.cfg.Peers[p.Pin].audience())) }
	list, e := phone.MobileChoose(snapshot, "")
	if e != nil {
		t.Fatal(e)
	}
	var rows []struct{ ID, Label string }
	if json.Unmarshal([]byte(list), &rows) != nil || len(rows) != 2 || rows[0].Label == rows[1].Label || !strings.Contains(list, one.Pin[:12]) || !strings.Contains(list, two.Pin[:12]) {
		t.Fatal("offline recipients with same endpoint not distinguishable", list)
	}
	// The cold extension and pre-upgrade pending files use this unchanged format.
	var mirror map[string]json.RawMessage
	if json.Unmarshal([]byte(snapshot), &mirror) != nil || len(mirror) != 3 || mirror["Intent"] == nil || mirror["Allowed"] == nil || mirror["LAN"] == nil || strings.Contains(snapshot, "127.0.0.1") || strings.Contains(snapshot, one.Pin) || strings.Contains(snapshot, phone.cfg.Peers[one.Pin].Grant) {
		t.Fatal("extension ceiling leaked peer details or changed format")
	}
	if _, e = phone.MobileChoose(snapshot, "[]"); e == nil {
		t.Fatal("empty selection allowed")
	}
	if len(phone.outgoing()) != 0 {
		t.Fatal("opening/cancelling confirmation enqueued")
	}
	narrowed, e := phone.MobileChoose(snapshot, chooseIDs(id(one)))
	if e != nil {
		t.Fatal(e)
	}
	data := []byte("selected only\x00")
	if e = phone.MobileSubmit(narrowed, "picked.bin", data); e != nil {
		t.Fatal(e)
	}
	if got := phone.outgoing(); len(got) != 1 || got[0].Pin != one.Pin {
		t.Fatal("unselected device on order", got)
	}
	phone.enable(false)
	if e = phone.mobileCheckpoint(); e != nil {
		t.Fatal(e)
	}
	phone, e = Open(phone.root)
	if e != nil {
		t.Fatal(e)
	}
	if e = phone.mobileBegin(true); e != nil {
		t.Fatal(e)
	}
	enable(t, phone)
	if phone.MobileSubmit(narrowed, "late-read", data) == nil {
		t.Fatal("delayed read replayed after background")
	}
	for _, d := range []*Device{two, one, two} {
		enable(t, d)
		handshake(t, phone, d, "lan")
	}
	if len(two.items(false)) != 0 || len(one.items(false)) != 1 {
		t.Fatal("unexpected delivery")
	}
	path, e := one.Export(contentID("picked.bin", data))
	if e != nil {
		t.Fatal(e)
	}
	got, e := os.ReadFile(path)
	if e != nil || string(got) != string(data) {
		t.Fatal("wrong delivered bytes", e)
	}
	// The receiving mobile endpoint can initiate an independent return import.
	replyCeiling, e := one.MobileCapture()
	if e != nil {
		t.Fatal(e)
	}
	reply, e := one.MobileChoose(replyCeiling, chooseIDs(digest([]byte(one.cfg.Peers[phone.Pin].audience()))))
	if e != nil {
		t.Fatal(e)
	}
	if e = one.MobileSubmit(reply, "reply.bin", data); e != nil {
		t.Fatal(e)
	}
	handshake(t, one, phone, "lan")
	replyFile, e := phone.Export(contentID("reply.bin", data))
	if e != nil {
		t.Fatal(e)
	}
	got, e = os.ReadFile(replyFile)
	if e != nil || string(got) != string(data) {
		t.Fatal("incorrect mobile return delivery", e)
	}
	old, e := phone.MobileChoose(snapshot, chooseIDs(id(one)))
	if e != nil {
		t.Fatal(e)
	}
	if e = phone.MobileSubmit(old, "revoked.bin", data); e != nil {
		t.Fatal(e)
	}
	if e = phone.Revoke(one.Pin); e != nil {
		t.Fatal(e)
	}
	approve(t, phone, one, "lan", "")
	handshake(t, phone, one, "lan")
	if len(one.items(false)) != 1 {
		t.Fatal("repaired peer inherited old queued file")
	}
	if _, e = phone.MobileChoose(snapshot, chooseIDs(id(one))); e == nil {
		t.Fatal("new pairing selectable in old draft")
	}
	if phone.MobileSubmit(old, "repaired.bin", data) == nil {
		t.Fatal("old selection survived repair")
	}
	multi, e := phone.MobileChoose(snapshot, chooseIDs(id(one), id(two)))
	if e != nil {
		t.Fatal(e)
	}
	ticket, e := phone.mobileTicket(multi)
	if e != nil || len(ticket.audience) != 1 || ticket.audience[0] != phone.cfg.Peers[two.Pin].audience() {
		t.Fatal("must intersect frozen, selected and live grants", e)
	}
}

func TestMobileChooseWANOnly(t *testing.T) {
	phone, lan, wan := device(t), device(t), device(t)
	for _, d := range []*Device{phone, lan, wan} {
		enable(t, d)
	}
	if e := phone.mobileBegin(false); e != nil {
		t.Fatal(e)
	}
	paired(t, phone, lan)
	handshake(t, phone, lan, "lan")
	key := strings.Repeat("ab", 32)
	approve(t, phone, wan, "direct", key)
	approve(t, wan, phone, "direct", key)
	handshake(t, phone, wan, "direct")
	s, _ := phone.MobileCapture()
	selected, e := phone.MobileChoose(s, chooseIDs(digest([]byte(phone.cfg.Peers[wan.Pin].audience()))))
	if e != nil {
		t.Fatal(e)
	}
	var n mobileSnapshot
	if json.Unmarshal([]byte(selected), &n) != nil || n.LAN {
		t.Fatal("unselected LAN allowed staging")
	}
	f, e := os.CreateTemp(t.TempDir(), "large")
	if e != nil {
		t.Fatal(e)
	}
	defer f.Close()
	if e = f.Truncate(MaxFile + 1); e != nil {
		t.Fatal(e)
	}
	if e = phone.MobileFile(selected, "large.bin", f); !errors.Is(e, errWANSize) || len(phone.outgoing()) != 0 {
		t.Fatal("WAN size limit not enforced", e)
	}
}
