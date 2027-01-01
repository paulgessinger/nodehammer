"""Exercise the publisher against disposable Git refs and offline Actions fixtures."""

import hashlib
import io
import json
import os
import subprocess
import sys
import tempfile
import unittest
import zipfile
from pathlib import Path
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "scripts"))
import macos_github as repo


class RemoteRefs(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.origin = Path(tmp.name) / "origin.git"
        local = Path(tmp.name) / "publisher.git"
        self.enterContext(patch.object(repo, "ROOT", local))
        env = {key: value for key, value in os.environ.items() if not key.startswith("GIT_")}
        env.update(
            {
                "GIT_CONFIG_GLOBAL": os.devnull,
                "GIT_CONFIG_NOSYSTEM": "1",
                "GIT_ALLOW_PROTOCOL": "file",
                "GIT_AUTHOR_NAME": "Mac test",
                "GIT_AUTHOR_EMAIL": "test@example.invalid",
                "GIT_COMMITTER_NAME": "Mac test",
                "GIT_COMMITTER_EMAIL": "test@example.invalid",
            }
        )
        self.enterContext(patch.dict(os.environ, env, clear=True))
        for path in (local, self.origin):
            subprocess.run(["git", "init", "--bare", "-q", "-b", "main", path], check=True)
        self.public = None
        run = subprocess.check_output

        def offline(args, **kwargs):
            if args[0] == "curl":
                self.assertEqual(args[-1], repo.PUBLIC_FEED)
                return self.public
            self.assertEqual(args[0], "git")
            return run(args, stderr=subprocess.PIPE, **kwargs)

        self.enterContext(patch.object(subprocess, "check_output", side_effect=offline))
        repo.git("remote", "add", "origin", str(self.origin))
        self.main = repo.snapshot({}, "Base")
        repo.git("push", "origin", f"{self.main}:refs/heads/main")

    def remote(self, *args):
        return repo.git("--git-dir", self.origin, *args)

    def test_lock_excludes_a_second_publisher_and_cleans_up_on_failure(self):
        with self.assertRaisesRegex(RuntimeError, "interrupted"), repo.publish_lock():
            owner = self.remote("rev-parse", repo.LOCK)
            with self.assertRaises(subprocess.CalledProcessError), repo.publish_lock():
                self.fail("Two publishers acquired the lock")
            self.assertEqual(self.remote("rev-parse", repo.LOCK), owner)
            raise RuntimeError("interrupted")
        self.assertFalse(repo.git("ls-remote", "origin", repo.LOCK))

    def test_cleanup_cannot_delete_a_replacement_lock(self):
        with self.assertRaises(subprocess.CalledProcessError), repo.publish_lock():
            self.remote("update-ref", repo.LOCK, self.main)
        self.assertEqual(self.remote("rev-parse", repo.LOCK), self.main)

    def test_feed_fast_forward_retry_and_conflict(self):
        self.enterContext(patch.object(repo.time, "sleep"))
        old = b"<rss>41</rss>\n"
        new = b"<rss>42</rss>\n"
        # The branch advances before the public CDN catches up.
        with self.assertRaisesRegex(ValueError, "propagated"):
            repo.advance_feed(None, old, "v0.3.0")
        tip = repo.refs()[repo.BRANCH]
        self.assertEqual(repo.current_feed(tip), old)
        self.public = old
        repo.advance_feed(tip, old, "v0.3.0")
        self.assertEqual(repo.refs()[repo.BRANCH], tip)
        self.public = new
        repo.advance_feed(tip, new, "macos-build-42")
        updated = repo.refs()[repo.BRANCH]
        self.assertEqual(repo.git("rev-parse", f"{updated}^"), tip)
        with self.assertRaises(subprocess.CalledProcessError):
            repo.advance_feed(tip, b"concurrent feed", "macos-build-43")
        self.assertEqual(repo.current_feed(repo.refs()[repo.BRANCH]), new)

    def test_remote_tags_are_peeled_to_commits_and_stable_versions_are_historical(self):
        # Only origin has these objects until the publisher fetches the history.
        with patch.object(repo, "ROOT", self.origin):
            rc = repo.snapshot({}, "Release candidate", self.main)
            stable = repo.snapshot({}, "Stable", rc)
        self.remote("update-ref", "refs/heads/main", stable)
        self.remote("tag", "-am", "Project release", "v0.3.0", self.main)
        self.remote("tag", "-am", "Mac build", "macos-build-42", rc)
        self.remote("tag", "v0.4.0rc1", rc)
        self.remote("tag", "v0.4.0", stable)
        remote = repo.refs()
        self.assertEqual(remote["refs/tags/v0.3.0"], self.main)
        self.assertEqual(remote["refs/tags/macos-build-42"], rc)
        repo.fetch_history(remote)
        self.assertFalse(repo.git("tag", "--list"))
        self.assertEqual(repo.git("rev-parse", "refs/remotes/origin/main"), self.main)
        self.assertTrue(repo.ancestor(rc, stable))
        self.assertFalse(repo.ancestor(stable, rc))
        self.assertEqual(repo.stable_version(remote, rc), "0.3.0")
        self.assertEqual(repo.stable_version(remote, stable), "0.4.0")


class Actions(unittest.TestCase):
    sha = "a" * 40
    candidate = "macos-app-candidate-arm64-2"

    def setUp(self):
        self.files = {"manifest.json": b"{}", "Nodehammer.app.zip": b"app"}
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.work = Path(tmp.name)
        self.api = self.enterContext(patch.object(repo.gh, "api"))
        self.push = {
            "id": 17,
            "head_sha": self.sha,
            "head_branch": "main",
            "event": "push",
            "path": ".github/workflows/ci.yml",
            "status": "completed",
            "conclusion": "success",
            "repository": {"full_name": repo.REPOSITORY},
            "head_repository": {"full_name": repo.REPOSITORY},
        }
        self.mac = {
            "name": "nodehammer-macos-aarch64 + wheel cp312-macosx_arm64 (macos-26, native)",
            "status": "completed",
            "conclusion": "success",
            "run_attempt": 1,
        }
        self.gate = dict(self.mac, name="CI gate")
        self.stage = dict(self.mac, name="Stage project release")

    def test_rejects_an_unexpected_push_remote_or_a_dirty_checkout(self):
        origin = f"git@github.com:{repo.REPOSITORY}.git"
        with patch.object(repo, "git", side_effect=["", "false", origin, origin]):
            repo.check_checkout()
        for answers in (["changes"], ["", "true"], ["", "false", origin, "another/repo"]):
            with patch.object(repo, "git", side_effect=answers), self.assertRaises(ValueError):
                repo.check_checkout()

    def test_selects_the_requested_push_among_runs_at_same_commit(self):
        tag = "v0.3.0"
        tag_run = dict(self.push, id=21, head_branch=tag)
        runs = {"workflow_runs": [self.push, tag_run]}
        self.api.side_effect = [runs, [self.mac, self.gate, self.stage], runs, [self.mac], runs]
        self.assertEqual(repo.ci_run(tag, self.sha, None), repo.CiRun(21, self.sha, 1, 1))
        self.assertIn(f"status=completed&head_sha={self.sha}", self.api.call_args_list[0].args[0])
        self.assertEqual(repo.ci_run("main", None, None), repo.CiRun(17, self.sha, 1))
        self.assertIn("status=success&branch=main", self.api.call_args_list[2].args[0])
        with self.assertRaises(ValueError):
            repo.ci_run("v0.4.0", self.sha, None)

    def test_partial_rerun_uses_each_producer_attempt_despite_pypi_failure(self):
        tag = "v0.3.0"
        run = dict(self.push, head_branch=tag, conclusion="failure", run_attempt=3)
        jobs = [
            dict(self.mac, name="Publish to PyPI", run_attempt=3, conclusion="failure"),
            dict(self.stage, run_attempt=2),
            dict(self.stage, conclusion="failure"),
            self.gate,
            self.mac,
        ]
        self.api.side_effect = [run, jobs]
        self.assertEqual(repo.ci_run(tag, self.sha, 17), repo.CiRun(17, self.sha, 1, 2))
        self.api.assert_called_with("actions/runs/17/jobs?filter=all&per_page=100", paginate=True)
        for job in (self.mac, self.stage, self.gate):
            for result in ("failure", "skipped", "cancelled"):
                self.api.side_effect = [run, [*jobs, dict(job, run_attempt=3, conclusion=result)]]
                with self.subTest(job=job, result=result), self.assertRaises(ValueError):
                    repo.ci_run(tag, self.sha, 17)

    def test_full_rerun_requires_latest_producers_even_when_older_uploads_exist(self):
        jobs = [self.mac, dict(self.mac, run_attempt=2)]
        self.api.side_effect = [dict(self.push, run_attempt=2), jobs]
        self.assertEqual(repo.ci_run("main", None, 17), repo.CiRun(17, self.sha, 2))
        for invalid in ([], [self.mac, self.mac], [dict(self.mac, status="in_progress")]):
            self.api.side_effect = [self.push, invalid]
            with self.assertRaises(ValueError):
                repo.ci_run("main", None, 17)

    def test_explicit_run_id_cannot_bypass_provenance_checks(self):
        self.api.side_effect = [self.push, [self.mac]]
        self.assertEqual(repo.ci_run("main", self.sha, 17), repo.CiRun(17, self.sha, 1))
        self.api.assert_any_call("actions/runs/17")
        self.api.side_effect = None
        for key, value in (
            ("event", "pull_request"),
            ("status", "in_progress"),
            ("conclusion", "failure"),
            ("path", ".github/workflows/other.yml"),
            ("head_branch", "feature"),
            ("repository", {"full_name": "other/repo"}),
            ("head_repository", None),
            ("head_repository", {"full_name": "fork/repo"}),
            ("head_sha", "b" * 40),
        ):
            with self.subTest(key=key, value=value), self.assertRaises(ValueError):
                self.api.return_value = {**self.push, key: value}
                repo.ci_run("main", self.sha, 17)

    def download(self, files, folder, bad_digest=False):
        archive = io.BytesIO()
        with zipfile.ZipFile(archive, "w") as bundle:
            for name, data in files.items():
                bundle.writestr(name, data)
        data = archive.getvalue()
        digest = hashlib.sha256(data).hexdigest()
        self.api.return_value = [
            {
                "id": 25,
                "name": self.candidate,
                "expired": False,
                "digest": "bad" if bad_digest else f"sha256:{digest}",
                "archive_download_url": "https://example.invalid/ignored",
            }
        ]

        def fetch(args, *, stdout, check):
            self.assertTrue(check)
            self.assertEqual(
                args,
                [
                    "gh",
                    "api",
                    "--hostname",
                    "github.com",
                    f"repos/{repo.REPOSITORY}/actions/artifacts/25/zip",
                ],
            )
            stdout.write(data)

        with patch.object(subprocess, "run", side_effect=fetch):
            repo.artifact(17, self.candidate, folder, set(self.files))

    def test_artifact_comes_from_fixed_repository_and_exact_run(self):
        folder = self.work / "candidate"
        self.download(self.files, folder)
        self.api.assert_called_once_with(
            f"actions/runs/17/artifacts?name={self.candidate}", paginate=True
        )
        for name, content in self.files.items():
            self.assertEqual((folder / name).read_bytes(), content)

    def test_rejects_expired_or_ambiguous_artifacts_before_downloading(self):
        item = {"name": self.candidate, "expired": False}
        for items in ([], [dict(item, expired=True)], [item, item]):
            self.api.return_value = items
            with patch.object(subprocess, "run") as fetch, self.assertRaises(ValueError):
                repo.artifact(17, self.candidate, self.work / "candidate", set(self.files))
            fetch.assert_not_called()

    def test_rejects_bad_digest_missing_or_extra_archive_members(self):
        for name, files in (
            ("digest", self.files),
            ("missing", {"manifest.json": b"{}"}),
            ("extra", {**self.files, "../outside": b"unexpected"}),
        ):
            folder = self.work / name
            with self.subTest(name=name), self.assertRaises(ValueError):
                self.download(files, folder, bad_digest=name == "digest")
            self.assertFalse((folder / "manifest.json").exists())
            self.assertFalse((self.work / "outside").exists())

    def test_project_inventory_belongs_to_this_tag_commit_and_draft(self):
        record = {
            "tag": "v0.3.0",
            "commit": self.sha,
            "release_id": 25,
            "assets": {"cli": "b" * 64},
        }

        def inventory(run, name, folder, names):
            self.assertEqual((run, name), (17, "project-release-assets-2"))
            self.assertEqual(names, {"project-release-assets.json"})
            folder.mkdir(exist_ok=True)
            (folder / "project-release-assets.json").write_text(json.dumps(record))

        def assets():
            return repo.project_assets(
                repo.CiRun(17, self.sha, 1, 2), "v0.3.0", self.sha, 25, self.work
            )

        with patch.object(repo, "artifact", side_effect=inventory):
            self.assertEqual(assets(), record["assets"])
            for change in (
                {"tag": "v0.4.0"},
                {"commit": "c" * 40},
                {"release_id": 26},
                {"assets": {}},
                {"assets": {"cli": "invalid"}},
            ):
                with (
                    self.subTest(change=change),
                    patch.dict(record, change),
                    self.assertRaises(ValueError),
                ):
                    assets()


if __name__ == "__main__":
    unittest.main()
