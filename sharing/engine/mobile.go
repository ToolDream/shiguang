package engine

import (
	"bytes"
	"crypto/rand"
	"encoding/hex"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"os"
	"sort"
	"strings"
)

// This is an upper bound for a user-initiated import, never a network credential.
// A share extension only sees hashes, not device keys, peer addresses or spool paths.
var errRetryMobileOff = errors.New("网络已停止，关闭尚未保存。请在面板重试保存关闭，无需开启共享")

type mobileSnapshot struct {
	LAN     bool   `json:",omitempty"` // local staging hint only; never grants a recipient
	Session string `json:",omitempty"` // set only on a confirmed foreground selection
	Intent  string
	Allowed []string
}

func (d *Device) mobileSnapshot() (string, error) {
	if d.mobileStopPending {
		return "", errRetryMobileOff
	}
	if d.cfg.MobileIntent == "" || (!d.mobileLive && !d.cfg.MobileResume) {
		return "", errors.New("共享未开启，请开启后重新选择文件")
	}
	s := mobileSnapshot{Intent: d.cfg.MobileIntent}
	for _, p := range d.cfg.Peers {
		if a := p.audience(); a != "" {
			if p.Mode == "lan" {
				s.LAN = true
			}
			s.Allowed = append(s.Allowed, digest([]byte(a)))
		}
	}
	if len(s.Allowed) == 0 {
		return "", errors.New("没有已完成首次同步的收件设备，请先配对")
	}
	b, e := json.Marshal(s)
	return string(b), e
}
func (d *Device) MobileCapture() (string, error) {
	d.mu.Lock()
	defer d.mu.Unlock()
	return d.mobileSnapshot()
}
func (d *Device) MobileSubmit(snapshot, name string, data []byte) error {
	t, e := d.mobileTicket(snapshot)
	if e != nil {
		return e
	}
	return d.outStream(t, name, bytes.NewReader(data), int64(len(data)), nil)
}

// The native host holds the provider grant and this regular file open until return.
func (d *Device) MobileFile(snapshot, name string, f *os.File) error {
	t, e := d.mobileTicket(snapshot)
	if e != nil {
		return e
	}
	info, e := f.Stat()
	if e != nil || !info.Mode().IsRegular() {
		return errors.New("无法读取普通文件")
	}
	return d.outStream(t, name, io.NewSectionReader(f, 0, info.Size()), info.Size(), func() error {
		after, _ := f.Stat()
		if !unchanged(info, after) {
			return errors.New("导入期间源文件已改变")
		}
		return nil
	})
}
func (d *Device) mobileTicket(snapshot string) (EventTicket, error) {
	d.mu.Lock()
	defer d.mu.Unlock()
	return d.mobileTicketLocked(snapshot)
}

func (d *Device) mobileTicketLocked(snapshot string) (EventTicket, error) {
	if len(snapshot) > 4096 {
		return EventTicket{}, denied
	}
	var s mobileSnapshot
	if json.Unmarshal([]byte(snapshot), &s) != nil || len(s.Allowed) > 32 {
		return EventTicket{}, errors.New("导入凭据无效，请重新选择")
	}
	if s.Session != "" && s.Session != d.mobileSession {
		return EventTicket{}, errors.New("发送确认已失效，请在前台重新选择")
	}
	if d.mobileStopPending {
		return EventTicket{}, errRetryMobileOff
	}
	if !d.on || !d.mobileLive || s.Intent == "" || d.cfg.MobileIntent != s.Intent {
		return EventTicket{}, errors.New("共享已暂停或开关已改变，请在前台重新选择")
	}
	t := EventTicket{run: d.epoch}
	for _, p := range d.cfg.Peers {
		if a := p.audience(); a != "" && has(s.Allowed, digest([]byte(a))) {
			t.audience = append(t.audience, a)
		}
	}
	if len(t.audience) == 0 {
		return EventTicket{}, errors.New("原收件范围已失效，请重新选择文件和设备")
	}
	return t, nil
}

