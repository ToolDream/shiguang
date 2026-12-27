"""Package the one Ubuntu-built executable; verify the actual archive payloads."""
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile
from xml.etree import ElementTree

from linux_assets import DEV_TAG, manifest, names, version
from update_release import REPO, SHA, digest, require

ARCH_DEPS = ("glibc>=2.35", "gtk4>=4.14", "glib2", "cairo", "pango", "gdk-pixbuf2",
             "graphene", "libx11", "wayland>=1.20")
DEB_DEPS = ("libc6 (>= 2.35)", "libgtk-4-1 (>= 4.14)", "libglib2.0-0t64", "libcairo2",
            "libpango-1.0-0", "libpangocairo-1.0-0", "libgdk-pixbuf-2.0-0",
            "libgraphene-1.0-0", "libx11-6", "libwayland-client0 (>= 1.20)")


def run(*cmd):
    return subprocess.check_output(cmd, text=True, timeout=60).strip()


def check_elf(path):
    head = path.read_bytes()[:20]
    require(path.stat().st_mode & 0o777 == 0o755 and head[:6] == b"\x7fELF\x02\x01" and
            head[18:20] == b"\x3e\x00", "expected an executable Linux x86_64 ELF")
    libs = subprocess.check_output(["ldd", "-r", path], text=True, stderr=subprocess.STDOUT, timeout=30)
    print(libs)
    require("not found" not in libs and "undefined symbol" not in libs and
            "libgtk-4.so.1" in libs and "libwayland-client.so.0" in libs,
            "unresolved Linux libraries or symbols")
    require("libgtk4-layer-shell.so" not in libs, "release packages need a static gtk4-layer-shell")


def licenses():
    layer = Path(os.environ["GTK_LAYER_SHELL_DIR"])
    protocols = Path(run("pkg-config", "--variable=pkgdatadir", "wayland-protocols"))
    # The static shim incorporates libwayland code and generated protocol bindings.
    wayland = Path("/usr/share/doc/libwayland-client0/copyright")
    if not wayland.exists():
        wayland = Path("/usr/share/licenses/wayland/COPYING")
    notices = [Path("LICENSE").read_text(), Path("build/linux/Leaf-LICENSE").read_text(),
               (layer / "LICENSE").read_text(), wayland.read_text()]
    for xml in (layer / "protocol/wlr-layer-shell-unstable-v1.xml",
                protocols / "stable/xdg-shell/xdg-shell.xml",
                protocols / "staging/ext-session-lock/ext-session-lock-v1.xml",
                Path("src/wlr-screencopy-unstable-v1.xml")):
        notices.append(ElementTree.parse(xml).findtext("copyright").strip())
    return "\n\n".join(notices) + "\n"


def pack(root, binary, commit, tag, order, epoch, run_id):
    v = version(commit, tag, order)
    leaf = Path("build/linux/Leaf-COMMIT").read_text().strip()
    require(re.fullmatch(SHA, leaf) and leaf == os.environ.get("LEAF_COMMIT", leaf),
            "invalid Linux Leaf build identity")
    portable, arch, deb = (root / n for n in names(commit, tag, order))
    root.mkdir(parents=True, exist_ok=True)
    require(not any(root.iterdir()), "Linux output directory must be empty")
    os.environ.update(SOURCE_DATE_EPOCH=epoch, LC_ALL="C")
    check_elf(binary)
    with tempfile.TemporaryDirectory() as temp:
        stage = Path(temp)
        exe = stage / "usr/bin/shiguang"
        license_file = stage / "usr/share/licenses/shiguang/LICENSE"
        exe.parent.mkdir(parents=True)
        license_file.parent.mkdir(parents=True)
        shutil.copy(binary, exe)
        license_file.write_text(licenses(), encoding="utf-8")
        identity = stage / "usr/share/shiguang/BUILD-MANIFEST.json"
        identity.parent.mkdir()
        identity.write_text(json.dumps(dict(repo=REPO, commit=commit, leaf=leaf, version=v, tag=tag,
                                             order=order, sha256=digest(binary.read_bytes())),
                                       sort_keys=True) + "\n")
        tar = ["tar", "--sort=name", "--owner=0", "--group=0", "--numeric-owner", f"--mtime=@{epoch}"]
        run(*tar, "-czf", portable, "-C", exe.parent, "shiguang", "-C", license_file.parent, "LICENSE",
            "-C", identity.parent, identity.name)
        info = ["pkgname = shiguang", "pkgbase = shiguang", f"pkgver = {v}-1",
                "pkgdesc = Shiguang region screenshot for Hyprland", "arch = x86_64",
                "license = MIT", f"builddate = {epoch}", "packager = ToolDream",
                f"size = {sum(p.stat().st_size for p in (exe, license_file, identity))}",
                *("depend = " + dep for dep in ARCH_DEPS)]
        (stage / ".PKGINFO").write_text("\n".join(info) + "\n")
        run(*tar, "--zstd", "-cf", arch, "-C", stage, ".PKGINFO", "usr")
        (stage / ".PKGINFO").unlink()
        control = stage / "DEBIAN/control"
        control.parent.mkdir()
        control.write_text(f"Package: shiguang\nVersion: {v}-1\nArchitecture: amd64\n"
                           "Maintainer: ToolDream <noreply@users.noreply.github.com>\n"
                           f"Depends: {', '.join(DEB_DEPS)}\n"
                           "Description: Shiguang region screenshot for Hyprland\n")
        run("dpkg-deb", "--root-owner-group", "--build", stage, deb)
        for field, value in (("Package", "shiguang"), ("Version", v + "-1"),
                             ("Architecture", "amd64"), ("Depends", ", ".join(DEB_DEPS))):
            require(run("dpkg-deb", "-f", deb, field) == value, f"bad Debian {field}")
        for i, package in enumerate((portable, arch, deb)):
            dest = stage / str(i)
            dest.mkdir()
            if package == deb:
                run("dpkg-deb", "-x", package, dest)
            else:
                run("tar", "-xf", package, "-C", dest)
            if package == arch:
                require((dest / ".PKGINFO").read_text().splitlines() == info, "bad Arch metadata")
            app = dest / ("shiguang" if package == portable else "usr/bin/shiguang")
            require(not app.is_symlink() and app.stat().st_mode & 0o777 == 0o755 and
                    app.read_bytes() == binary.read_bytes(), f"wrong executable: {package}")
            print("verified", package)
    manifest(root, commit, tag, order, run_id)


if __name__ == "__main__":
    ref = os.environ.get("GITHUB_REF", "")
    pack(Path("dist/linux"), Path("build/shiguang"), run("git", "rev-parse", "HEAD"),
         ref[10:] if ref.startswith("refs/tags/") else DEV_TAG,
         int(run("git", "rev-list", "--count", "--first-parent", "HEAD")),
         run("git", "show", "-s", "--format=%ct"), os.environ["GITHUB_RUN_ID"])
