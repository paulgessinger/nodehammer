"""Exercise the local signing flow with synthetic candidates and no release credentials."""

import hashlib
import json
import os
import plistlib
import shutil
import stat
import subprocess
import sys
import tempfile
import unittest
import zipfile
from pathlib import Path
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "scripts"))
import macos_sign as signing
from package_macos_app import NOTICES, RUNTIME_FILES


def notary_response(status):
    data = {"id": "submission", "attributes": {"status": status}}
    return subprocess.CompletedProcess([], 0, json.dumps({"data": data}))


class Candidate(unittest.TestCase):
    def setUp(self):
        work = tempfile.TemporaryDirectory()
        self.addCleanup(work.cleanup)
        self.root = Path(work.name)
        self.archive = self.root / "Nodehammer.app.zip"
        self.output = self.root / "release.dmg"
        self.manifest = {
            "commit": "a" * 40,
            "tag": None,
            "dirty": False,
            "version": "0.4.0rc1-1-gaaaaaaa",
            "short_version": "0.4.0",
            "architecture": "arm64",
            "minimum_macos": (signing.CONFIG / "deployment-target.txt").read_text().strip(),
            "web_schema": 6,
            "sparkle_version": json.loads((signing.CONFIG / "sparkle.json").read_bytes())[
                "version"
            ],
            "archive": self.archive.name,
        }
        contents = self.root / "Nodehammer.app/Contents"
        resources = contents / "Resources"
        web = resources / "web"
        web.mkdir(parents=True)
        (resources / "licenses/example").mkdir(parents=True)
        for path in ("LICENSE", NOTICES, "licenses/example/LICENSE"):
            (resources / path).write_text("MIT")
        for name in (*RUNTIME_FILES, NOTICES):
            (web / name).write_bytes(b"data")
        (web / "nh_runtime.json").write_text(
            json.dumps({"version": self.manifest["version"], "schema": 6})
        )
        (contents / "Info.plist").write_bytes(
            plistlib.dumps(
                {
                    "CFBundleIdentifier": signing.BUNDLE_ID,
                    "CFBundleVersion": "1",
                    "NHSourceRevision": self.manifest["commit"],
                    "NHVersion": self.manifest["version"],
                    "NHWebRuntimeSchema": 6,
                }
            )
        )
        with zipfile.ZipFile(self.archive, "w") as bundle:
            for file in contents.rglob("*"):
                bundle.write(file, file.relative_to(self.root))
        self.write_manifest()

    def write_manifest(self, **updates):
        self.manifest["sha256"] = hashlib.sha256(self.archive.read_bytes()).hexdigest()
        (self.root / "manifest.json").write_text(json.dumps({**self.manifest, **updates}))

    def test_bad_inputs_never_reach_signing(self):
        for changes in (
            {"dirty": True},
            {"sha256": "0" * 64},
            {"commit": "b" * 40},
            {"architecture": "x86_64"},
            {"sparkle_version": "0.0"},
            {"version": "1.0.0"},
            {"web_schema": 7},
            {"archive": "../other.zip"},
        ):
            self.write_manifest(**changes)
            with self.subTest(changes=changes), self.assertRaises(ValueError):
                signing.verify_candidate(self.root)
        with self.assertRaisesRegex(ValueError, "changed after verification"):
            signing.make_dmg(
                self.root, self.output, version="0.3.0", build=43, expected=self.manifest
            )

    def test_archive_paths_and_links_cannot_escape_staging(self):
        for path, target in (
            ("Nodehammer.app/../bad", None),
            ("Nodehammer.app/Contents/Resources/link", "/tmp"),
            ("Nodehammer.app/Contents/Frameworks/Sparkle.framework/Versions/Current", ".."),
        ):
            with self.subTest(path=path), zipfile.ZipFile(self.archive, "w") as bundle:
                info = zipfile.ZipInfo(path)
                info.external_attr = (stat.S_IFLNK if target else stat.S_IFREG) << 16
                bundle.writestr(info, target or "bad")
            self.write_manifest()
            with self.assertRaises(ValueError):
                signing.verify_candidate(self.root)

    @patch.object(signing.time, "sleep")
    @patch.object(signing, "_notary_env", return_value={})
    @patch.object(signing, "_run")
    def test_sign_inside_out_and_validate_stapled_output(self, run, _env, sleep):
        signed = []

        def simulate(*args, **kwargs):
            if args[0] == "asc":
                return notary_response("In Progress" if args[3] == "submit" else "Accepted")
            if args[0] == "codesign" and "--sign" in args:
                self.assertNotIn("--deep", args)
                self.assertIn("--timestamp", args)
                self.assertIn(signing.IDENTITY, args)
                if args[-1].suffix != ".dmg":
                    self.assertIn("runtime", args)
                    self.assertEqual(
                        args[-1].name == "Downloader.xpc",
                        "--preserve-metadata=entitlements" in args,
                    )
                signed.append(args[-1].name)
            if args[:2] == ("hdiutil", "create"):
                self.payload = args[args.index("-srcfolder") + 1]
                args[-1].write_bytes(b"image")
            if args[:3] == ("xcrun", "stapler", "staple"):
                self.assertFalse(self.output.exists())
                self.assertEqual(args[-1].read_bytes(), b"image")
                args[-1].write_bytes(b"stapled")
            if args[:2] == ("hdiutil", "attach"):
                self.assertIn("-readonly", args)
                self.assertEqual(args[-1].read_bytes(), b"stapled")
                shutil.copytree(self.payload, args[-2], symlinks=True, dirs_exist_ok=True)
            if args[:2] == ("hdiutil", "detach") and not sleep.called:
                raise subprocess.CalledProcessError(1, args)

        run.side_effect = simulate
        # On an RC, the Mac version stays at the last stable release while the
        # native and web versions retain their matching full development stamp.
        signing.make_dmg(self.root, self.output, version="0.3.0", build=43, expected=self.manifest)
        self.assertEqual(
            signed,
            [
                "Installer.xpc",
                "Downloader.xpc",
                "Autoupdate",
                "Updater.app",
                "Sparkle.framework",
                "Nodehammer.app",
                "release.dmg",
            ],
        )
        self.assertEqual(self.output.read_bytes(), b"stapled")
        self.assertEqual(
            hashlib.sha256(self.archive.read_bytes()).hexdigest(), self.manifest["sha256"]
        )
        self.assertEqual(run.call_args.args[:2], ("hdiutil", "detach"))
        sleep.assert_called_once_with(1)
        self.assertFalse((self.root / "unverified").exists())
        with self.assertRaises(FileExistsError):
            signing.make_dmg(self.root, self.output, version="0.3.0", build=44)

    @patch.object(signing.time, "sleep")
    @patch.object(signing, "_notary_env", return_value={})
    @patch.object(signing, "_run")
    def test_resume_same_submission_after_timeout_stapling_and_detach_errors(
        self, run, _env, sleep
    ):
        pending = self.root / "unverified"
        saved = pending / self.output.name
        commands = []
        failure = "timeout"

        def simulate(*args, **kwargs):
            if args[:2] == ("hdiutil", "create"):
                shutil.copytree(
                    args[args.index("-srcfolder") + 1], self.root / "mounted", symlinks=True
                )
                args[-1].write_bytes(b"signed")
            if args[0] == "asc":
                commands.append(args[3])
                if args[3] == "submit":
                    self.assertEqual(args[5], saved)
                    return notary_response("In Progress")
                self.assertEqual(args[4:6], ("--id", "submission"))
                return notary_response("In Progress" if failure == "timeout" else "Accepted")
            if args[:3] == ("xcrun", "stapler", "staple"):
                self.assertEqual(args[-1].read_bytes(), b"signed")
                args[-1].write_bytes(b"stapled")
                if failure == "staple":
                    raise subprocess.CalledProcessError(1, args)
            if args[:2] == ("hdiutil", "attach"):
                shutil.copytree(self.root / "mounted", args[-2], symlinks=True, dirs_exist_ok=True)
            if args[:2] == ("hdiutil", "detach") and failure == "detach":
                raise subprocess.CalledProcessError(1, args)

        run.side_effect = simulate

        def attempt(build=43):
            signing.make_dmg(
                self.root, self.output, version="0.3.0", build=build, expected=self.manifest
            )

        with (
            patch.object(signing.time, "monotonic", side_effect=[0, 1801]),
            self.assertRaises(TimeoutError),
        ):
            attempt()
        self.assertEqual(json.loads((pending / "submission.json").read_bytes())["id"], "submission")
        self.assertFalse(self.output.exists())
        with self.assertRaisesRegex(ValueError, "does not match"):
            attempt(build=44)
        saved.write_bytes(b"modified")
        with self.assertRaisesRegex(ValueError, "does not match"):
            attempt()
        saved.write_bytes(b"signed")
        for failure in ("staple", "detach"):
            with self.assertRaises(subprocess.CalledProcessError):
                attempt()
            self.assertEqual(saved.read_bytes(), b"signed")
            self.assertFalse(self.output.exists())
        self.assertEqual(sleep.call_count, 2)
        failure = None
        attempt()
        self.assertEqual(commands, ["submit", "status", "status", "status", "status"])
        self.assertEqual(self.output.read_bytes(), b"stapled")
        self.assertFalse(pending.exists())

    @patch.object(signing, "_run")
    def test_wrong_build_is_rejected_and_unmounted(self, run):
        def mount(*args):
            if args[:2] == ("hdiutil", "attach"):
                (args[-2] / "Applications").symlink_to("/Applications")
                shutil.copytree(self.root / "Nodehammer.app", args[-2] / "Nodehammer.app")

        run.side_effect = mount
        with self.assertRaisesRegex(ValueError, "CFBundleVersion"):
            signing.verify_dmg(
                self.output, version="0.3.0", build=43, commit=self.manifest["commit"]
            )
        self.assertEqual(run.call_args.args[:2], ("hdiutil", "detach"))


