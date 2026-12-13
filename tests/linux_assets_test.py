"""Offline checks for the build-to-release boundary; no GitHub or release key."""
import base64
import hashlib
import json
import subprocess
import sys
from types import SimpleNamespace
import unittest
from pathlib import Path
from tempfile import TemporaryDirectory
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "scripts"))
from linux_assets import names, manifest, check_dist, signed_note, attach
from update_release import FILES, MANIFEST, REPO, seal, write_zip

SHA = "1" * 40
DEV = "dev-latest"
FIXED_LINUX = {"shiguang-linux-x64.tar.gz", "shiguang-omarchy-arch-x64.pkg.tar.zst",
               "shiguang-ubuntu-debian-x64.deb"}


class LinuxAssetsTests(unittest.TestCase):
    def test_only_exact_run_commit_version_and_package_bytes_are_accepted(self):
        with TemporaryDirectory() as temp:
            root = Path(temp)
            for name in names(SHA, DEV, 17):
                (root / name).write_bytes(name.encode())
            files = manifest(root, SHA, DEV, 17, "123")
            fingerprint = hashlib.sha256((root / "linux.sha256").read_bytes()).hexdigest()
            def verify(commit=SHA, tag=DEV, run="123", expected=fingerprint):
                return check_dist(root, commit, tag, 17, run, expected)
            self.assertEqual(verify(), files)
            self.assertEqual(set(files), FIXED_LINUX)
            for args in (dict(commit=SHA[:-1] + "2"), dict(tag="v1.2.3"),
                         dict(run="124"), dict(expected="0"*64)):
                with self.assertRaises((ValueError, OSError)):
                    verify(**args)
            extra = root / "extra"
            extra.touch()
            with self.assertRaises(ValueError):
                verify()
            extra.unlink()
            package = root / next(iter(files))
            package.write_bytes(b"corrupt")
            with self.assertRaises(ValueError):
                verify()
            manifest(root, SHA, DEV, 17, "123")
            with self.assertRaises(ValueError):
                verify()
            package.unlink()
            with self.assertRaises((ValueError, OSError)):
                verify()

    def test_local_nim_floor_allows_newer_rolling_releases(self):
        # Stop at the next dependency probe; don't build against a fake compiler.
        probe = """
            nim() { echo "Nim Compiler Version $TEST_VERSION [Linux: amd64]"; }
            pkg-config() { return 42; }
            export -f nim pkg-config
            bash scripts/build_linux.sh --test
        """
        for version, expected in [("2.2.5", 1), ("2.2.6", 42), ("2.2.10", 42), ("2.4.0", 42)]:
            with self.subTest(version=version):
                result = subprocess.run(["bash", "-c", probe], timeout=5, capture_output=True,
                                        cwd=Path(__file__).resolve().parents[1],
                                        env={"PATH": "/usr/bin:/bin", "TEST_VERSION": version})
                self.assertEqual(result.returncode, expected, result.stderr)

    @patch("update_release.openssl", side_effect=AssertionError("reached signing with wrong run"))
    def test_joint_seal_rejects_missing_or_untrusted_windows_run_before_signing(self, openssl):
        expected = f"https://github.com/{REPO}/actions/runs/123"
        foreign = expected.replace(REPO, "other/shiguang")
        for mode, tag in (("dev", DEV), ("release", "v1.2.3")):
            with TemporaryDirectory() as temp:
                root = Path(temp)
                args = SimpleNamespace(repo=REPO, mode=mode, commit=SHA, order="17", linux_dir=root,
                                       tag="dev-" + SHA[:12] if mode == "dev" else tag)
                for name in names(SHA, tag, 17):
                    (root / name).write_bytes(b"fixture")
                manifest(root, SHA, tag, 17, "123")
                env = dict(GITHUB_RUN_ID="123", SG_UPDATE_SIGNING_KEY="test", SG_UPDATE_PUBLIC_KEY="a"*128,
                           LINUX_MANIFEST_SHA256=hashlib.sha256((root/"linux.sha256").read_bytes()).hexdigest())
                for run, url in [(None, expected), (expected[:-1]+"2", expected),
                                 (foreign, foreign), (expected, foreign), (expected, None)]:
                    with self.subTest(mode=mode, run=run, url=url), TemporaryDirectory() as staging:
                        args.zip = Path(staging) / "app.zip"
                        build = dict(repo=REPO, commit=SHA, target="x86_64-w64-mingw32",
                                     update_order="17", update_tag=args.tag, update_public_key="a"*128)
                        if run is not None:
                            build["run"] = run
                        payload = dict.fromkeys(FILES, b"data")
                        payload[MANIFEST] = json.dumps(build).encode()
                        write_zip(payload, args.zip)
                        current = dict(env, RUN_URL=url) if url else env
                        with patch.dict("os.environ", current, clear=True), self.assertRaises(ValueError):
                            seal(args)
        openssl.assert_not_called()

    @patch("linux_assets.check_signature")
    def test_only_exact_old_v1_names_can_be_read_but_not_newly_signed(self, verify):
        for tag, v in ((DEV, "0.r17.g111111111111"), ("v1.2.3", "1.2.3")):
            build = dict(commit=SHA, tag=tag, order=17)
            old = {f"shiguang-{v}-linux-x86_64.tar.gz": "a"*64,
                   f"shiguang-{v}-1-x86_64.pkg.tar.zst": "b"*64,
                   f"shiguang_{v}-1_amd64.deb": "c"*64}
            def note(files):
                raw = json.dumps(["shiguang-linux/1", REPO, SHA, tag, 17, files],
                                 sort_keys=True, separators=(",", ":")).encode()
                return "<!-- shiguang-linux-v1 " + base64.b64encode(raw).decode() + " " + "1"*128 + " -->"
            attach(build, note(old), "public")
            self.assertEqual(build["linux"], old)
            with self.assertRaises(ValueError):
                signed_note(build, old, lambda _: "1"*128)
            for name in ["shiguang-linux-x64.tar.gz", "shiguang-9.9.9-linux-x86_64.tar.gz", "other"]:
                mixed = old.copy()
                mixed[name] = mixed.pop(next(iter(old)))
                with self.assertRaises(ValueError):
                    attach(build.copy(), note(mixed), "public")
        self.assertTrue(verify.called)

    @patch("linux_assets.check_signature")
    def test_linux_signature_cannot_authorize_other_names_or_build(self, check):
        build = dict(commit=SHA, tag="v1.2.3", order=17)
        files = {n: "a"*64 for n in names(SHA, "v1.2.3", 17)}
        self.assertEqual(set(files), FIXED_LINUX)
        note = signed_note(build, files, lambda _: "b"*128)
        old = build.copy()
        attach(old, note, "public")
        self.assertEqual(old["linux"], files)
        check.assert_called_once()
        for bad in [dict(build, commit="2"*40), dict(build, tag=DEV), dict(build, order=16)]:
            with self.assertRaises(ValueError):
                attach(bad, note, "public")
        for bad in (dict(files, unknown="a"*64), {}, {k:"bad" for k in files}):
            with self.assertRaises(ValueError):
                attach(build.copy(), signed_note(build, bad, lambda _: "b"*128), "public")
        check.side_effect = ValueError("invalid signature")
        with self.assertRaises(ValueError):
            attach(build.copy(), note, "public")


if __name__ == "__main__":
    unittest.main()
