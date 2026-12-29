package engine

import (
	"bytes"
	"crypto/rand"
	_ "embed"
	"encoding/hex"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"mime"
	"net"
	"net/http"
	"os"
	"path/filepath"
	"shiguang/sharing/relay"
	"strings"
	"sync"
	"time"
)

//go:embed panel.html
var page []byte

type Panel struct {
	Device                 *Device
	Run                    *Runtime
	URL                    string
	server                 *http.Server
	mu                     sync.Mutex
	paused, wanted, closed bool
	notice                 string
	gated, mobile          bool
	nativeDesktop          bool
}
type publicPeer struct {
	Pin, Address, Mode, Status string
	Keyed                      bool
}

type controlCommand struct {
	Action, ItemID string
	Peer           Peer
}

func PanelFor(d *Device) (*Panel, error) { return PanelForHost(d, false) }
func PanelForHost(d *Device, gated bool) (*Panel, error) {
	d.desktopHost = true
	return newPanel(d, gated, false, true)
}
func PanelForMobile(d *Device) (*Panel, error) { return newPanel(d, false, true, true) }
func NativeForHost(d *Device, gated bool) (*Panel, error) {
	d.desktopHost = true
	return newPanel(d, gated, false, false)
}
func NativeForMobile(d *Device) (*Panel, error) { return newPanel(d, false, true, false) }
func newPanel(d *Device, gated, mobile, withHTTP bool) (*Panel, error) {
	p := &Panel{mobile: mobile, paused: mobile, gated: gated, nativeDesktop: !mobile && !withHTTP,
		Device: d, Run: NewRuntime(d)}
	if mobile {
		var unclean bool
		p.wanted, unclean = d.mobileRecovery()
		if unclean {
			d.forgetMobile()
			p.notice = "上次没有安全恢复记录。网络已停止，请重试保存关闭后再按需开启。"
		}
	}
	if !withHTTP {
		return p, nil
	}
	l, e := net.Listen("tcp4", "127.0.0.1:0")
	if e != nil {
		return nil, e
	}
	var token [32]byte
	if _, e = rand.Read(token[:]); e != nil {
		l.Close()
		return nil, e
	}
	origin := "http://" + l.Addr().String()
	prefix := "/" + hex.EncodeToString(token[:]) + "/"
	p.URL = origin + prefix
	p.server = &http.Server{ReadTimeout: 8 * time.Second, WriteTimeout: 60 * time.Second, IdleTimeout: 20 * time.Second, MaxHeaderBytes: 8192}
	p.server.Handler = http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		h := w.Header()
		h.Set("Referrer-Policy", "no-referrer")
		h.Set("Cache-Control", "no-store")
		h.Set("X-Content-Type-Options", "nosniff")
		h.Set("Content-Security-Policy", "default-src 'none'; script-src 'self'; style-src 'unsafe-inline'; connect-src 'self'; frame-ancestors 'none'; base-uri 'none'; form-action 'none'")
		if r.Host != l.Addr().String() || !strings.HasPrefix(r.URL.Path, prefix) {
			http.NotFound(w, r)
			return
		}
		path := strings.TrimPrefix(r.URL.Path, prefix)
		if r.Method == "GET" {
			switch path {
			case "":
				h.Set("Content-Type", "text/html; charset=utf-8")
				w.Write(page)
				return
			case "panel.js":
				h.Set("Content-Type", "text/javascript; charset=utf-8")
				w.Write(js)
				return
			case "state":
				h.Set("Content-Type", "application/json")
				json.NewEncoder(w).Encode(p.state())
				return
			}
			if strings.HasPrefix(path, "download/") {
				id := strings.TrimPrefix(path, "download/")
				f, e := d.Export(id)
				if e != nil {
					http.NotFound(w, r)
					return
				}
				file, e := os.Open(f)
				if e != nil {
					http.NotFound(w, r)
					return
				}
				defer file.Close()
				h.Set("Content-Security-Policy", "sandbox; default-src 'none'")
				h.Set("Content-Type", "application/octet-stream")
				h.Set("Content-Disposition", mime.FormatMediaType("attachment", map[string]string{"filename": filepath.Base(f)}))
				rc := http.NewResponseController(w)
				if st, e := file.Stat(); e == nil {
					h.Set("Content-Length", fmt.Sprint(st.Size()))
				}
				buf := make([]byte, 64<<10)
				for {
					n, e := file.Read(buf)
					if n > 0 {
						rc.SetWriteDeadline(time.Now().Add(60 * time.Second))
						if _, err := w.Write(buf[:n]); err != nil {
							return
						}
					}
					if e != nil {
						break
					}
				}
				return
			}
		}
		if path != "control" || r.Method != "POST" || r.Header.Get("Origin") != origin || r.Header.Get("Content-Type") != "application/json" {
			http.Error(w, "禁止访问", 403)
			return
		}
		var cmd controlCommand
		r.Body = http.MaxBytesReader(w, r.Body, 2048)
		dec := json.NewDecoder(r.Body)
		dec.DisallowUnknownFields()
		if e := dec.Decode(&cmd); e != nil {
			http.Error(w, "请求无效", 400)
			return
		}
		permit, code, err := p.applyControl(cmd)
		if err != nil {
			http.Error(w, err.Error(), code)
			return
		}
		if permit != "" {
			w.Header().Set("Content-Type", "text/plain")
			io.WriteString(w, permit)
			return
		}
		w.WriteHeader(200)
	})
	go p.server.Serve(l)
	return p, nil
}

