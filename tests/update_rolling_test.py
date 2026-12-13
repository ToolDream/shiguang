"""Offline rolling publication fault cases; no gh or remote writes."""
import json
import sys
from zipfile import ZipFile
from pathlib import Path
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "scripts"))
from update_rolling import publish, FIXED, BACKUP, STAGED
from update_publish import DEV_TAG, LEGACY, NOTE, Rolling, formal
from update_publish import legacy_record, select_development, verify_legacy_asset
from linux_assets import names, signed_note
from types import SimpleNamespace
from tempfile import TemporaryDirectory
from unittest.mock import patch

class Fake:
    def __init__(self):
        self.release_id = 147
        self.release_tag = "dev-latest"
        self.main = None
        self.ref = None
        self.current = None
        self.pending = None
        self.retired = None
        self.assets = {}
        self.fail_after = None

    def verify_assets(self):
        # The in-memory backend has one authoritative asset map.
        assert all(self.assets.values())

    def confirm_current(self):
        assert self.assets[FIXED] == self.current["digest"]

    def main_head(self):
        return self.main

    def set_notes(self, current, pending, retired=None):
        self.current, self.pending, self.retired = current, pending, retired
        if current and not current.get("legacy"): self.release_tag = "dev-latest"

    def upload(self, name, asset):
        assert name not in self.assets
        self.assets[name] = asset["digest"]

    def rename(self, old, new):
        assert new not in self.assets
        self.assets[new] = self.assets.pop(old)
        if self.fail_after == old:
            self.fail_after = None
            raise IOError("simulated reply loss")

    def delete(self, name):
        self.assets.pop(name)

    def move_ref(self, commit):
        self.ref = commit

def build(n):
    return {"commit": str(n)*40, "order": n, "digest": str(n)*64}

def bundle(n):
    return dict(build(n), linux={f"package-{n}.{suffix}": str(n)*64
                                 for suffix in ("tar.gz", "pkg.tar.zst", "deb")},
                linux_dir=Path("."))


class LinuxRollingTests(unittest.TestCase):
    def setUp(self):
        self.r = Fake()
        self.r.main = build(1)["commit"]
        publish(self.r, build(1))  # Existing signed Windows-only dev-latest.

    def assert_bundle(self, n):
        self.assertEqual(self.r.assets, {FIXED: build(n)["digest"], **bundle(n)["linux"]})
        self.assertEqual(self.r.ref, build(n)["commit"])
        self.assertIsNone(self.r.pending)
        self.assertIsNone(self.r.retired)

    def test_same_commit_migration_keeps_windows_then_rerun_and_advance(self):
        publish(self.r, dict(bundle(1), digest="resealed"))
        self.assert_bundle(1)
        publish(self.r, bundle(1))
        self.r.main = build(2)["commit"]
        publish(self.r, bundle(2))
        self.assert_bundle(2)

    def test_lost_linux_upload_and_new_main_before_or_after_tag_switch(self):
        for after_ref in (False, True):
            with self.subTest(after_ref=after_ref):
                self.setUp()
                r = self.r
                r.main = build(2)["commit"]
                def lost_reply(*args):
                    (Fake.move_ref if after_ref else Fake.upload)(r, *args)
                    raise IOError("lost response")
                operation = "move_ref" if after_ref else "upload"
                with patch.object(r, operation, lost_reply), self.assertRaises(IOError):
                    publish(r, bundle(2))
                self.assertIn("package-2.tar.gz", r.assets)
                r.main = build(3)["commit"]
                publish(r, bundle(3))
                self.assert_bundle(3)

    def test_partial_linux_retry_and_cleanup_after_reply_loss(self):
        r = self.r
        publish(r, bundle(1))
        r.main = build(2)["commit"]
        def fail_after_first(name, asset):
            Fake.upload(r, name, asset)
            raise IOError("upload reply lost")
        with patch.object(r, "upload", fail_after_first), self.assertRaises(IOError):
            publish(r, bundle(2))
        self.assertIn("package-2.tar.gz", r.assets)
        self.assertEqual(r.assets[FIXED], build(1)["digest"])
        def fail_delete(name):
            Fake.delete(r, name)
            raise IOError("delete reply lost")
        with patch.object(r, "delete", fail_delete), self.assertRaises(IOError):
            publish(r, bundle(2))
        publish(r, bundle(2))
        self.assert_bundle(2)

    def test_missing_backup_or_post_ref_package_never_discards_the_current_release(self):
        for missing in (BACKUP, "package-2.deb"):
            r = Fake()
            r.current, r.pending = bundle(1), bundle(2)
            r.ref = r.main = build(2)["commit"]
            r.assets = {FIXED: build(2)["digest"], BACKUP: build(1)["digest"],
                        **bundle(1)["linux"], **bundle(2)["linux"]}
            del r.assets[missing]
            before = r.assets.copy()
            with self.assertRaises(ValueError):
                publish(r, bundle(2))
            self.assertEqual(r.assets, before)
            self.assertEqual(r.current["commit"], build(1)["commit"])

    def test_stale_order_cannot_abort_newer_pending_or_cleanup_newer_assets(self):
        r = Fake()
        r.current, r.pending = bundle(2), bundle(3)
        r.ref, r.main = build(2)["commit"], build(1)["commit"]
        r.assets = {FIXED: build(2)["digest"], **bundle(2)["linux"], **bundle(3)["linux"]}
        before = r.assets.copy()
        with self.assertRaises(ValueError):
            publish(r, bundle(1))
        self.assertEqual(r.assets, before)
        r.pending, r.retired = None, bundle(3)
        r.main = r.ref
        with self.assertRaises(ValueError):
            publish(r, bundle(2))
        self.assertEqual(r.assets, before)

    def test_missing_corrupt_or_unknown_even_during_recovery_is_not_removed(self):
        for name, value in (("package-1.deb", None), ("package-1.deb", "wrong"),
                            ("package-2.deb", "wrong"), ("unowned.deb", "user")):
            with self.subTest(name=name, value=value):
                r = Fake()
                r.current, r.pending = bundle(1), bundle(2)
                r.ref, r.main = build(1)["commit"], build(3)["commit"]
                r.assets = {FIXED: build(1)["digest"], **bundle(1)["linux"]}
                if value is None:
                    del r.assets[name]
                else:
                    r.assets[name] = value
                before = r.assets.copy()
                with self.assertRaises(ValueError):
                    publish(r, bundle(3))
                self.assertEqual(r.assets, before)


