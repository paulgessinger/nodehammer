"""Exercise CI draft creation, interrupted uploads and immutable reruns offline."""

import copy
import json
import os
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parent))
import project_release as project


class ProjectDraft(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        self.tag = "v0.4.0"
        self.commit = "a" * 40
        self.entry = None
        self.writes = []
        self.failed_upload = None
        self.locked = False
        self.api_mock = patch.object(project, "api", side_effect=self.request)
        self.api_mock.start()
        self.addCleanup(self.api_mock.stop)
        uploads = patch.object(project, "upload", side_effect=self.upload)
        uploads.start()
        self.addCleanup(uploads.stop)
        describe = patch.object(subprocess, "check_output", return_value="v0.3.0\n")
        self.describe = describe.start()
        self.addCleanup(describe.stop)

    def fixtures(self):
        version = self.tag[1:]
        for folder, filename in [
            ("nodehammer-linux-x86_64", "nodehammer-linux-x86_64.tar.gz"),
            ("nodehammer-linux-aarch64", "nodehammer-linux-aarch64.tar.gz"),
            ("nodehammer-macos-aarch64", "nodehammer-macos-aarch64.tar.gz"),
            ("nodehammer-windows-x86_64", "nodehammer-windows-x86_64.zip"),
            ("nodehammer-wasm32", "nodehammer-wasm32.tar.gz"),
            ("nodehammer-web-wheel", f"nodehammer_web-{version}-py3-none-any.whl"),
            ("sdist", f"nodehammer-{version}.tar.gz"),
            (
                "wheel-cp312-manylinux_aarch64",
                f"nodehammer-{version}-cp312-abi3-manylinux_2_28_aarch64.whl",
            ),
            (
                "wheel-cp312-manylinux_x86_64",
                f"nodehammer-{version}-cp312-abi3-manylinux_2_28_x86_64.whl",
            ),
            ("wheel-cp312-macosx_arm64", f"nodehammer-{version}-cp312-abi3-macosx_13_0_arm64.whl"),
            ("macos-app-candidate-arm64-1", "Nodehammer.app.zip"),
            ("bench-linux", "bench.json"),
        ]:
            (self.root / folder).mkdir()
            (self.root / folder / filename).write_bytes(filename.encode())

    def request(self, endpoint, method="GET", payload=None, *, paginate=False):
        if method == "GET":
            if endpoint == "git/matching-refs/heads/macos-publish-lock":
                return [{"ref": "refs/heads/macos-publish-lock"}] if self.locked else []
            if endpoint == "releases?per_page=100" and paginate:
                return [copy.deepcopy(self.entry)] if self.entry else []
            if endpoint == f"commits/tags/{self.tag}":
                return {"sha": self.commit}
            self.assertEqual(endpoint, "releases/54")
            return copy.deepcopy(self.entry)
        if self.entry:
            self.assertTrue(self.entry["draft"], "Attempted to edit a published release")
        self.writes.append((method, endpoint, payload))
        if method == "DELETE":
            self.entry["assets"].remove(
                next(a for a in self.entry["assets"] if endpoint == f"releases/assets/{a['id']}")
            )
            return None
        if method == "POST" and endpoint == "releases/generate-notes":
            self.assertEqual(payload["previous_tag_name"], "v0.3.0")
            return {"body": "Generated notes"}
        if method == "POST" and endpoint == "releases":
            self.assertIsNone(self.entry)
            self.assertTrue(payload["draft"])
            self.entry = dict(payload, id=54, assets=[])
        else:
            self.assertEqual((method, endpoint), ("PATCH", "releases/54"))
            self.assertEqual(len(self.entry["assets"]), 10)
            self.entry.update(payload)
        return copy.deepcopy(self.entry)

    def upload(self, release_id, path):
        self.assertEqual(release_id, 54)
        self.assertTrue(self.entry["draft"])
        self.assertNotIn(path.name, project.assets(self.entry))
        self.writes.append(("upload", path.name, None))
        asset = {
            "id": len(self.writes),
            "name": path.name,
            "size": path.stat().st_size,
            "digest": "sha256:" + project.sha256(path),
            "state": "uploaded",
        }
        self.entry["assets"].append(asset)
        if path.name == self.failed_upload:
            asset.update(state="starter", size=0, digest=None)
            raise OSError("interrupted upload")
        return asset

    def stage(self):
        return project.stage(self.tag, self.commit, self.root)

    def test_stable_inventory_and_unchanged_retry(self):
        self.fixtures()
        result = self.stage()
        self.assertTrue(self.entry["draft"])
        self.assertFalse(self.entry["prerelease"])
        self.assertEqual(self.entry["body"], "Generated notes")
        self.assertIn("v[0-9]*", self.describe.call_args.args[0])
        self.assertEqual(result["commit"], self.commit)
        self.assertEqual(result["tag"], self.tag)
        self.assertEqual(result["release_id"], 54)
        self.assertEqual(len(result["assets"]), 10)
        self.assertNotIn("Nodehammer.app.zip", result["assets"])
        self.assertNotIn("bench.json", result["assets"])
        self.assertEqual(
            result["assets"],
            {
                asset["name"]: asset["digest"].removeprefix("sha256:")
                for asset in self.entry["assets"]
            },
        )
        self.writes.clear()
        self.assertEqual(self.stage(), result)
        self.assertEqual(self.writes, [])

    def test_interrupted_rc_resumes_and_only_publishes_once(self):
        self.tag += "rc1"
        self.fixtures()
        self.failed_upload = "nodehammer-wasm32.tar.gz"
        with self.assertRaisesRegex(OSError, "interrupted upload"):
            self.stage()
        self.assertTrue(self.entry["draft"])
        self.assertTrue(self.entry["prerelease"])
        self.failed_upload = None
        self.assertIsNone(self.stage())
        self.assertEqual(
            self.writes[-1],
            ("PATCH", "releases/54", {"draft": False, "prerelease": True, "make_latest": "false"}),
        )
        self.assertEqual(sum(method == "upload" for method, *_ in self.writes), 11)
        self.writes.clear()
        self.assertIsNone(self.stage())
        self.assertEqual(self.writes, [])

    def test_do_not_create_stable_draft_during_mac_publication(self):
        self.fixtures()
        self.locked = True
        with self.assertRaisesRegex(ValueError, "publisher"):
            self.stage()
        self.assertEqual(self.writes, [])

    def test_rebuild_only_refreshes_changed_files_until_mac_staging(self):
        self.fixtures()
        result = self.stage()
        self.writes.clear()
        archive = self.root / "nodehammer-wasm32/nodehammer-wasm32.tar.gz"
        archive.write_bytes(b"rebuilt")
        self.locked = True
        with self.assertRaisesRegex(ValueError, "publisher"):
            self.stage()
        self.assertEqual(self.writes, [])
        self.locked = False
        updated = self.stage()
        self.assertNotEqual(result, updated)
        self.assertEqual([op for op, *_ in self.writes], ["DELETE", "upload"])
        self.writes.clear()
        self.entry["assets"].append({"name": "macos-build.json"})
        self.assertEqual(self.stage(), updated)
        archive.write_bytes(b"changed")
        with self.assertRaisesRegex(ValueError, "Mac release preparation"):
            self.stage()
        self.assertEqual(self.writes, [])

    def test_bad_release_or_input_stops_before_upload(self):
        self.fixtures()
        with self.assertRaisesRegex(ValueError, "no longer points"):
            project.stage(self.tag, "b" * 40, self.root)
        with self.assertRaisesRegex(ValueError, "project tag"):
            project.stage("macos-build-94", self.commit, self.root)
        (self.root / "sdist/unrelated").write_bytes(b"unexpected")
        with self.assertRaisesRegex(ValueError, "exactly one"):
            self.stage()
        self.assertEqual(self.writes, [])

    def test_workflow_inventory_and_repository_guard(self):
        output = self.root / "outputs"
        env = {
            "GITHUB_REPOSITORY": project.REPO,
            "GITHUB_EVENT_NAME": "push",
            "GITHUB_REF_TYPE": "tag",
            "GITHUB_REF_NAME": self.tag,
            "GITHUB_SHA": self.commit,
            "GITHUB_OUTPUT": str(output),
            "RUNNER_TEMP": str(self.root),
        }
        with (
            patch.dict(os.environ, env),
            patch.object(project, "stage", return_value={"id": 54}) as stage,
        ):
            project.main()
            path = self.root / "project-release-assets.json"
            self.assertEqual(output.read_text(), f"inventory={path}\n")
            self.assertEqual(json.loads(path.read_text()), {"id": 54})
            os.environ["GITHUB_REPOSITORY"] = "fork/nodehammer"
            with self.assertRaisesRegex(ValueError, "Expected a tag push"):
                project.main()
            stage.assert_called_once_with(self.tag, self.commit, Path("artifacts"))

    def test_corrupt_rc_upload_does_not_publish(self):
        self.tag += "rc2"
        self.fixtures()
        original = self.upload

        def corrupt(*args):
            original(*args)["digest"] = "sha256:" + "0" * 64

        with (
            patch.object(project, "upload", side_effect=corrupt),
            self.assertRaisesRegex(ValueError, "corrupt project assets"),
        ):
            self.stage()
        self.assertTrue(self.entry["draft"])

    def test_published_while_uploading(self):
        self.fixtures()
        original = self.upload

        def publish_early(*args):
            original(*args)
            self.entry["draft"] = False

        with (
            patch.object(project, "upload", side_effect=publish_early),
            self.assertRaisesRegex(ValueError, "release state"),
        ):
            self.stage()
        self.assertEqual(len(self.entry["assets"]), 1)


class Api(unittest.TestCase):
    @patch("subprocess.check_output")
    def test_pagination_for_releases_and_actions(self, command):
        command.return_value = json.dumps([[1], [2, 3]]).encode()
        self.assertEqual(project.releases(), [1, 2, 3])
        self.assertIn("--slurp", command.call_args.args[0])
        command.return_value = json.dumps([{"workflow_runs": [1]}, {"workflow_runs": [2]}]).encode()
        self.assertEqual(project.api("actions/runs", paginate=True), [1, 2])
        command.return_value = json.dumps([{"jobs": [3]}, {"jobs": [4]}]).encode()
        self.assertEqual(project.api("actions/runs/17/jobs", paginate=True), [3, 4])


if __name__ == "__main__":
    unittest.main()