func (p *Panel) applyControl(cmd controlCommand) (string, int, error) {
	d := p.Device
	p.mu.Lock()
	defer p.mu.Unlock()
	if p.closed || p.paused {
		return "", 409, errors.New("应用不在前台")
	}
	var err error
	switch cmd.Action {
	case "on":
		if p.mobile && d.mobileNeedsOff() {
			err = errRetryMobileOff
			break
		}
		if p.mobile {
			err = p.startMobile(false)
		} else {
			if !p.gated {
				err = p.Run.Start()
			}
			p.notice = ""
			p.wanted = err == nil
		}
	case "off":
		p.wanted = false
		// Revoke imports before waiting for network shutdown or storage.
		if p.mobile {
			d.forgetMobile()
		}
		p.Run.Stop()
		if p.mobile {
			if e := d.persistMobileOff(); e != nil {
				err = p.uncertain(e)
			} else {
				p.notice = ""
			}
		}
	case "permit":
		var permit string
		permit, err = relay.Admission(cmd.Peer.Key)
		if err == nil {
			return permit, 200, nil
		}
	case "approve":
		err = d.Approve(cmd.Peer)
	case "cancelDelivery":
		err = d.cancelDelivery(cmd.ItemID, cmd.Peer.Pin)
		if err == nil {
			p.notice = "已停止向该设备继续投递；若对方已经接收，文件不会被撤回。"
		}
	case "pauseDelivery", "resumeDelivery", "retryDelivery":
		if !p.nativeDesktop {
			err = denied
			break
		}
		if cmd.Action == "retryDelivery" {
			err = p.Run.retryDelivery(cmd.ItemID, cmd.Peer.Pin)
		} else {
			err = d.pauseDelivery(cmd.ItemID, cmd.Peer.Pin, cmd.Action == "pauseDelivery")
		}
	case "revoke":
		err = d.Revoke(cmd.Peer.Pin)
	default:
		err = errors.New("未知操作")
	}
	if err != nil {
		return "", 400, err
	}
	return "", 200, nil
}

func (p *Panel) StateJSON() ([]byte, error) {
	return json.Marshal(p.state())
}

func (p *Panel) ControlJSON(raw string) string {
	type reply struct {
		OK     bool   `json:"ok"`
		Permit string `json:"permit,omitempty"`
		Error  string `json:"error,omitempty"`
	}
	encode := func(r reply) string {
		b, _ := json.Marshal(r)
		return string(b)
	}
	if len(raw) > 2048 {
		return encode(reply{Error: "请求无效"})
	}
	var cmd controlCommand
	dec := json.NewDecoder(strings.NewReader(raw))
	dec.DisallowUnknownFields()
	if e := dec.Decode(&cmd); e != nil {
		return encode(reply{Error: "请求无效"})
	}
	var trailing any
	if e := dec.Decode(&trailing); e != io.EOF {
		return encode(reply{Error: "请求无效"})
	}
	permit, _, err := p.applyControl(cmd)
	if err != nil {
		return encode(reply{Error: err.Error()})
	}
	return encode(reply{OK: true, Permit: permit})
}

//go:embed panel.js
var js []byte