class RollingTests(unittest.TestCase):
    def test_two_builds_same_id_late_old_and_idempotent_rebuild(self):
        r = Fake()
        for n in (1,2):
            r.main = build(n)["commit"]
            publish(r, build(n))
            self.assertEqual(r.release_id,147)
            self.assertEqual(r.assets,{FIXED:build(n)["digest"]})
        publish(r, dict(build(2), digest="newly resealed bytes"))
        with self.assertRaises(ValueError):
            publish(r, build(1))
        self.assertEqual(r.assets,{FIXED:build(2)["digest"]})

    def test_reply_loss_after_detaching_old_asset_is_resumable(self):
        r = Fake()
        r.main = build(1)["commit"]
        publish(r,build(1))
        r.main = build(2)["commit"]
        r.fail_after = FIXED
        with self.assertRaises(IOError):
            publish(r,build(2))
        self.assertEqual(r.assets,{BACKUP:build(1)["digest"],STAGED:build(2)["digest"]})
        publish(r,build(2))
        self.assertEqual(r.assets,{FIXED:build(2)["digest"]})

    def test_new_main_recovers_a_stale_pending_switch_without_ref_rollback(self):
        r = Fake()
        r.main = build(1)["commit"]
        publish(r, build(1))
        r.main = build(2)["commit"]
        r.fail_after = FIXED
        with self.assertRaises(IOError):
            publish(r, build(2))
        r.main = build(3)["commit"]
        with self.assertRaises(ValueError):
            publish(r, build(2))
        self.assertEqual(r.assets[BACKUP], build(1)["digest"])
        publish(r, build(3))
        self.assertEqual(r.ref, build(3)["commit"])
        self.assertEqual(r.assets, {FIXED: build(3)["digest"]})

    def test_main_advances_during_staging_without_disturbing_fixed_asset(self):
        class AdvancingMain(Fake):
            def upload(self, name, asset):
                super().upload(name, asset)
                if asset["commit"] == build(2)["commit"]:
                    self.main = build(3)["commit"]
        r = AdvancingMain()
        r.main = build(1)["commit"]
        publish(r, build(1))
        r.main = build(2)["commit"]
        with self.assertRaises(ValueError):
            publish(r, build(2))
        self.assertEqual(r.assets, {FIXED:build(1)["digest"], STAGED:build(2)["digest"]})
        self.assertEqual(r.ref, build(1)["commit"])
        publish(r, build(3))
        self.assertEqual(r.assets, {FIXED:build(3)["digest"]})

    def test_legacy_bootstrap_reuses_id_and_keeps_old_tag_after_lost_reply(self):
        r = Fake()
        r.current = dict(build(1), legacy=True)
        r.legacy_tag = "dev-111111111111"
        r.release_tag = r.legacy_tag
        r.assets[FIXED] = build(1)["digest"]
        r.main = build(2)["commit"]
        r.fail_after = FIXED
        with self.assertRaises(IOError):
            publish(r, build(2))
        self.assertEqual(r.release_tag, r.legacy_tag)
        self.assertEqual(r.assets[BACKUP], build(1)["digest"])
        publish(r, build(2))
        self.assertEqual(r.release_tag, "dev-latest")
        self.assertEqual(r.release_id, 147)
        self.assertEqual(r.legacy_tag, "dev-111111111111")
        self.assertEqual(r.assets, {FIXED:build(2)["digest"]})

    def test_legacy_ambiguity_or_formal_release_cannot_be_adopted(self):
        stable = dict(id=1, tag_name="v1.2.3", prerelease=False)
        legacy = dict(id=147, tag_name="dev-" + "1"*12, prerelease=True)
        self.assertIsNone(select_development([stable]))
        self.assertEqual(select_development([stable, legacy]), legacy)
        with self.assertRaises(ValueError):
            select_development([legacy, dict(legacy, id=148, tag_name="dev-" + "2"*12)])
        with self.assertRaises(ValueError):
            select_development([dict(legacy, prerelease=False)])

    def test_unknown_asset_or_ref_never_gets_replaced(self):
        r = Fake()
        r.main = build(1)["commit"]
        r.assets[FIXED] = "unknown"
        with self.assertRaises(ValueError):
            publish(r, build(1))
        self.assertEqual(r.assets[FIXED], "unknown")

    def test_commit_readback_loss_does_not_lose_previous_bytes(self):
        class LostReply(Fake):
            def set_notes(self, current, pending, retired=None):
                super().set_notes(current, pending, retired)
                if retired:
                    raise IOError("commit reply lost")
        r = LostReply()
        r.main = build(1)["commit"]
        publish(r, build(1))
        r.main = build(2)["commit"]
        with self.assertRaises(IOError):
            publish(r, build(2))
        self.assertEqual(r.assets, {FIXED:build(2)["digest"], BACKUP:build(1)["digest"]})
        # Simulate a fresh invocation after the no-op readback of the same build.
        r.set_notes = lambda current, pending, retired=None: Fake.set_notes(r, current, pending, retired)
        publish(r, build(2))
        self.assertEqual(r.assets, {FIXED:build(2)["digest"]})

