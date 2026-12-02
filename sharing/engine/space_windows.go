package engine

import (
	"fmt"
	"math"
	"os"
	"syscall"
	"unsafe"
)

var diskFree = syscall.NewLazyDLL("kernel32.dll").NewProc("GetDiskFreeSpaceExW")

func freeBytes(path string) (int64, error) {
	p, e := syscall.UTF16PtrFromString(path)
	if e != nil {
		return 0, e
	}
	var n uint64
	ok, _, err := diskFree.Call(uintptr(unsafe.Pointer(p)), uintptr(unsafe.Pointer(&n)), 0, 0)
	if ok == 0 {
		return 0, err
	}
	return int64(min(n, uint64(math.MaxInt64))), nil
}

func directoryID(r *os.Root) (string, error) {
	f, e := r.Open(".")
	if e != nil {
		return "", e
	}
	defer f.Close()
	var i syscall.ByHandleFileInformation
	if e = syscall.GetFileInformationByHandle(syscall.Handle(f.Fd()), &i); e != nil {
		return "", e
	}
	return fmt.Sprintf("%x:%x:%x", i.VolumeSerialNumber, i.FileIndexHigh, i.FileIndexLow), nil
}
func openRegular(root *os.Root, name string) (*os.File, error) { return root.Open(name) }

func privateFile(f *os.File, _ os.FileInfo) bool {
	var i syscall.ByHandleFileInformation
	return syscall.GetFileInformationByHandle(syscall.Handle(f.Fd()), &i) == nil && i.NumberOfLinks == 1
}
