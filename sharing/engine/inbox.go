package engine

import (
	"crypto/sha256"
	"encoding/hex"
	"encoding/json"
	"errors"
	"io"
	"os"
	"path/filepath"
	"time"
)

// A proof is local to one transfer and only reusable while this exact private
// regular file is still the published payload. Neither an ID nor a size is proof.
type inboxProof struct {
	id   string
	info os.FileInfo
}

func realDir(parent *os.Root, name string) (*os.Root, error) {
	info, e := parent.Lstat(name)
	if e != nil {
		return nil, e
	}
	if !info.IsDir() {
		return nil, errors.New("收件目录无效")
	}
	dir, e := parent.OpenRoot(name)
	if e != nil {
		return nil, e
	}
	opened, e := dir.Stat(".")
	if e != nil || !os.SameFile(info, opened) {
		dir.Close()
		return nil, errors.New("收件目录已改变")
	}
	return dir, nil
}
func (d *Device) inboxRoot() (*os.Root, error) {
	app, e := os.OpenRoot(d.root)
	if e != nil {
		return nil, e
	}
	defer app.Close()
	st, e := app.Stat(".")
	if e != nil || !os.SameFile(d.appDir, st) {
		return nil, errors.New("应用存储位置已改变")
	}
	in, e := realDir(app, "in")
	if e != nil {
		return nil, e
	}
	st, e = in.Stat(".")
	if e != nil || !os.SameFile(d.inDir, st) {
		in.Close()
		return nil, errors.New("收件箱位置已改变")
	}
	return in, nil
}
func payloadDir(in *os.Root, it Item) (*os.Root, error) {
	slot, e := realDir(in, it.ID)
	if e != nil {
		return nil, e
	}
	defer slot.Close()
	return realDir(slot, "payload")
}
func (d *Device) openPayload(it Item) (*os.File, os.FileInfo, error) {
	in, e := d.inboxRoot()
	if e != nil {
		return nil, nil, e
	}
	defer in.Close()
	dir, e := payloadDir(in, it)
	if e != nil {
		return nil, nil, e
	}
	defer dir.Close()
	st, e := dir.Lstat(it.Name)
	if e != nil || !st.Mode().IsRegular() || st.Size() != it.Size {
		return nil, nil, errFull
	}
	f, e := openRegular(dir, it.Name)
	if e != nil {
		return nil, nil, e
	}
	info, e := f.Stat()
	if e != nil || !unchanged(st, info) || !privateFile(f, info) {
		f.Close()
		return nil, nil, errFull
	}
	return f, info, nil
}
func (d *Device) currentProof(it Item, p *inboxProof) bool {
	if p == nil || p.id != it.ID {
		return false
	}
	f, st, e := d.openPayload(it)
	if e != nil {
		return false
	}
	f.Close()
	return unchanged(p.info, st)
}

// Preview bytes come from the same checked private handle as receipt proofs.
func (d *Device) ReceiptPreview(id string) ([]byte, error) {
	const limit = 8 << 20
	d.mu.Lock()
	it, ok := d.entries["in"+id]
	d.mu.Unlock()
	if !ok || it.Size <= 0 || it.Size > limit {
		return nil, denied
	}
	f, _, err := d.openPayload(it)
	if err != nil {
		return nil, err
	}
	defer f.Close()
	data, err := io.ReadAll(io.LimitReader(f, it.Size+1))
	if err != nil || int64(len(data)) != it.Size || contentID(it.Name, data) != id {
		return nil, denied
	}
	return data, nil
}

// Hash outside mu. Bound pre-manifest work: an unusually slow inventory must
// yield to the normal streaming path rather than let the peer's idle timer fire.
func (d *Device) inspectPayload(it Item, check func() error, until time.Time) (*inboxProof, error) {
	if time.Now().After(until) {
		return nil, nil
	}
	f, st, e := d.openPayload(it)
	if e != nil {
		return nil, nil
	}
	defer f.Close()
	h := sha256.New()
	io.WriteString(h, it.Name)
	h.Write([]byte{0})
	buf := make([]byte, 64<<10)
	for left := it.Size; left > 0; {
		if e := check(); e != nil {
			return nil, e
		}
		if time.Now().After(until) {
			return nil, nil
		}
		chunk := buf[:min(left, int64(len(buf)))]
		if _, e := io.ReadFull(f, chunk); e != nil {
			return nil, nil
		}
		h.Write(chunk)
		left -= int64(len(chunk))
	}
	if hex.EncodeToString(h.Sum(nil)) != it.ID {
		return nil, nil
	}
	return &inboxProof{it.ID, st}, nil
}

