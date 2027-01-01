"""Check the built app as Finder sees it, without opening a window."""

from __future__ import annotations

import argparse
import os
import plistlib
import subprocess
import sys
from pathlib import Path

FEED = "https://raw.githubusercontent.com/paulgessinger/nodehammer/appcast/appcast.xml"


def check_sparkle(contents: Path, executable: Path, expected_version: str | None) -> None:
    framework = contents / "Frameworks/Sparkle.framework"
    current = framework / "Versions/Current"
    if not current.is_symlink() or not current.resolve().is_relative_to(framework.resolve()):
        sys.exit("Missing or external Sparkle framework version")
    info = plistlib.loads((current / "Resources/Info.plist").read_bytes())
    if info["CFBundleIdentifier"] != "org.sparkle-project.Sparkle":
        sys.exit("Unexpected updater framework identifier")
    if expected_version and info["CFBundleShortVersionString"] != expected_version:
        sys.exit(f"Expected Sparkle {expected_version}, found {info['CFBundleShortVersionString']}")
    libraries = subprocess.check_output(["otool", "-L", executable], text=True)
    if f"@rpath/Sparkle.framework/Versions/{current.resolve().name}/Sparkle " not in libraries:
        sys.exit("App is not linked to the embedded Sparkle framework")
    for name in (
        "Sparkle",
        "Autoupdate",
        "Updater.app/Contents/MacOS/Updater",
        "XPCServices/Installer.xpc/Contents/MacOS/Installer",
        "XPCServices/Downloader.xpc/Contents/MacOS/Downloader",
    ):
        path = current / name
        if not path.is_file() or not os.access(path, os.X_OK):
            sys.exit(f"Missing or non-executable Sparkle component: {path}")
    if not (contents / "Resources/Sparkle-LICENSE").stat().st_size:
        sys.exit("Empty Sparkle license")


def check_macho(executable: Path, arch: str, minimum_os: str) -> None:
    actual = subprocess.check_output(["lipo", "-archs", executable], text=True).strip()
    if actual != arch:
        sys.exit(f"Expected architecture {arch}, got {actual}")

    # Verbose load commands name the platform and expose LC_RPATH as well as
    # the linked libraries. An absolute build-machine runpath can survive even
    # when all library names look portable.
    commands = subprocess.check_output(["otool", "-lv", executable], text=True)
    fields = {"platform": [], "minos": [], "path": [], "name": []}
    for line in commands.splitlines():
        key, _, value = line.strip().partition(" ")
        if key in fields:
            fields[key].append(value.rsplit(" (offset ", 1)[0])

    runpath = "@executable_path/../Frameworks"
    for key, value in (("platform", "MACOS"), ("minos", minimum_os), ("path", runpath)):
        if fields[key] != [value]:
            sys.exit(f"Mach-O {key}: expected {value!r}, got {fields[key]!r}")

    frameworks = executable.parent.parent.resolve() / "Frameworks"
    if not fields["name"]:
        sys.exit("No Mach-O dependencies found")
    for name in fields["name"]:
        if name.startswith(("/System/Library/", "/usr/lib/")) and ".." not in Path(name).parts:
            continue
        if name.startswith("@rpath/"):
            library = (frameworks / name.removeprefix("@rpath/")).resolve()
            if library.is_relative_to(frameworks) and library.is_file():
                continue
        sys.exit(f"External or missing Mach-O dependency: {name}")


def check(app: Path, version: str, arch=None, minimum_os=None, sparkle_version=None) -> None:
    contents = app / "Contents"
    info = plistlib.loads((contents / "Info.plist").read_bytes())
    expected = {
        "CFBundlePackageType": "APPL",
        "CFBundleIdentifier": "com.paulgessinger.nodehammer",
        "CFBundleExecutable": "Nodehammer",
        "CFBundleShortVersionString": version,
        "CFBundleIconName": "nodehammer",
        "SUFeedURL": FEED,
        "SURequireSignedFeed": True,
        "SURequireFeedBundleIdentifier": True,
        "SUVerifyUpdateBeforeExtraction": True,
        "SUAllowsPackageUpdates": False,
        "SUEnableAutomaticChecks": True,
        "SUScheduledCheckInterval": 86400,
    }
    if "SUPublicEDKey" in info:
        sys.exit("Development builds and CI candidates must have updates disabled")
    if minimum_os is not None:
        expected["LSMinimumSystemVersion"] = minimum_os
    for key, value in expected.items():
        if info.get(key) != value:
            sys.exit(f"{key}: expected {value!r}, got {info.get(key)!r}")

    executable = contents / "MacOS" / info["CFBundleExecutable"]
    if not executable.is_file() or not os.access(executable, os.X_OK):
        sys.exit(f"Missing or non-executable app binary: {executable}")
    check_sparkle(contents, executable, sparkle_version)
    if arch is not None and minimum_os is not None:
        check_macho(executable, arch, minimum_os)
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

    subprocess.run(["codesign", "--verify", "--deep", "--strict", app], check=True)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("app", type=Path)
    parser.add_argument("version")
    parser.add_argument("--arch")
    parser.add_argument("--minimum-os")
    parser.add_argument("--sparkle-version")
    args = parser.parse_args()
    if bool(args.arch) != bool(args.minimum_os):
        parser.error("candidate checks require both --arch and --minimum-os")
    check(args.app, args.version, args.arch, args.minimum_os, args.sparkle_version)
