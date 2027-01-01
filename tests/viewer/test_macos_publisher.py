"""Exercise publication and recovery against an in-memory GitHub release store."""

import contextlib
import json
import sys
import tempfile
import unittest
from pathlib import Path
from unittest.mock import Mock, patch

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "scripts"))
import publish_macos as p
from macos_updates import FEED, RECORD, Build

COMMIT = "1" * 40
MANIFEST = {"commit": COMMIT, "tag": "v0.4.0", "sha256": "2" * 64, "minimum_macos": "13.3"}


class Publisher(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.remote = {"refs/heads/main": COMMIT, "refs/tags/v0.4.0": COMMIT}
        self.releases = []
        self.data = {}
        self.xml = None
        self.signer = Mock()
        self.signer.run.return_value = "signature"
        self.enterContext(patch.object(p, "OUTPUT", self.root / "output"))
        self.enterContext(
            patch.multiple(
                p.repo,
                refs=lambda: dict(self.remote),
                git=Mock(return_value=COMMIT),
                current_feed=lambda _: self.xml,
                stable_version=Mock(return_value="0.3.0"),
                ancestor=Mock(return_value=True),
                advance_feed=self.advance,
                check_checkout=Mock(),
                fetch_history=Mock(),
                publish_lock=Mock(side_effect=AssertionError),
            )
        )
        self.enterContext(
            patch.multiple(
                p.gh,
                api=Mock(side_effect=self.request),
                releases=lambda: self.releases,
                release=lambda i: self.releases[i - 1],
                upload=Mock(side_effect=self.upload),
                download=lambda i, path: path.write_bytes(self.data[i]),
            )
        )
        self.enterContext(
            patch.multiple(
                p.apple,
                verify_dmg=Mock(),
                verify_candidate=Mock(return_value=MANIFEST),
                make_dmg=Mock(side_effect=lambda _, out, **kw: out.write_bytes(b"stapled")),
            )
        )
        self.enterContext(patch.object(p.subprocess, "run", self.curl))

    def request(self, endpoint, method="GET", payload=None):
        if endpoint.startswith("commits/tags/") and method == "GET":
            return {"sha": self.remote["refs/tags/" + endpoint.split("/")[-1]]}
        if endpoint.startswith("releases/assets/") and method == "DELETE":
            asset_id = int(endpoint.split("/")[-1])
            for entry in self.releases:
                for asset in entry["assets"]:
                    if asset["id"] == asset_id:
                        self.assertTrue(entry["draft"], "attempted to delete a published asset")
                        entry["assets"].remove(asset)
                        return
            raise AssertionError(endpoint)
        if endpoint == "releases/generate-notes" and method == "POST":
            return {"body": "Test release"}
        if endpoint == "releases" and method == "POST":
            entry = dict(payload, id=len(self.releases) + 1, assets=[])
            self.releases.append(entry)
            return entry
        if method == "PATCH":
            entry = self.releases[int(endpoint.split("/")[-1]) - 1]
            self.assertTrue(entry["draft"], "attempted to patch an immutable release")
            entry.update(payload)
            self.remote["refs/tags/" + entry["tag_name"]] = entry["target_commitish"]
            return entry
        raise AssertionError((endpoint, method))

    def upload(self, release_id, path):
        entry = self.releases[release_id - 1]
        self.assertTrue(entry["draft"])
        self.assertNotIn(path.name, p.gh.assets(entry))
        index = len(self.data) + 1
        self.data[index] = path.read_bytes()
        entry["assets"].append(
            {
                "id": index,
                "name": path.name,
                "state": "uploaded",
                "digest": "sha256:" + p.gh.sha256(path),
            }
        )

    def curl(self, args, **kwargs):
        self.assertEqual(args[0], "curl")
        image = args[-1].split("/")[-1]
        asset = p.gh.assets(self.releases[-1])[image]
        args[-2].write_bytes(self.data[asset["id"]])

    def advance(self, tip, contents, tag):
        self.assertEqual(tip, self.remote.get(p.repo.BRANCH))
        self.remote[p.repo.BRANCH] = tag
        self.xml = contents

    def choose(self, target="main", preview=False, source=MANIFEST):
        state = p.history(self.remote, self.releases, self.root)
        build, draft = p.choose(target, preview, source, self.remote, state)
        return build, draft, state

    def prepare(self, build, draft=None):
        return p.prepare_image(build, self.root, MANIFEST, draft)

    def test_upload_interruption_then_feed_retry_reuses_all_bytes(self):
        build, draft, state = self.choose(preview=True)
        directory = self.prepare(build)
        self.assertEqual(build.tag, "macos-build-1")
        self.assertEqual(self.releases, [])  # Standalone notarization only proposed N.

        def interrupt(i, path):
            if path.name == FEED:
                raise OSError("interrupted")
            self.upload(i, path)

        p.gh.upload.side_effect = interrupt
        with self.assertRaisesRegex(OSError, "interrupted"):
            p.publish(build, draft, {}, state, directory, None, self.signer, self.root)
        # Resume on another Mac. Only the partial draft has the stapled image.
        (directory / build.filename).unlink()
        self.remote["refs/tags/" + build.tag] = "f" * 40
        with self.assertRaisesRegex(ValueError, "Conflicting remote tag"):
            self.choose(preview=True)
        self.remote["refs/tags/" + build.tag] = build.commit
        retry, draft, state = self.choose(preview=True)
        self.assertEqual(retry, build)
        changed = dict(MANIFEST, sha256="3" * 64)
        with self.assertRaisesRegex(ValueError, "another candidate"):
            self.choose(preview=True, source=changed)
        p.gh.upload.side_effect = self.upload
        self.assertEqual(self.prepare(retry, draft), directory)
        self.assertEqual((directory / build.filename).read_bytes(), b"stapled")
        release = p.publish(retry, draft, {}, state, directory, None, self.signer, self.root)
        self.assertEqual(release["make_latest"], "false")
        self.assertTrue(release["prerelease"])
        self.assertFalse(release["draft"])
        self.assertEqual(set(p.gh.assets(release)), {FEED, RECORD, build.filename})
        with self.assertRaisesRegex(ValueError, "Already published"):
            self.choose(preview=True)
        with self.assertRaisesRegex(ValueError, "Repair"):
            p.check_previous(self.choose()[2], None)
        p.gh.api.reset_mock()
        with (
            patch.object(p.repo, "advance_feed", side_effect=OSError("offline")),
            self.assertRaisesRegex(OSError, "offline"),
        ):
            p.recover(build.tag, self.signer, self.root, build)
        p.recover(build.tag, self.signer, self.root / "retry")
        self.assertEqual(self.xml, (directory / FEED).read_bytes())
        p.gh.api.assert_not_called()
        p.apple.make_dmg.assert_called_once()
        promoted, _, state = self.choose()
        p.check_previous(state, self.xml)
        self.assertEqual(promoted.build, 2)
        self.assertFalse(promoted.preview)

    def project_draft(self):
        entry = self.request(
            "releases",
            "POST",
            {
                "tag_name": "v0.4.0",
                "target_commitish": COMMIT,
                "draft": True,
                "prerelease": False,
                "body": "notes",
            },
        )
        path = self.root / "nodehammer-linux.tar.gz"
        path.write_bytes(b"archive")
        self.upload(entry["id"], path)
        return entry, {path.name: p.gh.sha256(path)}

    def test_project_draft_requires_exact_assets_and_committed_tag(self):
        entry, inventory = self.project_draft()
        build, draft, state = self.choose("v0.4.0")
        with self.assertRaisesRegex(ValueError, "Incorrect CI"):
            p.check_draft(entry, build, {next(iter(inventory)): "0" * 64})
        with self.assertRaisesRegex(ValueError, "inventory"):
            p.check_draft(entry, build, {})
        with self.assertRaisesRegex(ValueError, "exactly"):
            self.choose("v0.4.0", source=dict(MANIFEST, commit="3" * 40))
        directory = self.prepare(build, draft)
        result = p.publish(build, draft, inventory, state, directory, None, self.signer, self.root)
        self.assertEqual(result["make_latest"], "true")
        self.assertEqual(len(result["assets"]), 4)
        self.assertEqual(self.choose(preview=True)[0].build, 2)
        with self.assertRaisesRegex(ValueError, "newest"):
            p.recover("macos-build-1", self.signer, self.root)

    def test_refuse_changed_source_or_public_dmg(self):
        build, draft, state = self.choose()
        directory = self.prepare(build)
        p.publish(build, draft, {}, state, directory, None, self.signer, self.root)
        self.remote["refs/tags/" + build.tag] = "7" * 40
        with self.assertRaisesRegex(ValueError, "metadata"):
            p.recover(build.tag, self.signer, self.root)
        self.remote["refs/tags/" + build.tag] = COMMIT
        self.data[2] = b"corrupt"
        with self.assertRaisesRegex(ValueError, "DMG digest"):
            p.recover(build.tag, self.signer, self.root / "other")
        self.assertIsNone(self.xml)
        p.repo.ancestor.side_effect = [True, False]
        with self.assertRaisesRegex(ValueError, "older"):
            self.choose()

    def test_newer_feed_wins_even_on_recovery(self):
        build, draft, state = self.choose()
        directory = self.prepare(build)
        p.publish(build, draft, {}, state, directory, None, self.signer, self.root)
        self.xml = (
            (directory / FEED)
            .read_bytes()
            .replace(b">1</sparkle:version>", b">9</sparkle:version>")
        )
        self.remote[p.repo.BRANCH] = "newer"
        with self.assertRaisesRegex(ValueError, "newer"):
            p.recover(build.tag, self.signer, self.root)

    def test_count_orphan_tags_and_unfinished_project_drafts(self):
        self.remote["refs/tags/macos-build-40"] = COMMIT
        self.assertEqual(self.choose()[0].build, 41)
        record = Build("v0.4.0", COMMIT, 41, "0.4.0", False, MANIFEST["sha256"], "13.3")
        record.save(self.root)
        self.request(
            "releases",
            "POST",
            {
                "tag_name": record.tag,
                "target_commitish": COMMIT,
                "draft": True,
                "prerelease": False,
                "body": "",
            },
        )
        self.upload(1, self.root / RECORD)
        self.assertEqual(self.choose()[0].build, 42)
        self.assertEqual(self.choose("v0.4.0")[0], record)

    def test_mac_only_publication_waits_for_project_even_if_draft_appears_during_signing(self):
        build, _, before = self.choose(preview=True)
        self.project_draft()
        for flags in ([], ["--preview"]):
            args = p.parse_args(["publish", "main", "--candidate", ".", "--plan", *flags])
            with self.assertRaisesRegex(ValueError, "pending project"):
                p.execute(args, self.root)
        p.apple.make_dmg.assert_not_called()
        with self.assertRaisesRegex(ValueError, "pending project"):
            p.publish(build, None, {}, before, self.prepare(build), None, self.signer, self.root)
        self.assertTrue(all(r["draft"] for r in self.releases))

    def test_discard_checks_number_and_removes_only_mac_assets_from_draft_under_lock(self):
        entry, inventory = self.project_draft()
        build, _, _ = self.choose("v0.4.0")
        directory = self.prepare(build)
        (directory / FEED).write_bytes(b"feed")
        p.upload_files(entry, build, directory, inventory)
        command = ["discard", build.tag, str(build.build)]
        p.execute(p.parse_args([*command, "--plan"]), self.root)
        p.repo.publish_lock.assert_not_called()
        p.repo.publish_lock.side_effect = contextlib.nullcontext
        with self.assertRaisesRegex(ValueError, "does not match"):
            p.execute(p.parse_args(["discard", build.tag, "99"]), self.root)
        entry["draft"] = False
        with self.assertRaisesRegex(ValueError, "release state"):
            p.execute(p.parse_args(command), self.root)
        entry["draft"] = True
        self.assertEqual(len(entry["assets"]), 4)
        p.repo.publish_lock.reset_mock()
        p.execute(p.parse_args(command), self.root)
        p.repo.publish_lock.assert_called_once()
        p.repo.verify_assets(entry, inventory)
        self.assertTrue(entry["draft"])
        deletes = [c.args[0] for c in p.gh.api.call_args_list if c.args[1:] == ("DELETE",)]
        self.assertEqual(deletes, ["releases/assets/4", "releases/assets/3", "releases/assets/2"])

    def test_backport_without_mac_requires_exact_inventory_and_leaves_feed_alone(self):
        entry, inventory = self.project_draft()
        args = ["publish", "v0.4.0", "--without-macos", "--run", "11"]
        run = p.repo.CiRun(11, COMMIT, 1, 2)
        self.xml = b"already published"
        with (
            patch.object(p.repo, "ci_run", return_value=run) as ci,
            patch.object(p.repo, "project_assets", return_value=inventory) as read_inventory,
            patch.object(p.Signer, "local", side_effect=AssertionError),
        ):
            p.execute(p.parse_args([*args, "--plan"]), self.root)
            p.repo.publish_lock.assert_not_called()
            ci.assert_called_once_with("v0.4.0", COMMIT, 11)
            read_inventory.assert_called_once_with(run, "v0.4.0", COMMIT, entry["id"], self.root)
            with (
                patch.dict(inventory, {"missing": "a" * 64}),
                self.assertRaisesRegex(ValueError, "inventory"),
            ):
                p.execute(p.parse_args([*args, "--plan"]), self.root)
            record = self.choose("v0.4.0")[0]
            record.save(self.root)
            self.upload(entry["id"], self.root / RECORD)
            with self.assertRaisesRegex(ValueError, "Discard"):
                p.execute(p.parse_args([*args, "--plan"]), self.root)
            entry["assets"].pop()
            self.assertTrue(entry["draft"])
            p.repo.publish_lock.side_effect = contextlib.nullcontext
            p.execute(p.parse_args(args), self.root)
            p.repo.publish_lock.assert_called_once()
        self.assertFalse(entry["draft"])
        self.assertEqual(entry["make_latest"], "false")
        self.assertEqual(self.xml, b"already published")
        p.apple.make_dmg.assert_not_called()
        p.apple.verify_candidate.assert_not_called()

    def test_recovery_rejects_non_project_targets_before_taking_lock(self):
        for command in (
            ["discard", "macos-build-1", "1"],
            ["publish", "main", "--without-macos"],
            ["publish", "v0.4.0", "--without-macos", "--local"],
        ):
            with self.subTest(command=command), self.assertRaises(ValueError):
                p.execute(p.parse_args(command), self.root)
        p.repo.publish_lock.assert_not_called()
        p.gh.api.assert_not_called()

    def test_accidental_partial_publication_consumes_number_and_preserves_recovery(self):
        build, _, state = self.choose()
        p.publish(build, None, {}, state, self.prepare(build), None, self.signer, self.root)
        entry, _ = self.project_draft()
        project = self.choose("v0.4.0")[0]
        project.save(self.root)
        self.upload(entry["id"], self.root / RECORD)
        entry["draft"] = False
        self.releases.append({"tag_name": "macos-build-3", "draft": False, "assets": []})
        with patch("sys.stderr") as warnings:
            state = p.history(self.remote, self.releases, self.root)
        self.assertIn("incomplete v0.4.0", str(warnings.write.call_args_list))
        self.assertEqual((state.high, state.last), (3, 1))
        self.assertEqual(p.choose("main", True, MANIFEST, self.remote, state)[0].build, 4)
        self.data[entry["assets"][-1]["id"]] = b"changed"
        with self.assertRaisesRegex(ValueError, "Invalid GitHub asset"):
            p.history(self.remote, self.releases, self.root)

    def test_malformed_records_report_validation_errors(self):
        path = self.root / RECORD
        self.choose()[0].save(self.root)
        record = json.loads(path.read_bytes())
        for bad in (None, {}, {**record, "extra": True}, {**record, "version": 123}):
            path.write_text(json.dumps(bad))
            with (
                self.subTest(record=bad),
                self.assertRaisesRegex(ValueError, "Invalid build record"),
            ):
                Build.read(path)

    def test_dry_run_does_not_sign_or_publish(self):
        with patch.object(p.Signer, "local", side_effect=AssertionError):
            for command in (["notarize", "."], ["publish", "main", "--candidate", "."]):
                p.execute(p.parse_args([*command, "--plan"]), self.root)
        p.gh.api.assert_not_called()
        p.repo.publish_lock.assert_not_called()
        p.apple.make_dmg.assert_not_called()

    def test_reject_candidate_from_other_push_run(self):
        args = p.parse_args(["publish", "main", "--run", "9"])
        with (
            patch.object(p.repo, "ci_run", return_value=p.repo.CiRun(9, COMMIT, 2)),
            patch.object(p.repo, "artifact") as download,
        ):
            p.apple.verify_candidate.return_value = dict(MANIFEST, ci_run=8)
            with self.assertRaisesRegex(ValueError, "workflow run"):
                p.candidate_inputs(args, self.remote, self.root)
            self.assertEqual(download.call_args.args[:2], (9, "macos-app-candidate-arm64-2"))

    def test_supplied_ci_directory_is_rechecked_against_original_run(self):
        args = p.parse_args(["notarize", "."])
        original = dict(MANIFEST, ci_run=19)
        p.apple.verify_candidate.side_effect = [dict(original, sha256="9" * 64), original]
        with (
            patch.object(p.repo, "ci_run", return_value=p.repo.CiRun(19, COMMIT, 1)) as run,
            patch.object(p.repo, "artifact"),
            self.assertRaisesRegex(ValueError, "workflow run"),
        ):
            p.candidate_inputs(args, self.remote, self.root)
        run.assert_called_once_with("main", None, 19)


if __name__ == "__main__":
    unittest.main()
