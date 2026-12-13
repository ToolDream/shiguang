#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."

if (( $# > 1 )) || [[ $# == 1 && $1 != --test ]]; then
  echo "用法：$0 [--test]" >&2
  exit 2
fi
nim_version=$(nim --version | awk 'NR == 1 {print $4}')
if [[ ! $nim_version =~ ^[0-9]+\.[0-9]+\.[0-9]+$ ]] || ! printf '%s\n' 2.2.6 "$nim_version" | sort -VC; then
  echo "需要 Nim 2.2.6 或更高版本" >&2
  exit 1
fi
pkg-config --print-errors --exists 'wayland-client >= 1.20' pangocairo 'gtk4 >= 4.14' gtk4-wayland

# Read only committed sources, without switching or copying the user's working tree.
leaf=${LEAF_DIR:-../leaf}
pin=dda15b4de1a082fdeecf6ea3d120ed0d130b5613
# Leaf embeds source paths in component IDs. A random directory changes every rebuild.
mkdir -p build/linux
snapshot="$PWD/build/linux/leaf-$pin"
mkdir "$snapshot"
trap 'rm -rf -- "$snapshot"' EXIT
if ! GIT_NO_LAZY_FETCH=1 git -C "$leaf" archive "$pin" src | tar -x -C "$snapshot"; then
  echo "请将 LEAF_DIR 指向包含 Leaf $pin 的本地 Git 仓库（见 docs/linux.md）。" >&2
  exit 1
fi

protocol=src/wlr-screencopy-unstable-v1.xml
wayland-scanner client-header "$protocol" build/linux/screencopy.h
wayland-scanner private-code "$protocol" build/linux/screencopy.c
sources=(src/{crop,editor,canvas_linux,wayland_linux}.c build/linux/screencopy.c)
if [[ ${1:-} == --test ]]; then
  wayland-scanner server-header "$protocol" build/linux/screencopy-server.h
  cc -Wall -Wextra -Werror -Wno-unused-parameter -Isrc -Ibuild/linux \
    tests/screenshot_linux_test.c tests/wayland_frame_test.c "${sources[@]}" \
    $(pkg-config --cflags --libs pangocairo wayland-client wayland-server) -lm -o build/linux/canvas_test
  build/linux/canvas_test
  cc -Wall -Wextra -Werror -Isrc tests/panel_linux_test.c src/{panel_linux,editor,crop}.c \
    $(pkg-config --cflags --libs pangocairo) -lm -o build/linux/panel_test
  build/linux/panel_test
  cc -Wall -Wextra -Werror -Wno-unused-parameter -Isrc -Ibuild/linux \
    tests/copy_linux_test.c src/panel_linux.c "${sources[@]}" \
    $(pkg-config --cflags --libs gtk4 wayland-client) -lm -o build/linux/copy_test
  timeout 15 build/linux/copy_test
  nim c -r --path:"$snapshot/src" --nimcache:build/linux-test-cache \
    --out:build/screenshot_linux_test tests/screenshot_linux_test.nim
else
  sources+=(src/desktop_linux.c src/panel_linux.c)
  nim c -d:release -d:leafGtk4 --path:"$snapshot/src" --nimcache:build/linux-cache \
    --passC:"-I$PWD/build/linux $(pkg-config --cflags wayland-client)" \
    --passL:"$(pkg-config --libs wayland-client) -lm" "${sources[@]/#/--compile:}" \
    --out:build/shiguang src/screenshot_linux.nim
fi
