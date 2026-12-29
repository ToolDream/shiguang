// Package main is the C ABI linked into the four application hosts.
package main

/*
#include <stdlib.h>
*/
import "C"
import (
	"errors"
	"fmt"
	"math"
	"os"
	"path/filepath"
	"runtime"
	"shiguang/sharing/engine"
	"sync"
	"unsafe"
)

var host struct {
	sync.Mutex
	p *engine.Panel

	wg sync.WaitGroup
}

//export SGPanel
func SGPanel(root *C.char) *C.char { return openPanel(root, false, true) }

//export SGMobilePanel
func SGMobilePanel(root *C.char) *C.char { return openPanel(root, true, true) }

//export SGNative
func SGNative(root *C.char) C.int {
	if openHost(root, false, false) {
		return 1
	}
	return 0
}

//export SGMobileNative
func SGMobileNative(root *C.char) C.int {
	if openHost(root, true, false) {
		return 1
	}
	return 0
}

//export SGState
func SGState() *C.char {
	p, done := pinPanel()
	defer done()
	if p == nil {
		return nil
	}
	b, e := p.StateJSON()
	if e != nil {
		return nil
	}
	return C.CString(string(b))
}

//export SGControl
func SGControl(req *C.char) *C.char {
	p, done := pinPanel()
	defer done()
	if p == nil {
		return C.CString(`{"ok":false,"error":"共享未打开"}`)
	}
	if req == nil {
		return C.CString(`{"ok":false,"error":"请求无效"}`)
	}
	return C.CString(p.ControlJSON(C.GoString(req)))
}

func openHost(root *C.char, mobile, withHTTP bool) bool {
	host.Lock()
	defer host.Unlock()
	if host.p == nil {
		dir := C.GoString(root)
		if dir == "" {
			b, e := os.UserConfigDir()
			if e != nil {
				return false
			}
			if runtime.GOOS == "windows" {
				b = os.Getenv("LOCALAPPDATA")
				if !filepath.IsAbs(b) {
					return false
				}
			}
			dir = filepath.Join(b, "Shiguang", "Sharing")
		}
		d, e := engine.Open(dir)
		if e != nil {
			fmt.Fprintln(os.Stderr, "打开共享存储失败：", e)
			return false
		}
		var p *engine.Panel
		switch {
		case mobile && withHTTP:
			p, e = engine.PanelForMobile(d)
		case mobile && !withHTTP:
			p, e = engine.NativeForMobile(d)
		case !mobile && withHTTP:
			p, e = engine.PanelForHost(d, runtime.GOOS == "darwin" || runtime.GOOS == "windows")
		default:
			p, e = engine.NativeForHost(d, runtime.GOOS == "darwin" || runtime.GOOS == "windows")
		}
		if e != nil {
			return false
		}
		host.p = p
	}
	return true
}

func openPanel(root *C.char, mobile, withHTTP bool) *C.char {
	if !openHost(root, mobile, withHTTP) {
		return nil
	}
	host.Lock()
	defer host.Unlock()
	if host.p == nil || host.p.URL == "" {
		return nil
	}
	return C.CString(host.p.URL)
}

//export SGMobileCapture
func SGMobileCapture() *C.char {
	host.Lock()
	defer host.Unlock()
	if host.p == nil {
		return C.CString("共享未打开")
	}
	s, e := host.p.Device.MobileCapture()
	if e != nil {
		s = e.Error()
	}
	return C.CString(s)
}

//export SGMobileChoose
func SGMobileChoose(frozen, selection *C.char) *C.char {
	p, done := pinPanel()
	defer done()
	if p == nil || frozen == nil || selection == nil {
		return C.CString("共享未打开")
	}
	s, e := p.Device.MobileChoose(C.GoString(frozen), C.GoString(selection))
	if e != nil {
		s = e.Error()
	}
	return C.CString(s)
}

// pinPanel lets suspend/revoke interrupt a long disk copy. Close waits for these
// calls before another Open can clean this root's unpublished stages.
func pinPanel() (*engine.Panel, func()) {
	host.Lock()
	defer host.Unlock()
	if host.p == nil {
		return nil, func() {}
	}
	host.wg.Add(1)
	return host.p, host.wg.Done
}