def signed_bundle(n, tag=DEV_TAG):
    release = dict(build(n), tag=tag, linux_dir=Path("."), note=NOTE + f"windows-{n} -->")
    release["linux"] = {name: release["digest"] for name in names(release["commit"], tag, n)}
    release["linux_note"] = signed_note(release, release["linux"], lambda _: "b"*128)
    return release


class AssetDriftTests(unittest.TestCase):
    @patch("update_publish.upload_asset")
    @patch("update_publish.read_assets")
    @patch("update_publish.download")
    def test_upload_rejects_unexpected_neighbor_before_switch(self, download, read, upload):
        r = Rolling.__new__(Rolling)
        r.pending = signed_bundle(1)
        name = next(iter(r.pending["linux"]))
        r.item, r.assets, r.meta = {"id": 1}, {}, {}
        read.return_value = {name: dict(id=10), "outside.deb": dict(id=20)}
        download.return_value = r.pending["linux"][name]
        with TemporaryDirectory() as temp:
            r.work = Path(temp)
            source = r.work / "source"
            source.write_bytes(b"fixture")
            with self.assertRaises(ValueError):
                r.upload(name, dict(path=source, digest=download.return_value))
        self.assertIn("outside.deb", read.return_value)

    @patch("update_publish.api")
    @patch("update_publish.read_assets")
    @patch("update_publish.download")
    def test_drift_stops_before_rename_ref_and_publication(self, download, read, api):
        for phase, drift in (("upload", "extra"), ("upload", "id"), ("upload", "during-read"),
                             ("rename", "state"),
                             ("rename", "missing"), ("ref", "bytes")):
            with self.subTest(phase=phase, drift=drift):
                r = Rolling.__new__(Rolling)
                r.current = r.retired = r.ref = None
                r.pending = candidate = signed_bundle(1)
                r.work = Path(".")
                r.item = dict(id=1, draft=True, prerelease=True, tag_name=DEV_TAG, body="draft")
                r.assets = {STAGED: candidate["digest"], **candidate["linux"]}
                r.meta = {n: dict(id=i, size=1, state="uploaded", content=h)
                          for i, (n, h) in enumerate(r.assets.items(), 1)}
                api.return_value = r.item
                download.reset_mock()
                download.side_effect = lambda a, path: a["content"]
                writes = []
                def live(_):
                    items = {n: a.copy() for n, a in r.meta.items()}
                    if (writes or ["upload"])[-1] == phase:
                        name = next(iter(candidate["linux"]))
                        if drift == "extra" or (drift == "during-read" and download.called):
                            items["outside.deb"] = dict(id=90)
                        if drift == "missing": del items[name]
                        if drift == "id": items[name]["id"] = 99
                        if drift == "state": items[name]["state"] = "starter"
                        if drift == "bytes": items[name]["content"] = "changed"
                    return items
                def rename(old, new):
                    writes.append("rename")
                    r.meta[new], r.assets[new] = r.meta.pop(old), r.assets.pop(old)
                def move_ref(commit):
                    writes.append("ref")
                    r.ref = commit
                read.side_effect = live
                r.rename, r.move_ref = rename, move_ref
                r.set_notes = lambda *args: self.fail("published after asset drift")
                r.main_head = lambda: candidate["commit"]
                with self.assertRaises(ValueError):
                    publish(r, candidate)
                self.assertEqual(writes, {"upload": [], "rename": ["rename"], "ref": ["rename", "ref"]}[phase])


