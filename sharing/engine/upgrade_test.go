package engine

import (
	"crypto/sha256"
	"encoding/json"
	"errors"
	"fmt"
	"os"
	"path/filepath"
	"runtime"
	"strings"
	"testing"
	"time"
)

// Write the final on-disk layout from the v3 writer, not today's Item or installer.
// Historical device.go SHA256: 51b6bdf3468513c438775247df919da1a18795448d8c41f08712d21fc2f30970.
func writeV3Record(t *testing.T, root, dir, name string, audience ...string) string {
	t.Helper()
	data := []byte(name)
	id := fmt.Sprintf("%x", sha256.Sum256([]byte(name+"\x00"+string(data))))
	base := filepath.Join(root, dir, id)
	if err := os.Mkdir(base, 0700); err != nil {
		t.Fatal(err)
	}
	payload := filepath.Join(base, "data")
	if dir == "in" {
		if err := os.Mkdir(filepath.Join(base, "payload"), 0700); err != nil {
			t.Fatal(err)
		}
		payload = filepath.Join(base, "payload", name)
	}
	meta, err := json.Marshal(struct {
		ID, Name string
		Size     int
		Created  int64
		Audience []string `json:",omitempty"`
	}{id, name, len(data), time.Now().Unix(), audience})
	if err != nil {
		t.Fatal(err)
	}
	if err = os.WriteFile(payload, data, 0600); err != nil {
		t.Fatal(err)
	}
	if err = os.WriteFile(filepath.Join(base, "meta"), meta, 0600); err != nil {
		t.Fatal(err)
	}
	return id
}

