#!/usr/bin/env bash
set -euo pipefail
repo=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
d=$(mktemp -d)
trap 'rm -rf -- "$d"' EXIT
git init --quiet -b main "$d/full"
cd "$d/full"
git -c user.name=test -c user.email=test@example.invalid commit --quiet --allow-empty -m root
root=$(git rev-parse HEAD)
git branch side
git -c user.name=test -c user.email=test@example.invalid commit --quiet --allow-empty -m second
second=$(git rev-parse HEAD)
git checkout -q side
git -c user.name=test -c user.email=test@example.invalid commit --quiet --allow-empty -m side
side=$(git rev-parse HEAD)
git checkout -q main
git -c user.name=test -c user.email=test@example.invalid merge --quiet --no-ff side -m merge
git update-ref refs/remotes/origin/main HEAD

order() { bash "$repo/scripts/update_source_order.sh" "$1"; }
test "$(order "$root")" = 1
test "$(order "$second")" = 2
test "$(order "$(git rev-parse HEAD)")" = 3
if order "$side"; then echo "side-chain candidate was accepted"; exit 1; fi
git clone --quiet --depth=1 "file://$d/full" "$d/shallow"
cd "$d/shallow"
if order "$(git rev-parse HEAD)"; then echo "shallow candidate was accepted"; exit 1; fi
echo "first-parent order fixture passed"

if [ "$#" -ne 1 ]; then
  exit 0
fi
client=$(realpath "$1")
cd "$d"
mkdir pkg
printf 'fixture app' >pkg/shiguang.exe
printf 'fixture helper' >pkg/shiguang-updater.exe
printf 'fixture library' >pkg/runtime.dll
(cd pkg && sha256sum shiguang.exe shiguang-updater.exe runtime.dll >SHA256SUMS.txt)

# Ephemeral test-only signing key, never provisioned in this repository or CI.
openssl genpkey -algorithm EC -pkeyopt ec_paramgen_curve:prime256v1 -out "$d/fixture.pem"
public=$(openssl pkey -in "$d/fixture.pem" -pubout -outform DER | tail -c 64 | xxd -p -c 128)
commit=0123456789abcdef0123456789abcdef01234567
export GITHUB_RUN_ID=123 PYTHONDONTWRITEBYTECODE=1
export RUN_URL="https://github.com/ToolDream/shiguang/actions/runs/$GITHUB_RUN_ID"
python3 - "$public" "$commit" "$RUN_URL" <<'PY' >pkg/BUILD-MANIFEST.json
import hashlib
import json
from pathlib import Path
import sys
files = [dict(name=p.name, size=p.stat().st_size, sha256=hashlib.sha256(p.read_bytes()).hexdigest())
         for p in sorted(Path("pkg").iterdir()) if p.name != "BUILD-MANIFEST.json"]
print(json.dumps(dict(repo="ToolDream/shiguang", commit=sys.argv[2], run=sys.argv[3], ref="refs/heads/main",
    ref_object=sys.argv[2], target="x86_64-w64-mingw32", update_order="42",
    update_tag="dev-" + sys.argv[2][:12], update_public_key=sys.argv[1], files=files)))
PY
producer="$repo/scripts/update_release.py"
python3 "$producer" pack pkg initial.zip
python3 "$producer" inspect initial.zip
mkdir final
args=(sign initial.zip final/shiguang-windows-x64.zip dev ToolDream/shiguang "dev-${commit:0:12}" "$commit" 42)
if SG_UPDATE_PUBLIC_KEY= SG_UPDATE_SIGNING_KEY= python3 "$producer" "${args[@]}"; then
  echo "missing signing configuration was accepted"; exit 1
fi
if SG_UPDATE_PUBLIC_KEY="$public" SG_UPDATE_SIGNING_KEY="$(cat "$d/fixture.pem")" \
    python3 "$producer" "${args[@]:0:7}" 43; then
  echo "mismatched order was signed"; exit 1
fi
mkdir linux
python3 - "$repo/scripts" "$commit" <<'PY'
from pathlib import Path
import sys
sys.path.insert(0, sys.argv[1])
from linux_assets import manifest, names
root = Path("linux")
for name in names(sys.argv[2], "dev-latest", 42):
    (root / name).write_bytes(name.encode())
manifest(root, sys.argv[2], "dev-latest", 42, "123")
PY
LINUX_MANIFEST_SHA256=$(sha256sum linux/linux.sha256 | cut -d ' ' -f1)
export LINUX_MANIFEST_SHA256
SG_UPDATE_PUBLIC_KEY="$public" SG_UPDATE_SIGNING_KEY="$(cat "$d/fixture.pem")" \
  python3 "$producer" "${args[@]}" --linux-dir linux > note
python3 - "$repo/scripts" "$public" <<'PY'
from pathlib import Path
import sys
sys.path.insert(0, sys.argv[1])
from linux_assets import attach
from update_release import record
build = record(sys.argv[2], Path("note").read_text().strip(), "dev-latest")
note = Path("final/linux-note").read_text()
attach(build, note, sys.argv[2])
assert len(build["linux"]) == 3
try:
    attach(build, note[:-5] + ("1" if note[-5] == "0" else "0") + " -->", sys.argv[2])
except ValueError:
    pass
else:
    raise AssertionError("bad Linux signature accepted")
PY
(cd final && sha256sum shiguang-windows-x64.zip >shiguang-windows-x64.zip.sha256)
GH_REPO=ToolDream/shiguang MODE=commit COMMIT="$commit" SG_UPDATE_PUBLIC_KEY="$public" \
  SG_FINAL_UPDATE_NOTE="$d/note" SG_FINAL_UPDATE_TAG=dev-latest bash "$repo/scripts/verify_dist.sh" final
if SG_UPDATE_PUBLIC_KEY="$public" python3 "$producer" verify initial.zip note dev-latest; then
  echo "mixed unsigned ZIP and signed metadata accepted"; exit 1
fi
if SG_UPDATE_PUBLIC_KEY="$public" python3 "$producer" verify final/shiguang-windows-x64.zip note v1.2.3; then
  echo "test record incorrectly authorized formal tag"; exit 1
fi
# A second real signed release changes the helper and adds a previously unowned DLL.
next=fedcba9876543210fedcba9876543210fedcba98
printf 'next app' >pkg/shiguang.exe
printf 'next helper' >pkg/shiguang-updater.exe
printf 'new library' >pkg/new.dll
(cd pkg && sha256sum *.exe *.dll >SHA256SUMS.txt)
python3 - "$next" <<'GEN'
import hashlib
import json
from pathlib import Path
import sys
path = Path("pkg/BUILD-MANIFEST.json")
build = json.loads(path.read_bytes())
build.update(commit=sys.argv[1], ref_object=sys.argv[1], update_order="43", update_tag="dev-" + sys.argv[1][:12],
             files=[dict(name=f.name, size=f.stat().st_size, sha256=hashlib.sha256(f.read_bytes()).hexdigest())
                    for f in sorted(path.parent.iterdir()) if f != path])
path.write_text(json.dumps(build, indent=2) + "\n")
GEN
python3 "$producer" pack pkg raw-next.zip
SG_UPDATE_PUBLIC_KEY="$public" SG_UPDATE_SIGNING_KEY="$(cat "$d/fixture.pem")" \
  python3 "$producer" sign raw-next.zip next.zip dev ToolDream/shiguang "dev-${next:0:12}" "$next" 43 > next-note
"$client" "$public" note final/shiguang-windows-x64.zip "$d/stage" next-note next.zip