// An empty request lists choices for the main app only. A JSON array is an
// explicit selection (including []); the returned ceiling can only shrink.
func (d *Device) MobileChoose(frozen, selection string) (string, error) {
	d.mu.Lock()
	defer d.mu.Unlock()
	t, e := d.mobileTicketLocked(frozen)
	if e != nil {
		return "", e
	}
	var ids []string
	if selection != "" && (len(selection) > 4096 || json.Unmarshal([]byte(selection), &ids) != nil || len(ids) > 32) {
		return "", denied
	}
	type target struct{ ID, Label string }
	var choices []target
	narrowed := mobileSnapshot{Intent: d.cfg.MobileIntent, Session: d.mobileSession}
	for _, p := range d.cfg.Peers {
		a := p.audience()
		if a == "" || !has(t.audience, a) {
			continue
		}
		id := digest([]byte(a))
		if selection == "" {
			label := p.Address
			if label == "" {
				label = "设备"
			}
			short := p.Pin[:min(len(p.Pin), 12)]
			for _, other := range d.cfg.Peers {
				if other.Pin != p.Pin && strings.HasPrefix(other.Pin, short) {
					short = p.Pin
					break
				}
			}
			choices = append(choices, target{id, label + " · " + short})
		} else if has(ids, id) {
			narrowed.Allowed = append(narrowed.Allowed, id)
			narrowed.LAN = narrowed.LAN || p.Mode == "lan"
		}
	}
	var result any = narrowed
	if selection == "" {
		sort.Slice(choices, func(i, j int) bool { return choices[i].Label < choices[j].Label })
		result = choices
	} else if len(narrowed.Allowed) == 0 {
		return "", errors.New("没有仍获授权的所选设备，未发送")
	}
	b, e := json.Marshal(result)
	return string(b), e
}

// An ON preference without a clean checkpoint is not permission to restart.
func (d *Device) mobileRecovery() (wanted, uncertain bool) {
	d.mu.Lock()
	defer d.mu.Unlock()
	return d.cfg.MobileIntent != "" && d.cfg.MobileResume, d.cfg.MobileIntent != "" && !d.cfg.MobileResume
}
func (d *Device) mobileBegin(restore bool) error {
	d.mu.Lock()
	defer d.mu.Unlock()
	if d.mobileStopPending {
		return errRetryMobileOff
	}
	if restore {
		if !d.cfg.MobileResume || d.cfg.MobileIntent == "" {
			return errors.New("没有可用的安全恢复记录")
		}
	} else {
		var token [16]byte
		if _, e := rand.Read(token[:]); e != nil {
			return e
		}
		d.cfg.MobileIntent = hex.EncodeToString(token[:])
	}
	// Commit the consumed state BEFORE starting the listener. A kill during a
	// foreground run can no longer replay an older ON on the next startup.
	d.cfg.MobileResume = false
	d.mobileSession = rand.Text()
	d.mobileLive = true
	if e := d.save(); e != nil {
		d.forgetMobileLocked()
		return e
	}
	return nil
}
func (d *Device) mobileCheckpoint() error {
	d.mu.Lock()
	defer d.mu.Unlock()
	if !d.mobileLive || d.cfg.MobileIntent == "" {
		return errors.New("共享已停止")
	}
	d.mobileLive = false
	d.cfg.MobileResume = true
	if e := d.save(); e != nil {
		d.forgetMobileLocked()
		return e
	}
	return nil
}
func (d *Device) forgetMobileLocked() {
	d.mobileLive = false
	d.cfg.MobileIntent = ""
	d.cfg.MobileResume = false
}
func (d *Device) mobileNeedsOff() bool { d.mu.Lock(); defer d.mu.Unlock(); return d.mobileStopPending }
func (d *Device) forgetMobile() {
	d.mu.Lock()
	defer d.mu.Unlock()
	d.forgetMobileLocked()
	d.mobileStopPending = true
}
func (d *Device) persistMobileOff() error {
	d.mu.Lock()
	defer d.mu.Unlock()
	d.forgetMobileLocked()
	d.mobileStopPending = false
	// Always write even on retry: an empty in-memory intent does not prove durable OFF.
	if e := d.save(); e != nil {
		d.mobileStopPending = true
		return e
	}
	return nil
}

// The app group contains only a read-only recipient ceiling and one explicit draft.
// A stale mirror can never grant a new recipient: submission intersects again.
func (d *Device) MobileMirror(path string) error {
	d.mu.Lock()
	defer d.mu.Unlock()
	d.mirror = path
	return d.writeMirror()
}
func (d *Device) writeMirror() error {
	if d.mirror == "" {
		return nil
	}
	s, e := d.mobileSnapshot()
	if e != nil {
		s = e.Error()
	}
	return atom(d.mirror, []byte(s))
}
func (d *Device) refreshMirror() {
	if e := d.writeMirror(); e != nil {
		fmt.Fprintln(os.Stderr, "无法更新分享扩展的收件资格：", e)
	}
}
