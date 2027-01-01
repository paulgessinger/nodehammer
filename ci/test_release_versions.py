"""Mac build tags must never change the native, WASM or Python package versions."""

import os
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


class ReleaseVersions(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.repo = Path(temp.name)
        for name in ("cmake/Version.cmake", "pyproject.toml", "packaging/web/pyproject.toml"):
            (self.repo / name).parent.mkdir(exist_ok=True, parents=True)
            shutil.copyfile(ROOT / name, self.repo / name)
        (self.repo / "version.cmake").write_text(
            'include(cmake/Version.cmake)\nfile(WRITE version.txt "${NODEHAMMER_VERSION}")\n'
        )
        self.command("git", "init", "-q")
        self.command("git", "config", "user.name", "Release test")
        self.command("git", "config", "user.email", "test@example.invalid")
        self.command("git", "add", ".")

    def command(self, *args, cwd="."):
        return subprocess.check_output(
            args,
            text=True,
            cwd=self.repo / cwd,
            env={**os.environ, "GIT_CONFIG_GLOBAL": os.devnull, "GIT_CONFIG_NOSYSTEM": "1"},
        ).strip()

    def versions(self):
        self.command("cmake", "-P", "version.cmake")
        native = (self.repo / "version.txt").read_text()
        wheels = [
            self.command(sys.executable, "-m", "setuptools_scm", cwd=path).splitlines()[-1]
            for path in (".", "packaging/web")
        ]
        self.assertEqual(*wheels)
        return native, wheels[0]

    def test_mac_tags_leave_project_versions_unchanged(self):
        for number, tag in enumerate(("v0.3.0", None, "v0.4.0rc1", "v0.4.0"), start=41):
            with self.subTest(tag=tag):
                self.command("git", "commit", "-qm", f"Commit {number}", "--allow-empty")
                if tag:
                    self.command("git", "tag", tag)
                before = self.versions()
                if tag:
                    self.assertEqual(before, (tag[1:], tag[1:]))
                else:
                    self.assertRegex(before[0], r"^0\.3\.0-1-g[0-9a-f]+$")
                    self.assertRegex(before[1], r"^0\.3\.0\.post1\.dev1\+g[0-9a-f]+$")
                # An annotated Mac tag wins over a lightweight project tag without --match.
                self.command("git", "tag", "-am", "Mac release", f"macos-build-{number}")
                self.assertEqual(self.versions(), before)
