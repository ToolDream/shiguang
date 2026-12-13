"""Linux build handoff and release records, independent of the Windows updater format."""
import base64
import json
import re

from update_release import DEV_TAG, REPO, SEMVER, SHA, ZIP_LIMIT, check_signature, digest, require

LINUX = "<!-- shiguang-linux-v1 "
SUMS = "linux.sha256"
PORTABLE = "shiguang-linux-x64.tar.gz"
ARCH = "shiguang-omarchy-arch-x64.pkg.tar.zst"
DEB = "shiguang-ubuntu-debian-x64.deb"
FIXED_LINUX = (PORTABLE, ARCH, DEB)


def version(commit, tag, order):
    require(re.fullmatch(SHA, commit) and isinstance(order, int) and 0 < order < 2**64,
            "invalid Linux source identity")
    if tag == DEV_TAG:
        return f"0.r{order}.g{commit[:12]}"
    require(re.fullmatch(SEMVER, tag), "invalid Linux release tag")
    return tag[1:]


def names(commit, tag, order):
    version(commit, tag, order)  # Validate the identity even though names no longer encode it.
    return FIXED_LINUX


def legacy_names(commit, tag, order):
    v = version(commit, tag, order)
    return (f"shiguang-{v}-linux-x86_64.tar.gz", f"shiguang-{v}-1-x86_64.pkg.tar.zst",
            f"shiguang_{v}-1_amd64.deb")


def inventory(root, commit, tag, order, run):
    require(re.fullmatch(r"[1-9][0-9]*", run), "invalid Linux workflow run")
    files = {}
    for name in names(commit, tag, order):
        path = root / name
        require(not path.is_symlink() and path.is_file() and 0 < path.stat().st_size <= ZIP_LIMIT,
                f"missing or invalid Linux package: {name}")
        files[name] = digest(path.read_bytes())
    body = f"# {REPO} {commit} {tag} {order} run={run}\n"
    body += "".join(f"{sha}  {name}\n" for name, sha in files.items())
    return files, body.encode("ascii")


def manifest(root, commit, tag, order, run):
    files, body = inventory(root, commit, tag, order, run)
    (root / SUMS).write_bytes(body)
    return files


def check_dist(root, commit, tag, order, run, expected):
    files, body = inventory(root, commit, tag, order, run)
    require({p.name for p in root.iterdir()} == {*files, SUMS} and not (root / SUMS).is_symlink()
            and (root / SUMS).read_bytes() == body and digest(body) == expected,
            "Linux packages differ from the verified build job")
    return files


def payload(build, files, *, reading=False):
    identity = build["commit"], build["tag"], build["order"]
    require(isinstance(files, dict) and
            (set(files) == set(names(*identity)) or (reading and set(files) == set(legacy_names(*identity)))) and
            all(re.fullmatch("[0-9a-f]{64}", sha) for sha in files.values()),
            "invalid Linux package inventory")
    return json.dumps(["shiguang-linux/1", REPO, build["commit"], build["tag"], build["order"], files],
                      sort_keys=True, separators=(",", ":")).encode("ascii")


def signed_note(build, files, sign):
    data = payload(build, files)
    return f"{LINUX}{base64.b64encode(data).decode()} {sign(data)} -->"


def attach(build, note, public):
    require(build and not build.get("legacy") and note.startswith(LINUX) and note.endswith(" -->")
            and len(note) <= 4096, "unbound Linux record")
    encoded, signature = note[len(LINUX):-4].split(" ")
    data = base64.b64decode(encoded, validate=True)
    check_signature(public, data, signature)
    files = json.loads(data)[-1]
    require(data == payload(build, files, reading=True), "Linux record does not match Windows build")
    build.update(linux=files, linux_note=note)