func (p *Panel) state() any {
	d, r := p.Device, p.Run
	r.mu.Lock()
	d.mu.Lock()
	peers := []publicPeer{}
	for _, v := range d.cfg.Peers {
		status := d.failures[v.Pin].message
		if v.audience() == "" {
			status = "等待首次双端同步；在此之前不向此设备发送文件。 " + status
		} else if d.synced[v.Pin].IsZero() {
			status = "已确认当前配置，可离线补收。 " + status
		}
		if n := d.remaining[v.Pin]; n[0]+n[1] > 0 {
			status += fmt.Sprintf(" 容量不足：待收 %d，待对端收 %d", n[0], n[1])
		}
		if last := d.synced[v.Pin]; !last.IsZero() {
			status = "上次同步 " + last.Format("15:04:05") + " " + status
		}
		if d.transfers[v.Pin] > 0 {
			status = "正在传输 · " + status
		} else if v.audience() != "" {
			for _, it := range d.entries {
				if it.Ref != nil && has(it.Audience, v.audience()) {
					status = "有待投递路径，等待双方在线 · " + status
					break
				}
			}
		}
		peers = append(peers, publicPeer{v.Pin, v.Address, v.Mode, status, v.Key != ""})
	}
	event := ""
	if d.eventRevision == d.revision {
		event = d.eventMessage
	}
	discovery := r.discoveryError
	d.mu.Unlock()
	r.mu.Unlock()
	p.mu.Lock()
	pending := p.mobile && d.mobileNeedsOff()
	on := d.Active()
	msg := strings.TrimSpace(p.notice + " " + event)
	if p.gated && p.wanted && !on {
		msg = "等待桌面记录剪贴板基线… " + msg
	}
	p.mu.Unlock()
	return map[string]any{"Outgoing": d.outgoing(), "StopPending": pending, "Pin": d.Pin, "On": on, "Addresses": localAddresses(), "Peers": peers, "Found": r.Found(), "Items": d.items(false), "Out": len(d.items(true)), "Warning": discovery, "Notice": msg}
}
func (p *Panel) Report(e error) {
	t, _ := p.Device.Ticket()
	p.ReportEvent(t, e)
}
func (p *Panel) ReportEvent(t EventTicket, e error) {
	d := p.Device
	d.mu.Lock()
	defer d.mu.Unlock()
	if !d.on || d.epoch != t.run {
		return
	}
	if t.revision != d.revision {
		if _, check := d.recipients(t); check != nil {
			return
		}
	}
	d.eventMessage = "已加入发送队列"
	if e != nil {
		d.eventMessage = e.Error()
	}
	d.eventRevision = d.revision
}

// Caller holds p.mu; no mobile transition starts networking from uncertain storage.
func (p *Panel) uncertain(cause error) error {
	d := p.Device
	d.mu.Lock()
	d.forgetMobileLocked()
	d.mobileStopPending = true
	d.refreshMirror() // best effort feedback for the extension, never the authority for recovery
	d.mu.Unlock()
	p.wanted = false
	err := fmt.Errorf("网络已停止，尚未确认持久关闭。请检查存储后再次关闭（重试保存关闭）：%w", cause)
	p.notice = err.Error()
	return err
}
func (p *Panel) startMobile(restore bool) error {
	if p.Run.Running() {
		return nil
	}
	if e := p.Device.mobileBegin(restore); e != nil {
		return p.uncertain(e)
	}
	if e := p.Run.Start(); e != nil {
		p.wanted = false
		if persist := p.Device.persistMobileOff(); persist != nil {
			return p.uncertain(persist)
		}
		p.notice = e.Error()
		return e
	}
	p.notice = ""
	p.wanted = true
	return nil
}
func (p *Panel) park() {
	active := p.Run.Running()
	p.Run.Stop()
	if p.mobile && active && p.wanted {
		if e := p.Device.mobileCheckpoint(); e != nil {
			p.uncertain(e)
		}
	}
}
func (p *Panel) Suspend() { p.mu.Lock(); defer p.mu.Unlock(); p.paused = true; p.park() }
func (p *Panel) Resume() {
	p.mu.Lock()
	defer p.mu.Unlock()
	p.paused = false
	if p.wanted && !p.closed && !p.gated {
		if p.mobile {
			p.startMobile(true)
		} else if e := p.Run.Start(); e != nil {
			p.notice = e.Error()
		}
	}
}
func (p *Panel) Close() {
	p.mu.Lock()
	p.closed = true
	p.park()
	p.wanted = false
	p.mu.Unlock()
	if p.server != nil {
		p.server.Close()
	}
}

func (d *Device) PNGAt(t EventTicket, b []byte) error {
	return d.outStream(t, "拾光截图.png", bytes.NewReader(b), int64(len(b)), nil)
}

func (p *Panel) NeedsBaseline() bool {
	p.mu.Lock()
	defer p.mu.Unlock()
	return p.gated && p.wanted && !p.closed && !p.paused && !p.Run.Running()
}
func (p *Panel) ActivateAfterBaseline() bool {
	p.mu.Lock()
	defer p.mu.Unlock()
	if !p.gated || !p.wanted || p.closed || p.paused || p.Run.Running() {
		return false
	}
	if e := p.Run.Start(); e != nil {
		p.notice = e.Error()
		p.wanted = false
		return false
	}
	p.notice = ""
	return true
}
