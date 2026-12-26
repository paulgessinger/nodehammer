"""Check both sides of the viewer's JavaScript module boundary."""

from pathlib import Path
import unittest
from unittest.mock import patch

from scripts import check_wasm_module_linkage as linkage


class HostProperties(unittest.TestCase):
    def test_event_callbacks_are_host_assignments(self):
        page = Path(__file__).resolve().parents[1] / "web" / "index.html"
        with patch.object(linkage, "HOST_PAGE", page):
            names = linkage.host_provided()
        self.assertTrue({"openEventFile", "releaseEvents", "seekEvent", "liveEventAction"} <= names)
        self.assertTrue({"ccall", "_malloc", "_free", "HEAPU8"}.isdisjoint(names))

    def test_reading_a_missing_callback_cannot_satisfy_linkage(self):
        with patch.object(linkage, "HOST_PAGE") as page:
            page.read_text.return_value = """
                Module.openEventFile(file);
                if (module.seekEvent === undefined) return;
                module['releaseEvents'] = release;
                Module['liveEventAction']('next');
            """
            self.assertEqual(linkage.host_provided(), {"releaseEvents"})