class MigrationAdapterTests(unittest.TestCase):
    @patch.dict("os.environ", {"RUN_URL": "https://example.invalid/run"})
    @patch("linux_assets.check_signature")
    @patch("update_publish.api")
    @patch("update_publish.scan_releases")
    @patch("update_publish.tag_ref")
    @patch("update_publish.read_assets", return_value={})
    @patch("update_publish.record")
    def test_pending_and_retired_linux_records_roundtrip_with_one_windows_marker(
            self, record, assets, tag, releases, api, verify):
        old, new = signed_bundle(1), signed_bundle(2)
        def read_windows(public, note, expected_tag):
            src = old if note == old["note"] else new
            return {key: src[key] for key in ("digest", "order", "commit", "note", "tag")}
        record.side_effect = read_windows
        for current, pending, retired in [(old, new, None), (new, None, old)]:
            r = Rolling.__new__(Rolling)
            r.item = dict(id=1, tag_name=DEV_TAG, draft=False, prerelease=True)
            api.side_effect = lambda path, method, data: dict(r.item, **data)
            r.set_notes(current, pending, retired)
            releases.return_value = [r.item]
            tag.return_value = dict(type="commit", sha=current["commit"])
            self.assertEqual(r.item["body"].count(NOTE), 1)
            for name in current["linux"]:
                self.assertIn(name, r.item["body"])
            restored = Rolling("public", Path("."))
            self.assertEqual(restored.current["linux"], current["linux"])
            self.assertEqual((restored.pending or restored.retired)["linux"], (pending or retired)["linux"])
            with self.assertRaises(ValueError):
                publish(restored, new)  # No live assets: notes alone cannot authorize recovery.
            body = r.item["body"]
            r.item["body"] = body.replace(current["digest"] + "  " + FIXED, "0"*64 + "  " + FIXED)
            api.reset_mock()
            with self.assertRaises(ValueError):
                Rolling("public", Path("."))
            api.assert_not_called()

    @patch.dict("os.environ", {"RUN_URL": "https://example.invalid/run"})
    @patch("update_publish.api")
    def test_cutover_updates_exact_legacy_release_id_without_a_create(self, api):
        r = Rolling.__new__(Rolling)
        old = dict(build(1), legacy=True, note=LEGACY + "{} -->", tag="dev-111111111111")
        new = dict(build(2), note=NOTE + "signed-data -->")
        r.item = {"id": 454381302, "tag_name": old["tag"]}
        r.legacy_body = old["note"]
        r.current = old
        r.ref = None
        def endpoint(path, verb, fields):
            self.assertEqual((path, verb), ("releases/454381302", "PATCH"))
            return dict(id=454381302, body=fields["body"], prerelease=True, draft=False,
                        tag_name=fields.get("tag_name", old["tag"]))
        api.side_effect = endpoint
        r.set_notes(old, new)
        self.assertNotIn("tag_name", api.call_args.args[2])
        r.ref = new["commit"]
        r.set_notes(new, None, old)
        self.assertEqual(api.call_args.args[2]["tag_name"], DEV_TAG)
        self.assertEqual(r.item["id"], 454381302)

    @patch("update_publish.scan_releases", return_value=[dict(
        id=454381302, tag_name="dev-111111111111", prerelease=True, draft=False, body="unknown")])
    @patch("update_publish.tag_ref", return_value=None)
    @patch("update_publish.api")
    def test_unknown_legacy_machine_record_refuses_before_writes(self, api, tag_ref, releases):
        with TemporaryDirectory() as directory, self.assertRaises(ValueError):
            Rolling("public", Path(directory))
        api.assert_not_called()


    @patch("update_publish.tag_ref")
    @patch("update_publish.subprocess.check_output", return_value=b"1\n")
    def test_legacy_requires_exact_repo_tag_ref_and_archive_identity(self, order, tag):
        commit = build(1)["commit"]
        tag.return_value = {"type": "commit", "sha": commit}
        metadata = dict(schema=1, repo="ToolDream/shiguang", mode="dev", tag="dev-" + commit[:12],
                        commit=commit, ref_object=commit, zip_sha256=build(1)["digest"])
        note = LEGACY + json.dumps(metadata) + " -->"
        owned = legacy_record(note, metadata["tag"])
        with TemporaryDirectory() as d:
            zip_path = Path(d) / FIXED
            manifest = dict(repo=metadata["repo"], ref="refs/heads/main", commit=commit, ref_object=commit)
            with ZipFile(zip_path, "w") as z:
                z.writestr("BUILD-MANIFEST.json", json.dumps(manifest))
            verify_legacy_asset(zip_path, owned)
            with ZipFile(zip_path, "w") as z:
                z.writestr("BUILD-MANIFEST.json", json.dumps(dict(manifest, commit=build(2)["commit"])))
            with self.assertRaises(ValueError):
                verify_legacy_asset(zip_path, owned)
        tag.return_value = {"type": "commit", "sha": build(2)["commit"]}
        with self.assertRaises(ValueError):
            legacy_record(note, metadata["tag"])


