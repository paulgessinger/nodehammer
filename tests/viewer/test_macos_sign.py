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

    @patch.object(signing, "_notarize")
    @patch.object(signing, "_run")
    def test_sign_inside_out_and_validate_stapled_output(self, run, notarize):
        signed = []

        def simulate(*args):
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
                notarize.assert_called_once_with(args[-1])
                args[-1].write_bytes(b"stapled")
            if args[:2] == ("hdiutil", "attach"):
                self.assertIn("-readonly", args)
                self.assertEqual(args[-1].read_bytes(), b"stapled")
                shutil.copytree(self.payload, args[-2], symlinks=True, dirs_exist_ok=True)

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
        with self.assertRaises(FileExistsError):
            signing.make_dmg(self.root, self.output, version="0.3.0", build=44)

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
    def test_wait_for_acceptance_using_only_local_credentials(self, run, get_item):
        get_item.return_value = json.dumps(
            {
                "fields": [
                    {"label": "Issuer ID", "value": "issuer"},
                    {"label": "Key ID", "value": "id"},
                    {"label": "Private Key", "value": "fixture-key"},
                ]
            }
        )
        for status in ("In Progress", "Invalid", "Accepted"):
            data = {"id": "submission", "attributes": {"status": status}}
            run.return_value = subprocess.CompletedProcess([], 0, json.dumps({"data": data}))
            if status == "Accepted":
                signing._notarize(Path("app.dmg"))
            else:
                with self.assertRaisesRegex(ValueError, "not accepted"):
                    signing._notarize(Path("app.dmg"))
        command = run.call_args.args[0]
        self.assertIn("--wait", command)
        self.assertNotIn("fixture-key", " ".join(map(str, command)))
        env = run.call_args.kwargs["env"]
        self.assertEqual(env["ASC_PRIVATE_KEY"], "fixture-key\n")
        self.assertNotIn("ASC_PROFILE", env)
        self.assertEqual(os.environ["ASC_PROFILE"], "unrelated")


if __name__ == "__main__":
    unittest.main()
