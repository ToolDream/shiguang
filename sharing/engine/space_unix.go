//go:build !windows

package engine

import (
	"fmt"
	"math"
	"os"
	"syscall"
)

func freeBytes(path string) (int64, error) {
	var st syscall.Statfs_t
	if e := syscall.Statfs(path, &st); e != nil {
		return 0, e
	}
	b, n := uint64(st.Bsize), uint64(st.Bavail)
	if int64(n) < 0 {
		return 0, nil
	} // some filesystems report a negative unprivileged allowance
	if b == 0 || int64(b) < 0 {
		return 0, errSpace
	}
	if n > math.MaxInt64/b {
		return math.MaxInt64, nil
	}
	return int64(n * b), nil
}

func directoryID(r *os.Root) (string, error) {
	st, e := r.Stat(".")
	if e != nil {
		return "", e
	}
	s := st.Sys().(*syscall.Stat_t)
	return fmt.Sprintf("%x:%x", s.Dev, s.Ino), nil
}

// A path may turn into a FIFO or symlink between lstat and open.
func openRegular(root *os.Root, name string) (*os.File, error) {
	return root.OpenFile(name, os.O_RDONLY|syscall.O_NONBLOCK|syscall.O_NOFOLLOW, 0)
}

// A hard link to an independently mutable file is not private inbox evidence.
func privateFile(_ *os.File, st os.FileInfo) bool { return st.Sys().(*syscall.Stat_t).Nlink == 1 }