// Only the historical wire spelling (two 16-byte, lowercase hex grants) is retired.
func TestUpgradeMixedSpool(t *testing.T) {
	a, b := device(t), device(t)
	enable(t, a)
	enable(t, b)
	paired(t, a, b)
	handshake(t, a, b, "lan")
	peer := a.cfg.Peers[b.Pin]
	old := peer.Grant + ":" + peer.RemoteGrant
	current := "v3:" + peer.Pin + ":" + old
	original := tempFile(t, "original")
	add := func(dir, name string, aud ...string) string {
		t.Helper()
		return writeV3Record(t, a.root, dir, name, aud...)
	}
	// A real queued copy from an offline but confirmed V3 peer's sender.
	if e := a.PublishFile(original); e != nil {
		t.Fatal(e)
	}
	retired := add("out", "same-in-and-out", old, strings.Repeat("ab", 16)+":"+strings.Repeat("cd", 16))
	received := add("in", "same-in-and-out", old)
	mixed := add("out", "mixed", old, current)
	orphan := add("out", "not-in-current-peer-list", "v3:"+strings.Repeat("f", 64)+":"+old)
	for _, tc := range []struct{ name, aud string }{
		{"empty", ""}, {"short", old[1:]}, {"extra", old + ":"}, {"uppercase", strings.ToUpper(strings.Repeat("ab", 16) + ":" + strings.Repeat("cd", 16))}, {"badhex", "z" + old[1:]}, {"other-delimiter", old[:32] + "/" + old[33:]},
	} {
		add("out", tc.name, tc.aud)
	}
	add("out", "no-audience")
	add("out", "old-and-unknown", old, "future")
	future := add("out", "unknown metadata", current)
	path := filepath.Join(a.root, "out", future, "meta")
	raw, e := os.ReadFile(path)
	if e != nil {
		t.Fatal(e)
	}
	var meta map[string]any
	if e = json.Unmarshal(raw, &meta); e != nil {
		t.Fatal(e)
	}
	meta["UnknownOrigin"] = "future-version"
	raw, e = json.Marshal(meta)
	if e != nil {
		t.Fatal(e)
	}
	if e = os.WriteFile(path, raw, 0600); e != nil {
		t.Fatal(e)
	}
	for i := 0; i < 2; i++ {
		reopened, e := Open(a.root)
		if e != nil {
			t.Fatal(e)
		}
		a = reopened
		if _, e = os.Stat(filepath.Join(a.root, "out", retired)); !os.IsNotExist(e) {
			t.Fatal("pure V2 cache still on disk", e)
		}
		disk, e := os.ReadDir(filepath.Join(a.root, "out"))
		if e != nil || len(disk) != 12 {
			t.Fatal("unexpected leftover cache/staging area", len(disk), e)
		}
		panel, e := PanelFor(a)
		if e != nil {
			t.Fatal(e)
		}
		out := panel.state().(map[string]any)["Out"]
		panel.Close()
		if out != 11 { // pure v3 byte-only item excluded on desktop; unknown/mixed still count
			t.Fatal("panel counted wrong entries", out)
		}
		path, e := a.Export(received)
		if e != nil {
			t.Fatal(e)
		}
		if data, e := os.ReadFile(path); e != nil || string(data) != "same-in-and-out" {
			t.Fatal("inbox was altered", e)
		}
		if data, e := os.ReadFile(original); e != nil || string(data) != "original" {
			t.Fatal("original was altered", e)
		}
		if aud := a.entries["out"+mixed].Audience; len(aud) != 2 || aud[0] != old || aud[1] != current {
			t.Fatal("mixed recipients changed", aud)
		}
		if len(a.entries["out"+orphan].Audience) != 1 {
			t.Fatal("offline/unlisted V3 cache removed")
		}
	}
	enable(t, a)
	if e := a.publish("fresh", []byte("forward")); e != nil {
		t.Fatal(e)
	}
	if e := b.publish("reply", []byte("reverse")); e != nil {
		t.Fatal(e)
	}
	handshake(t, a, b, "lan")
	if got := b.items(false); len(got) != 2 {
		t.Fatal("wanted only a source reference and fresh snapshot; untraceable desktop cache must not send", got)
	}
	for name, data := range map[string]string{"original": "original", "fresh": "forward"} {
		p, e := b.Export(contentID(name, []byte(data)))
		if e != nil {
			t.Fatal(e)
		}
		bytes, e := os.ReadFile(p)
		if e != nil || string(bytes) != data {
			t.Fatal(name, e)
		}
	}
	path, e = a.Export(contentID("reply", []byte("reverse")))
	if e != nil {
		t.Fatal(e)
	}
	if bytes, e := os.ReadFile(path); e != nil || string(bytes) != "reverse" {
		t.Fatal("reverse", e)
	}
}
func TestUpgradeResumesInterruptedRemoval(t *testing.T) {
	d := device(t)
	data := []byte("retired")
	id := contentID("old", data)
	old := strings.Repeat("ad", 16) + ":" + strings.Repeat("bc", 16)
	if e := d.put("out", Item{ID: id, Name: "old", Size: int64(len(data)), Audience: []string{old}}, data); e != nil {
		t.Fatal(e)
	}
	// Simulate interruption after the atomic retirement rename, during recursive removal.
	retired := filepath.Join(d.root, "out", ".retired-v2-"+id)
	if e := os.Rename(filepath.Join(d.root, "out", id), retired); e != nil {
		t.Fatal(e)
	}
	if e := os.Remove(filepath.Join(retired, "meta")); e != nil {
		t.Fatal(e)
	}
	for i := 0; i < 2; i++ {
		d2, e := Open(d.root)
		if e != nil {
			t.Fatal(e)
		}
		if len(d2.items(true)) != 0 {
			t.Fatal("partial item indexed")
		}
		if _, e = os.Stat(retired); !os.IsNotExist(e) {
			t.Fatal("partial cache not cleaned", e)
		}
	}
}

func TestUpgradeReportsCleanupFailureAndRetries(t *testing.T) {
	if runtime.GOOS == "windows" || os.Geteuid() == 0 {
		t.Skip("requires unprivileged Unix directory permissions")
	}
	d := device(t)
	data := []byte("file")
	id := contentID("file", data)
	grant := strings.Repeat("12", 16) + ":" + strings.Repeat("34", 16)
	if e := d.put("out", Item{ID: id, Name: "file", Size: int64(len(data)), Audience: []string{grant}}, data); e != nil {
		t.Fatal(e)
	}
	base := filepath.Join(d.root, "out")
	item := filepath.Join(base, id)
	retired := filepath.Join(base, retiredV2+id)
	for _, path := range []string{base, item} {
		if e := os.Chmod(path, 0500); e != nil {
			t.Fatal(e)
		}
		_, e := Open(d.root)
		// On the second attempt the rename succeeds, but unlinking its children fails.
		restore := path
		if path == item {
			restore = retired
		}
		if err := os.Chmod(restore, 0700); err != nil {
			t.Fatal(err)
		}
		if !errors.Is(e, os.ErrPermission) || !strings.Contains(e.Error(), id) {
			t.Fatalf("expected per-item permission error, got %v", e)
		}
	}
	reopened, e := Open(d.root)
	if e != nil || len(reopened.items(true)) != 0 {
		t.Fatal("recovery failed", e)
	}
	if disk, e := os.ReadDir(base); e != nil || len(disk) != 0 {
		t.Fatal("leaked retirement directory", disk, e)
	}
}
