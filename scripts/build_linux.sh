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
pin=f6678ee55f3a028e384a9980b218376b89b58712
if [[ ${LEAF_COMMIT:-$pin} != "$pin" ]]; then
  echo "CI 的 Leaf 提交与 Linux 构建固定提交 $pin 不一致。" >&2
  exit 1
fi
# Leaf embeds source paths in component IDs. A random directory changes every rebuild.
mkdir -p build/linux
snapshot="$PWD/build/linux/leaf-$pin"
mkdir "$snapshot"
trap 'rm -rf -- "$snapshot"' EXIT
if ! GIT_NO_LAZY_FETCH=1 git -C "$leaf" archive "$pin" src LICENSE | tar -x -C "$snapshot"; then
  echo "请将 LEAF_DIR 指向包含 Leaf $pin 的本地 Git 仓库（见 docs/linux.md）。" >&2
  exit 1
fi

# Ubuntu 24.04 has no gtk4-layer-shell package. CI builds one static
# archive for all three packages; local Arch builds can use the system DSO.
layer=${GTK_LAYER_SHELL_DIR:-}
if [[ -n $layer ]]; then
  layer_build="$PWD/build/linux/gtk4-layer-shell"
  meson setup "$layer_build" "$layer" --default-library=static --buildtype=release \
    -Dintrospection=false -Dvapi=false -Dtests=true -Dsmoke-tests=false
  ninja -C "$layer_build" src/libgtk4-layer-shell.a
  layer_cflags="-I$layer/include"
  # GTK must resolve its wl_proxy calls to the shim in the main executable.
  layer_libs="$layer_build/src/libgtk4-layer-shell.a -Wl,--export-dynamic-symbol=wl_proxy_*"
elif [[ ${1:-} == --test ]]; then
  echo "覆盖层协议测试需要 GTK_LAYER_SHELL_DIR（见 docs/linux.md）。" >&2
  exit 1
else
  pkg-config --print-errors --exists 'gtk4-layer-shell-0 >= 1.3.0'
  layer_cflags=$(pkg-config --cflags gtk4-layer-shell-0)
  layer_libs=$(pkg-config --libs gtk4-layer-shell-0)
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
    $layer_cflags $layer_libs $(pkg-config --cflags --libs gtk4 wayland-client) -lm -o build/linux/copy_test
  timeout 15 build/linux/copy_test
  ninja -C "$layer_build" test/mock-server/mock-server
  # Leaf's views.h also references Xlib on dual-backend GTK builds.
  gtk=gtk4
  if pkg-config --exists gtk4-x11; then gtk=gtk4-x11; fi
  cc -Wall -Wextra -Werror -Wno-unused-parameter -Isrc -isystem "$snapshot/src" \
    -I"$layer/test/test-common" -I"$layer/test/integration-test-common" \
    tests/overlay_linux_test.c "$layer/test/integration-test-common/integration-test-common.c" \
    src/{panel_linux,canvas_linux,editor,crop}.c $layer_cflags $layer_libs \
    $(pkg-config --cflags --libs "$gtk" wayland-client) -lm -o build/linux/overlay_test
  for scenario in esc unplug closed invalidate; do
    echo "Overlay: $scenario"
    env -u WAYLAND_SOCKET -u DISPLAY GTKLS_BUILD_DIR="$layer_build" GDK_BACKEND=wayland \
      GTK_A11Y=none DBUS_SESSION_BUS_ADDRESS=disabled GSK_RENDERER=cairo SG_OVERLAY_TEST="$scenario" \
      timeout 75 python3 "$layer/test/run-integration-test.py" build/linux/overlay_test
  done
  nim c -r --path:"$snapshot/src" --nimcache:build/linux-test-cache \
    --out:build/screenshot_linux_test tests/screenshot_linux_test.nim
else
  sources+=(src/desktop_linux.c src/panel_linux.c)
  nim c -d:release -d:leafGtk4 --path:"$snapshot/src" --nimcache:build/linux-cache \
    --passC:"-I$PWD/build/linux $layer_cflags $(pkg-config --cflags wayland-client)" \
    --passL:"$layer_libs $(pkg-config --libs wayland-client) -lm" "${sources[@]/#/--compile:}" \
    --out:build/shiguang src/screenshot_linux.nim
  cp "$snapshot/LICENSE" build/linux/Leaf-LICENSE
  if [[ -z $layer ]]; then
    ldd build/shiguang | awk '/not found/ {missing=1}
      /libgtk4-layer-shell\.so/ {layer=NR}
      /libwayland-client\.so/ {client=NR} END {exit missing || !layer || layer >= client}' ||
      { echo "gtk4-layer-shell 必须先于 wayland-client 加载" >&2; exit 1; }
  fi
  printf '%s\n' "$pin" > build/linux/Leaf-COMMIT
fi