//export SGMobileSubmitFD
func SGMobileSubmitFD(snapshot, name *C.char, fd C.int) *C.char {
	if fd < 0 {
		return C.CString("没有文件读取授权")
	}
	f := os.NewFile(uintptr(fd), "mobile-import")
	if f == nil {
		return C.CString("无效文件描述符")
	}
	defer f.Close()
	p, done := pinPanel()
	defer done()
	if p == nil {
		return C.CString("共享未打开")
	}
	if e := p.Device.MobileFile(C.GoString(snapshot), C.GoString(name), f); e != nil {
		return C.CString(e.Error())
	}
	return nil
}

//export SGMobileMirror
func SGMobileMirror(path *C.char) *C.char {
	host.Lock()
	defer host.Unlock()
	if host.p == nil {
		return C.CString("共享未打开")
	}
	if e := host.p.Device.MobileMirror(C.GoString(path)); e != nil {
		return C.CString(e.Error())
	}
	return nil
}

//export SGFree
func SGFree(p unsafe.Pointer) { C.free(p) }

//export SGActive
func SGActive() C.int {
	host.Lock()
	defer host.Unlock()
	if host.p != nil && host.p.Device.Active() {
		return 1
	}
	return 0
}

//export SGNeedsBaseline
func SGNeedsBaseline() C.int {
	host.Lock()
	defer host.Unlock()
	if host.p != nil && host.p.NeedsBaseline() {
		return 1
	}
	return 0
}

//export SGActivateAfterBaseline
func SGActivateAfterBaseline() C.int {
	host.Lock()
	defer host.Unlock()
	if host.p != nil && host.p.ActivateAfterBaseline() {
		return 1
	}
	return 0
}

//export SGClipboardWarning
func SGClipboardWarning() {
	host.Lock()
	defer host.Unlock()
	if host.p != nil {
		host.p.Report(errors.New("剪贴板被占用、被替换，或源文件不可读；如有缺少的文件，请重新复制"))
	}
}

//export SGFile
func SGFile(path *C.char) {
	host.Lock()
	defer host.Unlock()
	if host.p == nil {
		return
	}
	t, ok := host.p.Device.Ticket()
	if !ok {
		return
	}
	if e := t.Eligible(); e != nil {
		host.p.ReportEvent(t, e)
		return
	}
	host.p.ReportEvent(t, host.p.Device.FileAt(t, C.GoString(path)))
}

//export SGPNG
func SGPNG(data unsafe.Pointer, n C.size_t) {
	p, done := pinPanel()
	defer done()
	if p == nil {
		return
	}
	t, ok := p.Device.Ticket()
	if !ok {
		return
	}
	if data == nil || n == 0 || uint64(n) > math.MaxInt {
		p.ReportEvent(t, errors.New("截图长度无效"))
		return
	}
	// The encoder owns the buffer until return. Never queue or clone its contents.
	p.ReportEvent(t, p.Device.PNGAt(t, unsafe.Slice((*byte)(data), int(n))))
}

//export SGExport
func SGExport(id *C.char) *C.char {
	host.Lock()
	defer host.Unlock()
	if host.p == nil {
		return nil
	}
	p, e := host.p.Device.Export(C.GoString(id))
	if e != nil {
		return nil
	}
	return C.CString(p)
}

//export SGInboxPreview
func SGInboxPreview(id *C.char, size *C.size_t) unsafe.Pointer {
	if size == nil || id == nil {
		return nil
	}
	*size = 0
	p, done := pinPanel()
	defer done()
	if p == nil || runtime.GOOS != "windows" {
		return nil
	}
	data, err := p.Device.ReceiptPreview(C.GoString(id))
	if err != nil {
		return nil
	}
	*size = C.size_t(len(data))
	return C.CBytes(data)
}

//export SGSuspend
func SGSuspend() {
	host.Lock()
	defer host.Unlock()
	if host.p != nil {
		host.p.Suspend()
	}
}

//export SGResume
func SGResume() {
	host.Lock()
	defer host.Unlock()
	if host.p != nil {
		host.p.Resume()
	}
}

//export SGClose
func SGClose() {
	host.Lock()
	defer host.Unlock()
	if host.p != nil {
		host.p.Close()

		host.wg.Wait()
		host.p = nil
	}
}
func main() {}
