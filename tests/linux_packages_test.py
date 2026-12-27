"""Check the files users actually unpack, independently of the package writer."""
import hashlib
import json
import os
from pathlib import Path
import subprocess
from tempfile import TemporaryDirectory


def output(*cmd):
    return subprocess.check_output(cmd, text=True, timeout=30).strip()


def main():
    commit = output("git", "rev-parse", "HEAD")
    order = output("git", "rev-list", "--count", "--first-parent", "HEAD")
    ref = os.environ.get("GITHUB_REF", "")
    version = ref[11:] if ref.startswith("refs/tags/v") else f"0.r{order}.g{commit[:12]}"
    binary = Path("build/shiguang").read_bytes()
    leaf = "f6678ee55f3a028e384a9980b218376b89b58712"
    leaf_license = output("git", "-C", os.environ.get("LEAF_DIR", "../leaf"), "show",
                          f"{leaf}:LICENSE")
    for name in ("shiguang-linux-x64.tar.gz", "shiguang-omarchy-arch-x64.pkg.tar.zst",
                 "shiguang-ubuntu-debian-x64.deb"):
        package = Path("dist/linux") / name
        with TemporaryDirectory() as temp:
            root = Path(temp)
            if name.endswith(".deb"):
                output("dpkg-deb", "-x", package, temp)
                assert output("dpkg-deb", "-f", package, "Version") == version + "-1"
            else:
                output("tar", "-xf", package, "-C", temp)
                if name.endswith(".pkg.tar.zst"):
                    assert "pkgver = " + version + "-1" in (root / ".PKGINFO").read_text().splitlines()
            portable = name.endswith(".tar.gz")
            app = root / ("shiguang" if portable else "usr/bin/shiguang")
            info = (root if portable else root / "usr/share/shiguang") / "BUILD-MANIFEST.json"
            assert app.read_bytes() == binary and app.stat().st_mode & 0o777 == 0o755
            licenses = root if portable else root / "usr/share/licenses/shiguang"
            notice = (licenses / "LICENSE").read_text()
            assert leaf_license in notice
            assert "Sophie Winter" in notice and "Drew DeVault" in notice
            symbols = output("nm", "-D", "--defined-only", app).splitlines()
            exported = {line.split()[-1] for line in symbols}
            assert {"wl_proxy_marshal_flags", "wl_proxy_marshal_array_flags", "wl_proxy_destroy"} <= exported
            build = json.loads(info.read_bytes())
            assert build["repo"] == "ToolDream/shiguang" and build["order"] == int(order)
            assert build["version"] == version and build["commit"] == commit
            assert build["leaf"] == leaf
            assert build["sha256"] == hashlib.sha256(binary).hexdigest()
            print(name, version, commit, build["sha256"])


if __name__ == "__main__":
    main()