class ImmutableFormalTests(unittest.TestCase):
    @patch("update_publish.verify_formal_ref")
    @patch("update_publish.releases")
    @patch("update_publish.read_assets")
    @patch("update_publish.record")
    @patch("update_publish.download")
    @patch("update_publish.verify_final")
    @patch("update_publish.payload_matches")
    @patch("update_publish.api")
    @patch("update_publish.gh")
    def test_formal_existing_same_payload_is_readonly_and_other_payload_is_refused(
            self, gh, api, payload, verify, download, signed_record, assets, releases, verify_ref):
        src = build(2)
        src["note"] = "<!-- shiguang-update-v2 signed-example -->"
        a = SimpleNamespace(version="v1.2.3", ref_object="abc", public="key",
                            commit=src["commit"], raw=Path("unused.zip"))
        releases.return_value = dict(id=20, prerelease=False, draft=False,
            body="<!-- shiguang-formal-ref abc -->\n" + src["note"])
        assets.return_value = {FIXED: {"id": 21, "state": "uploaded"}}
        signed_record.return_value = src
        download.return_value = src["digest"]
        with TemporaryDirectory() as work:
            payload.return_value = True
            formal(a, src, Path(work))
            payload.return_value = False
            with self.assertRaises(ValueError):
                formal(a, src, Path(work))
        self.assertFalse(api.called)
        self.assertFalse(gh.called)