class Notarization(unittest.TestCase):
    @patch.dict(os.environ, {"ASC_PROFILE": "unrelated"})
    @patch.object(subprocess, "check_output")
    @patch.object(subprocess, "run")
    def test_submit_and_fetch_rejection_log_using_only_local_credentials(self, run, get_item):
        get_item.return_value = json.dumps(
            {
                "fields": [
                    {"label": "Issuer ID", "value": "issuer"},
                    {"label": "Key ID", "value": "id"},
                    {"label": "Private Key", "value": "fixture-key"},
                ]
            }
        )
        with tempfile.TemporaryDirectory() as work:
            image = Path(work) / "app.dmg"
            image.write_bytes(b"signed")
            pending = Path(work) / "unverified"
            run.side_effect = [notary_response("In Progress"), notary_response("Invalid"), None]
            with self.assertRaisesRegex(ValueError, "not accepted"):
                signing._notarize(image, pending, {}, resume=False)
            self.assertEqual(run.call_args.args[0][3], "log")
            self.assertNotIn("fixture-key", (pending / "submission.json").read_text())
        command = run.call_args_list[0].args[0]
        self.assertNotIn("--wait", command)
        self.assertNotIn("fixture-key", " ".join(map(str, command)))
        env = run.call_args.kwargs["env"]
        self.assertEqual(env["ASC_PRIVATE_KEY"], "fixture-key\n")
        self.assertNotIn("ASC_PROFILE", env)
        self.assertEqual(os.environ["ASC_PROFILE"], "unrelated")


if __name__ == "__main__":
    unittest.main()
