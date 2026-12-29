package engine

import (
	"crypto/rand"
	"encoding/hex"
	"errors"
	"fmt"
	"os"
	"path/filepath"
	"strings"
	"time"
)

// Private local metadata. The wire carries an opaque event ID, never Path.
type pathRef struct{ Path, Parent string }

var errSource = errors.New("源文件不可用或已改变，请检查原位置并重新复制")

func (d *Device) FileAt(t EventTicket, path string) error {
	if e := t.Eligible(); e != nil {
		return e
	}
	if !filepath.IsAbs(path) || strings.HasPrefix(path, `\\`) || !nameOK(filepath.Base(path)) {
		return errSource
	}
	if filepath.Clean(path) != path {
		return errSource
	}
	dir := filepath.Dir(path)
	ref := pathRef{Path: path}
	root, e := os.OpenRoot(dir)
	if e != nil {
		return errSource
	}
	defer root.Close()
	if ref.Parent, e = directoryID(root); e != nil {
		return errSource
	}
	st, e := root.Lstat(filepath.Base(path))
	if e != nil || !st.Mode().IsRegular() {
		return errSource
	}
	return d.queueReference(t, ref, st.Size())
}
func (ref *pathRef) locate() (*os.Root, os.FileInfo, error) {
	root, e := os.OpenRoot(filepath.Dir(ref.Path))
	if e != nil {
		return nil, nil, errSource
	}
	id, e := directoryID(root)
	st, err := root.Lstat(filepath.Base(ref.Path))
	if e != nil || err != nil || id != ref.Parent || !st.Mode().IsRegular() {
		root.Close()
		return nil, nil, errSource
	}
	return root, st, nil
}

// No source descriptor survives capture. Persist one metadata-only directory.
func (d *Device) queueReference(t EventTicket, ref pathRef, size int64) error {
	d.mu.Lock()
	defer d.mu.Unlock()
	aud, lan, e := d.outPolicy(t, size)
	if e != nil {
		return e
	}
	d.prune()
	// Re-copying the same path offline needs no second metadata slot. Never
	// coalesce across different recipient ceilings or with an in-flight receipt.
	if len(d.conns) == 0 {
		for _, old := range d.entries {
			if old.Ref == nil || *old.Ref != ref || old.Size != size || len(old.Audience) != len(aud) {
				continue
			}
			same := true
			for _, a := range aud {
				if !has(old.Audience, a) {
					same = false
					break
				}
			}
			if same {
				old.Created = time.Now().Unix()
				old.Generation = rand.Text()
				old.held = nil
				old.last = nil
				return d.writeRef(old)
			}
		}
	}
	var token [32]byte
	if _, e = rand.Read(token[:]); e != nil {
		return e
	}
	id := hex.EncodeToString(token[:])
	tmp, e := os.MkdirTemp(filepath.Join(d.root, "out"), ".stage-")
	if e != nil {
		return e
	}
	defer os.RemoveAll(tmp)
	return d.install("out", tmp, Item{ID: id, Name: filepath.Base(ref.Path), Size: size, Audience: aud, Ref: &ref, LANOnly: lan})
}
func (d *Device) refState(it Item, grant, mode string, n int64, ack bool) error {
	d.mu.Lock()
	defer d.mu.Unlock()
	old, ok := d.entries["out"+it.ID]
	if !ok || old.Generation != it.Generation || has(old.held, grant) || !has(old.Audience, grant) || old.Ref == nil || (!ack && has(old.Paused, grant)) {
		return denied
	}
	if mode != "lan" {
		if n > MaxFile || old.LANOnly {
			return errWANSize
		}
		if n > old.Size && n-old.Size > maxBytes-d.wanBytes() {
			return errFull
		}
	}
	if !ack && (mode == "lan" || n <= old.Size) {
		return nil
	}
	if mode != "lan" && n > old.Size {
		old.Size = n
	} // high-water WAN quota; edits cannot skirt the budget
	if ack {
		if e := d.removeTarget(old, grant); e != nil {
			return e
		}

		return nil
	}
	return d.writeRef(old)
}
func (d *Device) writeRef(it Item) error {
	if e := writeItemMeta(filepath.Join(d.root, "out", it.ID), it); e != nil {
		return e
	}
	d.entries["out"+it.ID] = it
	return nil
}
func (d *Device) sourceWarning(it Item, e error) {
	d.mu.Lock()
	defer d.mu.Unlock()
	d.eventRevision = d.revision
	d.eventMessage = fmt.Sprintf("%s：%s；未向该设备投递", it.Name, e)
}
