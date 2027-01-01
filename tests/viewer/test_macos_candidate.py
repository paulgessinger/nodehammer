"""Reject stale or non-standalone web assets before ad hoc signing."""

import json
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "scripts"))
from package_macos_app import NOTICES, RUNTIME_FILES, check_runtime


class CandidateRuntime(unittest.TestCase):
    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.web = Path(directory.name)
        for name in (*RUNTIME_FILES, NOTICES):
            (self.web / name).write_bytes(b"payload")
        self.version = "0.4.0-12-g12345678"
        self.schema = 4
        (self.web / "nh_runtime.json").write_text(
            json.dumps({"version": self.version, "schema": self.schema})
        )

    def test_same_project_version_requires_same_build_and_schema(self):
        check_runtime(self.web, self.version, self.schema)
        with self.assertRaisesRegex(ValueError, "expected schema"):
            check_runtime(self.web, "0.4.0-13-g23456789", self.schema)
        with self.assertRaisesRegex(ValueError, "expected schema"):
            check_runtime(self.web, self.version, self.schema + 1)
        (self.web / "nh_runtime.json").write_text(
            json.dumps({"version": self.version, "schema": float(self.schema)})
        )
        with self.assertRaisesRegex(ValueError, "expected schema"):
            check_runtime(self.web, self.version, self.schema)

    def test_incomplete_or_linked_files(self):
        worker = self.web / "nodehammer-compute.wasm"
        worker.write_bytes(b"")
        with self.assertRaisesRegex(ValueError, worker.name):
            check_runtime(self.web, self.version, self.schema)
        worker.unlink()
        with self.assertRaisesRegex(ValueError, worker.name):
            check_runtime(self.web, self.version, self.schema)
        worker.symlink_to("nodehammer-wgpu.wasm")
        with self.assertRaisesRegex(ValueError, worker.name):
            check_runtime(self.web, self.version, self.schema)

    def test_published_site_is_not_a_standalone_runtime(self):
        (self.web / "nh_manifest.json").write_text("{}")
        with self.assertRaisesRegex(ValueError, "nh_manifest.json"):
            check_runtime(self.web, self.version, self.schema)


if __name__ == "__main__":
    unittest.main()
