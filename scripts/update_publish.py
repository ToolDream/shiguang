"""Publish only verified Windows and Linux assets. No credentials beyond gh's existing token."""
import argparse
from pathlib import Path
import os
import json
import re
import shutil
import subprocess
import tempfile
from zipfile import ZipFile

from update_release import DEV_TAG, FIXED, NOTE, REPO, SHA, ZIP_LIMIT, EMBEDDED
from update_release import MANIFEST, digest, inspect, original_manifest, record, require, verify_final
from update_rolling import BACKUP, STAGED, linux, previous, publish, staged
from linux_assets import ARCH, DEB, PORTABLE, LINUX, attach, check_dist, legacy_names, version

PREFIX = f"repos/{REPO}"
OWNER = "<!-- shiguang-rolling-release/1 -->"
PENDING = "<!-- shiguang-pending-v2 "
RETIRED = "<!-- shiguang-retired-v2 "
LEGACY = "<!-- shiguang-ci-release "
RETIRED_LEGACY = "<!-- shiguang-retired-legacy "
LINUX_PENDING = "<!-- shiguang-linux-pending-v1 "
LINUX_RETIRED = "<!-- shiguang-linux-retired-v1 "


def gh(*args, data=None, stream=None):
    p = subprocess.run(["gh", *args], input=data, stdin=None if data is not None else subprocess.DEVNULL,
                       stdout=stream if stream is not None else subprocess.PIPE, stderr=subprocess.PIPE,
                       timeout=90)
    if p.returncode:
        raise IOError(f"GitHub command failed ({args[0]}): {p.stderr.decode(errors='replace').strip()}")
    return p.stdout


def api(path, method="GET", fields=None):
    args = ["api", "-X", method, f"{PREFIX}/{path}"]
    raw = gh(*args, data=None) if fields is None else gh(
        *args, "--input", "-", data=json.dumps(fields).encode())
    return json.loads(raw) if raw else None


def tag_ref(tag):
    # Paginated matching-refs is a 200 with an empty list for an absent ref;
    # unlike ignoring a nonzero gh status it distinguishes outage from absence.
    refs = api(f"git/matching-refs/tags/{tag}")
    exact = [x["object"] for x in refs if x["ref"] == f"refs/tags/{tag}"]
    require(len(exact) <= 1, "ambiguous tag")
    return exact[0] if exact else None


def scan_releases():
    for page in range(1, 21):
        items = api(f"releases?per_page=100&page={page}")
        yield from items
        if len(items) < 100:
            return
    raise ValueError("release listing limit exceeded")


def unique(items, message):
    require(len(items) <= 1, message)
    return items[0] if items else None


def releases(tag):
    return unique([x for x in scan_releases() if x["tag_name"] == tag], "ambiguous release")


def select_development(items):
    candidates = [x for x in items if x["tag_name"].startswith("dev-")]
    selected = unique(candidates, "multiple development releases; specify an authorized migration target")
    if selected:
        tag = selected["tag_name"]
        require(selected["prerelease"] and (tag == DEV_TAG or re.fullmatch(r"dev-[0-9a-f]{12}", tag)),
                "not a recognized development release")
    return selected


def marker(body, prefix):
    items = [line for line in body.splitlines() if line.startswith(prefix)]
    require(len(items) <= 1, "duplicate signed release record")
    return items[0] if items else None


def linux_records(body, public, current, pending=None, retired=None):
    for build, prefix in [(current, LINUX), (pending, LINUX_PENDING), (retired, LINUX_RETIRED)]:
        raw = marker(body, prefix)
        if raw:
            attach(build, LINUX + raw[len(prefix):], public)
    if linux(current):
        # JSON object order may differ between the original build and the signed record.
        lines = body.splitlines()
        expected = checksums(current)
        block = lines[-len(expected):]
        require(lines.count("SHA-256") == 1 and block[:3] == expected[:3] and
                block[-1:] == expected[-1:] and sorted(block[3:-1]) == sorted(expected[3:-1]),
                "visible SHA-256 list differs from signed release")


def checksums(build):
    files = {FIXED: build["digest"], **linux(build)}
    return ["", "SHA-256", "```", *(f"{sha}  {name}" for name, sha in files.items()), "```"]