class LinuxFormalTests(unittest.TestCase):
    @patch.dict("os.environ", {"RUN_URL": "https://example.invalid/run"})
    @patch("update_publish.releases", return_value=None)
    @patch("update_publish.upload_asset")
    @patch("update_publish.verify_final")
    @patch("update_publish.download")
    @patch("update_publish.verify_formal_ref")
    @patch("update_publish.api")
    def test_asset_drift_in_draft_or_after_final_ref_check_keeps_draft(
            self, api, ref, download, verify, upload, releases):
        new = dict(signed_bundle(2, "v1.2.3"), path=Path(FIXED))
        a = SimpleNamespace(version="v1.2.3", ref_object="abc", public="key", commit=new["commit"])
        hashes = {FIXED: new["digest"], **new["linux"]}
        download.side_effect = lambda asset, path: hashes[asset["name"]]
        def listing(changed):
            items = [dict(id=i, name=n, size=123, state="uploaded", digest="sha256:" + sha)
                     for i, (n, sha) in enumerate(hashes.items(), 1)]
            if changed:
                if drift == "missing":
                    items.pop(0)
                elif drift == "extra":
                    items.append(dict(id=90, name="outside.deb", size=1, state="uploaded"))
                else:
                    items[0].update(drift)
            return items
        def remote(path, method="GET", fields=None):
            if method == "POST":
                item.update(id=1, **fields)
                return item.copy()
            if method == "GET" and "/assets?" in path:
                return listing(phase == "final" and ref.call_count == 2)
            if method == "GET":
                return dict(item, assets=listing(phase == "draft"))
            self.fail(f"unexpected write after drift: {method} {path}")

        api.side_effect = remote
        for phase in ("draft", "final"):
            for drift in ("extra", "missing", dict(id=99), dict(state="starter"),
                          dict(size=124), dict(digest="sha256:" + "0"*64)):
                with self.subTest(phase=phase, drift=drift), TemporaryDirectory() as work:
                    ref.reset_mock()
                    download.reset_mock()
                    item = {}
                    with self.assertRaises(ValueError):
                        formal(a, new, Path(work))
                    self.assertTrue(item["draft"])
                    self.assertEqual(download.call_count, 4)

    @patch.dict("os.environ", {"RUN_URL": "https://example.invalid/run"})
    @patch("update_publish.verify_formal_ref")
    @patch("update_publish.record")
    @patch("update_publish.verify_final")
    @patch("update_publish.payload_matches", return_value=True)
    @patch("update_publish.releases")
    @patch("update_publish.api")
    @patch("update_publish.read_assets")
    @patch("update_publish.download")
    @patch("update_publish.upload_asset")
    def test_draft_interruption_readback_and_immutable_rerun(
            self, upload, download, read, api, releases, payload, verify, record, ref):
        new = dict(signed_bundle(2, "v1.2.3"), path=Path(FIXED))
        a = SimpleNamespace(version="v1.2.3", ref_object="abc", public="key",
                            commit=new["commit"], raw=Path("unused.zip"))
        item, assets = {}, {}
        expected = {FIXED: new["digest"], **new["linux"]}
        def remote(path, method="GET", fields=None):
            if method == "POST":
                item["id"] = 1
            if fields:
                if fields.get("draft") is False:
                    self.assertEqual(set(assets), set(expected))
                item.update(fields)
            return dict(item)
        def store(_, path, packages):
            assets[path.name] = dict(id=len(assets)+1, size=123, state="uploaded", sha=expected[path.name])
            if len(assets) == 2:
                raise IOError("upload reply lost")
        api.side_effect = remote
        upload.side_effect = store
        download.side_effect = lambda asset, path: asset["sha"]
        read.side_effect = lambda _: assets.copy()
        releases.side_effect = lambda _: dict(item) if item else None
        record.side_effect = lambda *args: dict(build(2), tag=a.version, note=new["note"])
        self.enterContext(patch("linux_assets.check_signature"))
        with TemporaryDirectory() as directory:
            work = Path(directory)
            with self.assertRaises(IOError):
                formal(a, new, work)
            self.assertTrue(item["draft"])
            self.assertIn(new["linux_note"], item["body"])
            name = next(n for n in assets if n != FIXED)
            assets[name]["sha"] = "damaged"
            with self.assertRaises(ValueError):
                formal(a, new, work)
            self.assertTrue(item["draft"])
            assets[name]["sha"] = expected[name]
            formal(a, new, work)
            self.assertFalse(item["draft"])
            api.reset_mock()
            upload.reset_mock()
            formal(a, new, work)
            body = item["body"]
            item["body"] = body.replace(expected[name] + "  " + name, "0"*64 + "  " + name)
            with self.assertRaises(ValueError):
                formal(a, new, work)
            item["body"] = body
            assets["stranger"] = dict(state="uploaded")
            with self.assertRaises(ValueError):
                formal(a, new, work)
            del assets["stranger"], assets[name]
            with self.assertRaises(ValueError):
                formal(a, new, work)
            api.assert_not_called()
            upload.assert_not_called()


if __name__ == "__main__":
    unittest.main()