func (d *Device) commitExisting(it, old Item, tmp string, p *inboxProof) error {
	if old.Name != it.Name || old.Size != it.Size {
		return denied
	}
	in, e := d.inboxRoot()
	if e != nil {
		return e
	}
	defer in.Close()
	// An index in memory is not permission to overwrite an unknown directory.
	slot, e := realDir(in, it.ID)
	if e != nil {
		return e
	}
	mst, e := slot.Lstat("meta")
	if e != nil || !mst.Mode().IsRegular() {
		slot.Close()
		return errors.New("收件索引无效")
	}
	meta, e := openRegular(slot, "meta")
	slot.Close()
	if e != nil {
		return e
	}
	info, e := meta.Stat()
	if e != nil || !unchanged(mst, info) || !privateFile(meta, info) || info.Size() > 32<<10 {
		meta.Close()
		return denied
	}
	raw, e := io.ReadAll(io.LimitReader(meta, 32<<10))
	meta.Close()
	var persisted Item
	if e != nil || json.Unmarshal(raw, &persisted) != nil || persisted.ID != old.ID || persisted.Name != old.Name || persisted.Size != old.Size || persisted.LANOnly != old.LANOnly {
		return errors.New("收件索引已改变，未确认接收")
	}
	if !d.currentProof(it, p) {
		if tmp == "" {
			return errFull
		}
		dir, e := payloadDir(in, it)
		if e != nil {
			return e
		}
		defer dir.Close()
		dest, e := dir.Lstat(it.Name)
		if e != nil && !os.IsNotExist(e) {
			return e
		}
		if e == nil && !dest.Mode().IsRegular() {
			return errors.New("收件槽位不是普通文件，未确认接收")
		}
		// The already-hashed, flushed stage replaces only the directory entry.
		// Even a hard link at the destination is not written through.
		source := filepath.Join(filepath.Base(tmp), "payload", it.Name)
		st, e := in.Lstat(source)
		if e != nil || p == nil || p.id != it.ID || !unchanged(p.info, st) {
			return errFull
		}
		if e = in.Rename(source, filepath.Join(it.ID, "payload", it.Name)); e != nil {
			return e
		}
		if !d.currentProof(it, p) {
			return errFull
		}
	}
	if old.LANOnly == it.LANOnly {
		return nil
	}
	// Charge a WAN promotion only after payload publication/verification. A failed
	// metadata commit leaves the previous policy in force and sends no receipt.
	if tmp == "" {
		var e error
		tmp, e = os.MkdirTemp(filepath.Join(d.root, "in"), ".stage-")
		if e != nil {
			return e
		}
		defer os.RemoveAll(tmp)
	}
	it.Created = time.Now().Unix()
	it.From = old.From
	if e := writeItemMeta(tmp, it); e != nil {
		return e
	}
	if e := in.Rename(filepath.Join(filepath.Base(tmp), "meta"), filepath.Join(it.ID, "meta")); e != nil {
		return e
	}
	d.entries["in"+it.ID] = it
	if !d.currentProof(it, p) {
		return errFull
	}
	return nil
}

// New slots already used a sibling-directory rename in v3. Require an actual
// private inbox, the verified stage inode, and an unused ID before publishing.
func (d *Device) publishInbox(tmp string, it Item, p *inboxProof) error {
	if tmp == "" || p == nil || p.id != it.ID || p.info.Size() != it.Size {
		return errFull
	}
	in, e := d.inboxRoot()
	if e != nil {
		return e
	}
	defer in.Close()
	from := filepath.Base(tmp)
	staged, e := in.Lstat(filepath.Join(from, "payload", it.Name))
	if e != nil || !unchanged(p.info, staged) {
		return errFull
	}
	if _, e = in.Lstat(it.ID); !os.IsNotExist(e) {
		return errors.New("收件位置已占用或不可访问")
	}
	if e = writeItemMeta(tmp, it); e != nil {
		return e
	}
	e = in.Rename(from, it.ID)
	if e != nil {
		return e
	}
	if !d.currentProof(it, p) {
		return errors.New("新收件未能验证发布，未确认接收")
	}
	d.entries["in"+it.ID] = it
	return nil
}