def download_notes(build, tag):
    dev = tag == DEV_TAG
    title = "拾光滚动开发版 dev-" + build["commit"][:12] if dev else "拾光截图 " + tag
    lines = ["", title, f"- 源提交：{build['commit']}"]
    if build.get("run"):
        lines.append(f"- 构建运行：{build['run']}")
    lines += ["", "### 选择下载包", f"- Windows x64：`{FIXED}`，完整解压后运行。"]
    if linux(build):
        identity = build["commit"], tag, build["order"]
        portable, arch, deb = ((PORTABLE, ARCH, DEB) if PORTABLE in linux(build)
                               else legacy_names(*identity))
        lines += [f"- Omarchy / Arch x64：`{arch}`，用 pacman 安装。",
                  f"- Ubuntu / Debian x64：`{deb}`，用 APT 安装。",
                  f"- Linux x64 便携版：`{portable}`，解压后运行。",
                  "", f"Linux 版本 {version(*identity)}，需 GTK 4.14+ 和支持共享内存取屏的 Wayland 合成器"
                  "（如 Hyprland），不支持 X11。"]
    return lines + checksums(build)


def starter(asset):
    return asset["state"] == "starter" and asset["size"] == 0


def download(asset, path):
    size = asset["size"]
    require(asset["state"] == "uploaded" and 0 < size <= ZIP_LIMIT and
            isinstance(asset["id"], int), "invalid GitHub asset size, state or id")
    with path.open("wb") as f:
        gh("api", f"{PREFIX}/releases/assets/{asset['id']}", "-H",
           "Accept: application/octet-stream", stream=f)
    require(path.stat().st_size == size, "downloaded asset size differs")
    actual = digest(path.read_bytes())
    require(asset.get("digest") in (None, "", "sha256:" + actual), "GitHub asset digest differs")
    return actual


def read_assets(rid):
    return index_assets(api(f"releases/{rid}/assets?per_page=16"))


def index_assets(results):
    require(isinstance(results, list) and len(results) < 16 and
            len({a["name"] for a in results}) == len(results) and
            all(isinstance(a["id"], int) and a["id"] > 0 for a in results) and
            len({a["id"] for a in results}) == len(results),
            "unexpected release asset set")
    return {a["name"]: a for a in results}


def upload_asset(item, path, packages):
    rid = item["id"]
    require(isinstance(rid, int) and rid > 0 and path.name in {FIXED, STAGED, *packages},
            "invalid asset upload target")
    # Use the known numeric Release ID, including when it is still a draft or
    # the legacy tag is about to change. Never discover it by download alias.
    url = f"https://uploads.github.com/{PREFIX}/releases/{rid}/assets"
    require(item["upload_url"] == url + "{?name,label}", "unexpected asset upload URL")
    gh("api", "-X", "POST", url + "?name=" + path.name,
       "-H", "Content-Type: application/octet-stream", "--input", str(path))


def payload_matches(path, raw):
    # verify_final has authenticated the prefix. Compare the remaining input byte-for-byte.
    payload = {n: b for n, b in inspect(path, final=True).items() if n not in EMBEDDED}
    payload[MANIFEST], _ = original_manifest(payload[MANIFEST])
    return payload == inspect(raw)


def legacy_record(note, tag=None):
    require(note and note.startswith(LEGACY) and note.endswith(" -->"), "missing legacy machine record")
    obj = json.loads(note[len(LEGACY):-4])
    expected_keys = {"schema", "repo", "mode", "tag", "commit", "ref_object", "zip_sha256"}
    commit = obj.get("commit", "")
    require(set(obj) == expected_keys and obj["schema"] == 1 and obj["repo"] == REPO and
            obj["mode"] == "dev" and re.fullmatch(SHA, commit) and
            obj["tag"] == "dev-" + commit[:12] and (tag is None or obj["tag"] == tag) and
            obj["ref_object"] == commit and re.fullmatch(r"[0-9a-f]{64}", obj["zip_sha256"]),
            "legacy development machine record mismatch")
    ref = tag_ref(obj["tag"])
    require(ref and ref["type"] == "commit" and ref["sha"] == commit, "legacy tag identity changed")
    order = subprocess.check_output(["bash", str(Path(__file__).with_name("update_source_order.sh")),
                                     commit], timeout=30).decode().strip()
    require(re.fullmatch(r"[1-9][0-9]*", order), "legacy source is not on the update line")
    return dict(legacy=True, note=note, order=int(order), commit=commit, tag=obj["tag"],
                digest=obj["zip_sha256"])


