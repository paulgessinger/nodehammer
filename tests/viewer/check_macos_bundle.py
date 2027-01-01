"""Check the built app as Finder sees it, without opening a window."""

import os
import plistlib
import subprocess
import sys
from pathlib import Path


def check(app: Path, version: str) -> None:
    contents = app / "Contents"
    info = plistlib.loads((contents / "Info.plist").read_bytes())
    expected = {
        "CFBundlePackageType": "APPL",
        "CFBundleIdentifier": "com.paulgessinger.nodehammer",
        "CFBundleExecutable": "Nodehammer",
        "CFBundleShortVersionString": version,
        "CFBundleIconName": "nodehammer",
    }
    for key, value in expected.items():
        if info.get(key) != value:
            sys.exit(f"{key}: expected {value!r}, got {info.get(key)!r}")

    executable = contents / "MacOS" / info["CFBundleExecutable"]
    if not executable.is_file() or not os.access(executable, os.X_OK):
        sys.exit(f"Missing or non-executable app binary: {executable}")
    if info["CFBundleIconFile"] not in ("nodehammer", "nodehammer.icns"):
        sys.exit(f"Unexpected fallback app icon: {info['CFBundleIconFile']}")
    for resource in ("Assets.car", "nodehammer.icns"):
        path = contents / "Resources" / resource
        if not path.is_file() or not path.stat().st_size:
            sys.exit(f"Missing or empty icon resource: {path}")

    # Finder needs both an exported extension and a handler for its type.
    handlers = {
        uti
        for document in info["CFBundleDocumentTypes"]
        if document["CFBundleTypeRole"] in ("Viewer", "Editor")
        for uti in document["LSItemContentTypes"]
    }
    exported = {}
    for declaration in info["UTExportedTypeDeclarations"]:
        extensions = declaration["UTTypeTagSpecification"]["public.filename-extension"]
        if isinstance(extensions, str):
            extensions = [extensions]
        exported[declaration["UTTypeIdentifier"]] = set(extensions)
    types = {f"{info['CFBundleIdentifier']}.{ext}": {ext} for ext in ("nhproj", "nhb", "nhe")}
    if exported != types or handlers != types.keys():
        sys.exit(f"Unexpected document associations: {exported=}, {handlers=}")

    subprocess.run(["codesign", "--verify", "--strict", app], check=True)


if __name__ == "__main__":
    check(Path(sys.argv[1]), sys.argv[2])