def verify_legacy_asset(path, r):
    # The pre-updater package need not have an update assistant. Its complete
    # ZIP hash, machine record, immutable lightweight tag and embedded build
    # identity all have to match; its metadata never authorizes auto-install.
    with ZipFile(path) as z:
        entry = z.getinfo("BUILD-MANIFEST.json")
        require(0 < entry.file_size <= 65536, "legacy manifest size out of range")
        manifest = json.loads(z.read(entry))
    require(manifest["repo"] == REPO and manifest["commit"] == r["commit"] and
            manifest["ref"] == "refs/heads/main" and manifest["ref_object"] == r["commit"],
            "legacy asset build identity mismatch")


class Rolling:
    def __init__(self, public, work):
        self.public, self.work = public, work
        self.current = self.pending = self.retired = None
        self.assets, self.meta = {}, {}
        self.item = select_development(list(scan_releases()))
        ref = tag_ref(DEV_TAG)
        require(ref is None or ref["type"] == "commit", "rolling tag is not an owned lightweight tag")
        self.ref = ref["sha"] if ref else None
        if not self.item:
            require(ref is None, "will not adopt an existing unowned development tag")
            return
        require(self.item["prerelease"], "rolling release is not marked prerelease")
        body = self.item["body"] or ""
        self.legacy_body = None
        if self.item["tag_name"] != DEV_TAG:
            require(not self.item["draft"], "will not adopt a legacy draft")
            require(body.splitlines() and body.splitlines()[0].startswith(LEGACY),
                    "will not adopt an unknown legacy release")
            self.current = legacy_record(marker(body, LEGACY), self.item["tag_name"])
            self.legacy_body = "\n".join(line for line in body.splitlines()
                                         if not line.startswith((PENDING, LINUX_PENDING)))
            pending = marker(body, PENDING)
            if pending:
                self.pending = record(public, NOTE + pending[len(PENDING):], DEV_TAG)
            require(self.ref is None or (self.pending and self.ref == self.pending["commit"]),
                    "will not adopt an unowned dev-latest tag")
        else:
            require(body.splitlines() and body.splitlines()[0] == OWNER, "will not adopt an unknown release")
            for attr, prefix in [("current", NOTE), ("pending", PENDING), ("retired", RETIRED)]:
                raw = marker(body, prefix)
                if raw:
                    setattr(self, attr, record(public, NOTE + raw[len(prefix):], DEV_TAG))
            legacy = marker(body, RETIRED_LEGACY)
            if legacy:
                require(self.retired is None and self.current and not self.pending,
                        "unexpected legacy retirement state")
                self.retired = legacy_record(LEGACY + legacy[len(RETIRED_LEGACY):])
        require(self.current or self.pending, "rolling release has no ownership record")
        require(not self.current or not self.item["draft"], "committed rolling release is draft")
        linux_records(body, public, self.current, self.pending, self.retired)
        packages = {}
        for release in (self.current, self.pending, self.retired):
            for name, sha in linux(release).items():
                if release is not self.retired:
                    packages.setdefault(name, set()).add(sha)
                if release is self.pending:
                    packages.setdefault(staged(name), set()).add(sha)
                elif release is self.retired or self.pending:
                    packages.setdefault(previous(name), set()).add(sha)
        pending_uploads = {STAGED, *(staged(n) for n in linux(self.pending))}
        for name, asset in read_assets(self.item["id"]).items():
            require(name in {STAGED, BACKUP, FIXED, *packages}, "unknown development asset")
            if self.pending and name in pending_uploads and starter(asset):
                # GitHub may leave an empty upload placeholder on an interrupted upload.
                # Retry will remove it only after validating signed transaction ownership.
                self.meta[name] = asset
                self.assets[name] = None
                continue
            self.meta[name] = asset
            self.assets[name] = download(asset, self.work / name)
            if name in packages:
                require(self.assets[name] in packages[name], "development Linux asset hash mismatch")
                continue
            # Never authorize a state transition using merely advertised asset metadata.
            candidates = [p for p in (self.current, self.pending, self.retired) if p and
                          p["digest"] == self.assets[name]]
            require(candidates, "asset not bound to signed rolling state")
            item = candidates[0]
            if item.get("legacy"):
                verify_legacy_asset(self.work / name, item)
            else:
                verified = verify_final(self.work / name, self.public, item["note"], DEV_TAG)
                # Same-commit migrations can reference one ZIP from two records.
                for candidate in candidates:
                    candidate["run"] = verified.get("run")

    def main_head(self):
        data = api("git/ref/heads/main")["object"]
        require(data["type"] == "commit" and re.fullmatch(SHA, data["sha"]), "invalid main ref readback")
        return data["sha"]

    def set_notes(self, current, pending, retired=None):
        require(current or pending, "refusing to clear all rolling release ownership")
        if current and current.get("legacy"):
            require(self.item and pending, "missing migration transaction")
            body = self.legacy_body + "\n" + PENDING + pending["note"][len(NOTE):]
            if linux(pending):
                body += "\n" + LINUX_PENDING + pending["linux_note"][len(LINUX):]
            fields = {"body": body}
            expected_tag = current["tag"]
        else:
            lines = [OWNER]
            for r, prefix in [(current, NOTE), (pending, PENDING), (retired, RETIRED)]:
                if r:
                    if r.get("legacy"):
                        lines.append(RETIRED_LEGACY + r["note"][len(LEGACY):])
                    else:
                        lines.append(prefix + r["note"][len(NOTE):])
            for r, prefix in [(current, LINUX), (pending, LINUX_PENDING), (retired, LINUX_RETIRED)]:
                if linux(r):
                    lines.append(prefix + r["linux_note"][len(LINUX):])
            lines += download_notes(current or pending, DEV_TAG)
            fields = dict(body="\n".join(lines), name="拾光开发版", prerelease=True)
            expected_tag = DEV_TAG
            if not self.item:
                fields.update(tag_name=DEV_TAG, target_commitish=pending["commit"], draft=True)
            elif current:
                fields["draft"] = False
                if self.item["tag_name"] != DEV_TAG:
                    require(self.ref == current["commit"] and self.current.get("legacy"),
                            "cannot move release without verifying machine tag")
                    fields["tag_name"] = DEV_TAG
        previous_id = self.item["id"] if self.item else None
        if self.item:
            item = api(f"releases/{previous_id}", "PATCH", fields)
        else:
            item = api("releases", "POST", fields)
        require((previous_id is None or item["id"] == previous_id) and item["prerelease"] and
                item["tag_name"] == expected_tag and item["body"] == fields["body"] and
                (not current or not item["draft"]), "rolling release notes or ID did not read back")
        self.item = item
        self.current, self.pending, self.retired = current, pending, retired

    def asset_snapshot(self, added=None):
        assets = read_assets(self.item["id"])
        expected = set(self.meta)
        if added:
            expected.add(added)
        require(set(assets) == expected, "rolling asset set changed")
        for name, prior in self.meta.items():
            live = assets[name]
            require(all(live[k] == prior[k] for k in ("id", "size", "state")) and
                    live.get("digest") in (None, "", "sha256:" + (self.assets[name] or "")),
                    "rolling asset identity or state changed")
        return assets

    def verify_assets(self):
        # A valid upload response alone does not authorize a subsequent public switch.
        for name, asset in self.asset_snapshot().items():
            require(download(asset, self.work / "readback") == self.assets[name],
                    "rolling asset bytes changed")
        item = api(f"releases/{self.item['id']}")
        require(all(item[k] == self.item[k] for k in ("id", "tag_name", "draft", "prerelease", "body")),
                "rolling release changed during publication")
        self.asset_snapshot()  # Detect additions and replacements during the downloads.
        return item

    def upload(self, name, release):
        # Clear only a known blank GitHub upload placeholder for this signed pending name.
        if name in self.meta:
            require(self.meta[name]["state"] == "starter", "will not overwrite an existing asset")
            self.delete(name)
        path = self.work / name
        shutil.copyfile(release["path"], path)
        upload_asset(self.item, path, {staged(n) for n in linux(self.pending)})
        asset = self.asset_snapshot(added=name)[name]
        require(download(asset, self.work / "uploaded.zip") == release["digest"],
                "staged upload failed digest readback")
        self.meta[name], self.assets[name] = asset, release["digest"]

    def rename(self, old, new):
        require(new not in self.meta and old in self.assets, "unsafe rolling asset rename")
        a = self.meta[old]
        renamed = api(f"releases/assets/{a['id']}", "PATCH", {"name": new})
        require(renamed["id"] == a["id"] and renamed["name"] == new and
                renamed["size"] == a["size"], "renamed asset identity changed")
        self.meta.pop(old)
        self.meta[new], self.assets[new] = renamed, self.assets.pop(old)

    def delete(self, name):
        api(f"releases/assets/{self.meta[name]['id']}", "DELETE")
        self.meta.pop(name)
        self.assets.pop(name, None)

    def confirm_current(self):
        final = self.verify_assets()
        require(final["tag_name"] == DEV_TAG and final["prerelease"] and not final["draft"] and
                marker(final["body"], NOTE) == self.current["note"],
                "live rolling release readback failed")
        ref = tag_ref(DEV_TAG)
        require(ref and ref["type"] == "commit" and ref["sha"] == self.current["commit"],
                "live rolling tag readback failed")
        if self.retired and self.retired.get("legacy"):
            legacy = tag_ref(self.retired["tag"])
            require(legacy and legacy["type"] == "commit" and legacy["sha"] == self.retired["commit"],
                    "legacy Git tag was not preserved; keeping the backup")

    def move_ref(self, commit):
        live = tag_ref(DEV_TAG)
        require((live["sha"] if live else None) == self.ref and
                (live is None or live["type"] == "commit"), "rolling tag changed during publication")
        if live:
            api(f"git/refs/tags/{DEV_TAG}", "PATCH", {"sha": commit, "force": False})
        else:
            api("git/refs", "POST", {"ref": f"refs/tags/{DEV_TAG}", "sha": commit})
        readback = tag_ref(DEV_TAG)
        require(readback and readback["sha"] == commit and readback["type"] == "commit",
                "rolling tag did not read back")
        self.ref = commit


def verify_formal_ref(a):
    ref = tag_ref(a.version)
    require(ref and ref["sha"] == a.ref_object, "formal tag ref object changed")
    if ref["type"] == "tag":
        ref = api(f"git/tags/{ref['sha']}")["object"]
    require(ref["type"] == "commit" and ref["sha"] == a.commit, "formal tag does not point at the build")


def formal(a, new, work):
    verify_formal_ref(a)
    item = releases(a.version)
    assets = {}
    placeholders = []
    windows = new
    if item:
        require(not item["prerelease"], "formal release has prerelease flag")
        notes = item["body"] or ""
        signed = marker(notes, NOTE)
        assets = read_assets(item["id"])
        if not signed:
            legacy = marker(notes, LEGACY)
            require(not item["draft"] and legacy and set(assets) == {FIXED},
                    "not an owned immutable historical release")
            expected = dict(schema=1, repo=REPO, mode="release", tag=a.version, commit=a.commit,
                            ref_object=a.ref_object, zip_sha256=digest(a.raw.read_bytes()))
            require(json.loads(legacy[len(LEGACY):-4]) == expected and
                    download(assets[FIXED], work / "historical.zip") == expected["zip_sha256"],
                    "historical release bytes or identity differ; no writes")
            print("historical immutable release verified (not automatically installable)")
            return
        prior = record(a.public, signed, a.version)
        linux_records(notes, a.public, prior)
        ref_line = f"<!-- shiguang-formal-ref {a.ref_object} -->"
        historical = not item["draft"] and set(linux(prior)) == set(legacy_names(a.commit, a.version, new["order"]))
        require(prior["commit"] == a.commit and prior["order"] == new["order"] and
                ref_line in notes.splitlines() and set(assets) <= {FIXED, *linux(prior)} and
                (not linux(prior) or historical or linux(prior) == linux(new)),
                "existing formal release identity differs; no writes")
        for name, asset in assets.items():
            if item["draft"] and starter(asset):
                placeholders.append(name)
                continue
            if name == FIXED:
                uploaded = work / "existing.zip"
                require(download(asset, uploaded) == prior["digest"], "immutable asset differs")
                windows = verify_final(uploaded, a.public, signed, a.version)
                require(payload_matches(uploaded, a.raw), "immutable payload differs; no writes")
            else:
                require(download(asset, work / name) == linux(prior)[name],
                        "immutable Linux package differs; no writes")
        if not item["draft"]:
            require(set(assets) == {FIXED, *linux(prior)}, "published formal release is missing assets")
            print("formal release verified (no writes)")
            return

    notes = "\n".join([f"<!-- shiguang-formal-ref {a.ref_object} -->", windows["note"],
                       new["linux_note"], *download_notes(dict(windows, linux=linux(new)), a.version)])
    if not item:
        item = api("releases", "POST", dict(tag_name=a.version, name=f"拾光截图 {a.version}",
                   body=notes, prerelease=False, draft=True, target_commitish=a.commit))
    elif item["body"] != notes:
        # Persist replacement signatures before uploading anything on a draft retry.
        item = api(f"releases/{item['id']}", "PATCH", {"body": notes})
    require(item["draft"] and not item["prerelease"] and item["tag_name"] == a.version and
            item["body"] == notes, "draft notes did not read back")
    for name in placeholders:
        api(f"releases/assets/{assets.pop(name)['id']}", "DELETE")
    expected = {FIXED: windows["digest"], **linux(new)}
    for name in expected:
        if name not in assets:
            path = new["path"] if name == FIXED else new["linux_dir"] / name
            upload_asset(item, path, linux(new))

    assets = read_assets(item["id"])
    require(set(assets) == set(expected), "unexpected formal release asset set")
    verified = {}
    for name, sha in expected.items():
        asset = assets[name]
        require(download(asset, work / name) == sha, "formal asset readback differs")
        verified[name] = (asset["id"], asset["size"])
    verify_final(work / FIXED, a.public, windows["note"], a.version)

    def check_snapshot(live):
        require(live.keys() == verified.keys(), "formal asset set changed after download")
        for name, asset in live.items():
            require((asset["id"], asset["size"]) == verified[name] and asset["state"] == "uploaded"
                    and asset.get("digest") in (None, "", "sha256:" + expected[name]),
                    "formal asset identity, state or digest changed after download")

    draft = api(f"releases/{item['id']}")
    require(draft["id"] == item["id"] and draft["draft"] and not draft["prerelease"] and
            draft["tag_name"] == a.version and draft["body"] == notes, "formal draft changed")
    if "assets" in draft:
        check_snapshot(index_assets(draft["assets"]))
    verify_formal_ref(a)
    check_snapshot(read_assets(item["id"]))
    final = api(f"releases/{item['id']}", "PATCH", {"draft": False})
    require(not final["draft"] and not final["prerelease"] and final["id"] == item["id"] and
            final["tag_name"] == a.version and final["body"] == notes, "formal publication did not read back")
    if "assets" in final:
        check_snapshot(index_assets(final["assets"]))
    check_snapshot(read_assets(item["id"]))


def main():
    p = argparse.ArgumentParser()
    p.add_argument("mode", choices=("dev", "release"))
    p.add_argument("raw", type=Path)
    p.add_argument("final", type=Path)
    p.add_argument("note", type=Path)
    for name in ("commit", "version", "ref_object"):
        p.add_argument(name)
    p.add_argument("linux_dir", type=Path)
    p.add_argument("linux_note", type=Path)
    a = p.parse_args()
    a.public = os.environ.get("SG_UPDATE_PUBLIC_KEY", "")
    require(os.environ["GH_REPO"] == REPO, "refusing to publish to a fork")
    note = a.note.read_text().strip()
    new = verify_final(a.final, a.public, note, DEV_TAG if a.mode == "dev" else a.version)
    attach(new, a.linux_note.read_text(), a.public)
    require(linux(new) == check_dist(a.linux_dir, a.commit, new["tag"], new["order"],
                                    os.environ["GITHUB_RUN_ID"], os.environ["LINUX_MANIFEST_SHA256"]),
            "signed Linux inventory differs from build")
    new.update(path=a.final, linux_dir=a.linux_dir)
    require(new["commit"] == a.commit and payload_matches(a.final, a.raw),
            "final and prechecked build input differ")
    with tempfile.TemporaryDirectory(prefix="sg-release-back-") as temp:
        work = Path(temp)
        if a.mode == "dev":
            r = Rolling(a.public, work)
            if r.current and r.current["commit"] == a.commit:
                require(new["order"] == r.current["order"], "same source has a different signed order")
                # Sealing and rebuilding can change incidental bytes. Keep the
                # already verified publication for this commit, without swapping it.
            publish(r, new)
        else:
            formal(a, new, work)


if __name__ == "__main__":
    try:
        main()
    except (ValueError, OSError, KeyError, TypeError, subprocess.SubprocessError) as e:
        raise SystemExit(f"update publication: {e}")
