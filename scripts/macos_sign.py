"""Verify a Nodehammer candidate and turn a staged copy into a notarized disk image."""

from __future__ import annotations

import base64
import hashlib
import json
import os
import plistlib
import re
import shutil
import stat
import subprocess
import sys
import tempfile
import zipfile
from pathlib import Path

from macos_updates import BUNDLE_ID, CONFIG, VERSION
from package_macos_app import ARCH, NOTICES, ROOT, check_runtime

IDENTITY = "Developer ID Application: Paul Gessinger (ZHKJ4NHK6F)"
REQUIREMENT = f'-R=anchor apple generic and certificate leaf[subject.CN] = "{IDENTITY}"'
FRAMEWORK = Path("Contents/Frameworks/Sparkle.framework")


def _run(*args, **kwargs):
    return subprocess.run(args, check=True, **kwargs)


def _public_key() -> str:
    key = (CONFIG / "sparkle-ed25519.pub").read_text().strip()
    if len(base64.b64decode(key, validate=True)) != 32:
        raise ValueError("Invalid Nodehammer Sparkle public key")
    return key


def _extract(archive: zipfile.ZipFile, payload: Path) -> Path:
    """Extract only the app. Restore framework links last, never write through one."""
    app = payload / "Nodehammer.app"
    links = []
    for entry in archive.infolist():
        path = Path(entry.filename)
        if ".." in path.parts or path.is_absolute() or entry.orig_filename != entry.filename:
            raise ValueError(f"Unsafe candidate path: {entry.filename}")
        if path.parts[:1] == ("__MACOSX",):
            # ditto resource forks are unnecessary for the signed app.
            continue
        if path.parts[:1] != (app.name,):
            raise ValueError(f"Unexpected candidate entry: {entry.filename}")
        target = payload / path
        mode = entry.external_attr >> 16
        if stat.S_ISDIR(mode):
            target.mkdir(parents=True, exist_ok=True)
        elif stat.S_ISREG(mode):
            target.parent.mkdir(parents=True, exist_ok=True)
            with archive.open(entry) as src, target.open("xb") as dst:
                shutil.copyfileobj(src, dst)
            target.chmod(0o755 if mode & 0o111 else 0o644)
        elif stat.S_ISLNK(mode):
            if entry.file_size > 256:
                raise ValueError(f"Invalid candidate link: {path}")
            link = archive.read(entry).decode()
            if target == app / FRAMEWORK / "Versions/Current":
                allowed = re.fullmatch("[A-Z]", link)
            else:
                allowed = (
                    target.parent == app / FRAMEWORK and link == f"Versions/Current/{path.name}"
                )
            if not allowed:
                raise ValueError(f"Unexpected candidate link: {path} -> {link}")
            links.append((target, link))
        else:
            raise ValueError(f"Unexpected file type in candidate: {path}")
    for target, link in links:
        target.symlink_to(link)
    return app


def _stage(candidate: Path, payload: Path, expected: dict | None = None) -> dict:
    metadata = candidate / "manifest.json"
    archive = candidate / "Nodehammer.app.zip"
    if any(p.is_symlink() or not p.is_file() for p in (metadata, archive)):
        raise ValueError(f"Expected a candidate directory with manifest.json and {archive.name}")
    manifest = json.loads(metadata.read_bytes())
    if expected is not None and manifest != expected:
        raise ValueError("The candidate changed after verification")
    minimum_os = (CONFIG / "deployment-target.txt").read_text().strip()
    sparkle_version = json.loads((CONFIG / "sparkle.json").read_bytes())["version"]
    if (
        not isinstance(manifest, dict)
        or manifest.get("dirty") is not False
        or manifest.get("archive") != archive.name
        or manifest.get("architecture") != ARCH
        or manifest.get("minimum_macos") != minimum_os
        or not isinstance(manifest.get("commit"), str)
        or not re.fullmatch("[0-9a-f]{40}", manifest["commit"])
        or type(manifest.get("web_schema")) is not int
        or not re.fullmatch(VERSION, str(manifest.get("short_version")))
        or manifest["short_version"] == "0.0.0"
        or manifest.get("sparkle_version") != sparkle_version
        or not isinstance(manifest.get("version"), str)
        or not manifest["version"]
    ):
        raise ValueError("Expected a clean Release candidate with valid build metadata")

    with archive.open("rb") as stream:
        if hashlib.file_digest(stream, "sha256").hexdigest() != manifest.get("sha256"):
            raise ValueError("Candidate ZIP SHA-256 mismatch")
        stream.seek(0)
        with zipfile.ZipFile(stream) as bundle:
            app = _extract(bundle, payload)

    contents = app / "Contents"
    info = plistlib.loads((contents / "Info.plist").read_bytes())
    for key, value in {
        "CFBundleVersion": "1",
        "NHSourceRevision": manifest["commit"],
        "NHVersion": manifest["version"],
        "NHWebRuntimeSchema": manifest["web_schema"],
    }.items():
        if info.get(key) != value:
            raise ValueError(f"Candidate {key} disagrees with its manifest or placeholder")
    resources = contents / "Resources"
    check_runtime(resources / "web", manifest["version"], manifest["web_schema"])
    if not all((resources / name).stat().st_size for name in ("LICENSE", NOTICES)):
        raise ValueError("Missing candidate licenses")
    if not any((resources / "licenses").glob("*/*")) or any(contents.rglob("*.xctest")):
        raise ValueError("Unexpected candidate contents")
    _run(
        sys.executable,
        ROOT / "tests/viewer/check_macos_bundle.py",
        app,
        manifest["short_version"],
        "--arch",
        ARCH,
        "--minimum-os",
        minimum_os,
        "--sparkle-version",
        manifest["sparkle_version"],
    )
    return manifest


def verify_candidate(candidate: Path) -> dict:
    with tempfile.TemporaryDirectory() as work:
        return _stage(candidate, Path(work))


def stamp_app(app: Path, *, version: str, build: int) -> None:
    if type(build) is not int or build < 1 or not re.fullmatch(VERSION, version):
        raise ValueError("Expected a numeric project version and positive Mac build number")
    path = app / "Contents/Info.plist"
    info = plistlib.loads(path.read_bytes())
    # NHVersion identifies the source and must still match the embedded web runtime.
    info.update(
        CFBundleShortVersionString=version, CFBundleVersion=str(build), SUPublicEDKey=_public_key()
    )
    path.write_bytes(plistlib.dumps(info, sort_keys=False))


def _sign_app(app: Path) -> None:
    # See https://sparkle-project.org/documentation/sandboxing/#code-signing
    framework = app / FRAMEWORK
    current = framework / "Versions/Current"
    sign = ("codesign", "--force", "--timestamp", "--options", "runtime", "--sign", IDENTITY)
    _run(*sign, current / "XPCServices/Installer.xpc")
    _run(*sign, "--preserve-metadata=entitlements", current / "XPCServices/Downloader.xpc")
    _run(*sign, current / "Autoupdate")
    _run(*sign, current / "Updater.app")
    _run(*sign, framework)
    _run(*sign, app)
    _run("codesign", "--verify", "--strict", "--deep", REQUIREMENT, app)


def _notarize(image: Path) -> None:
    # Use the same 1Password item as MFlow. Only asc receives the private key.
    item = json.loads(
        subprocess.check_output(
            [
                "op",
                "item",
                "get",
                "App Store Connect",
                "--vault",
                "Private",
                "--format=json",
                "--cache=false",
            ]
        )
    )
    fields = {
        f["label"].lower().replace("_", "-").replace(" ", "-"): f.get("value")
        for f in item["fields"]
        if f.get("label")
    }
    if not all(fields.get(k) for k in ("key-id", "issuer-id", "private-key")):
        raise ValueError("App Store Connect in 1Password needs key-id, issuer-id and private-key")
    env = {k: v for k, v in os.environ.items() if not k.startswith("ASC_")}
    env.update(
        ASC_CONFIG_PATH=str(image.parent / "asc.json"),
        ASC_BYPASS_KEYCHAIN="true",
        ASC_STRICT_AUTH="true",
        ASC_KEY_ID=fields["key-id"].strip(),
        ASC_ISSUER_ID=fields["issuer-id"].strip(),
        ASC_PRIVATE_KEY=fields["private-key"].replace("\\n", "\n").strip() + "\n",
    )
    asc = ["asc", "--no-telemetry", "notarization"]
    response = subprocess.run(
        [*asc, "submit", "--file", image, "--wait", "--output", "json"],
        env=env,
        stdout=subprocess.PIPE,
        check=False,
    )
    if not response.stdout:
        response.check_returncode()
        raise ValueError("No response from the Apple notary service")
    data = json.loads(response.stdout)["data"]
    status = data["attributes"]["status"]
    print(f"Notarization {data['id']} - {status}", flush=True)
    if status in ("Invalid", "Rejected"):
        _run(*asc, "log", "--id", data["id"], "--fetch", env=env)
    response.check_returncode()
    if status != "Accepted":
        raise ValueError(f"Notarization was not accepted ({status})")


def verify_dmg(image: Path, *, version: str, build: int, commit: str) -> None:
    _run("xcrun", "stapler", "validate", image)
    _run("codesign", "--verify", "--strict", REQUIREMENT, image)
    _run("spctl", "--assess", "--type", "open", "--context", "context:primary-signature", image)
    with tempfile.TemporaryDirectory() as work:
        mount = Path(work) / "mounted"
        mount.mkdir()
        _run("hdiutil", "attach", "-readonly", "-nobrowse", "-mountpoint", mount, image)
        try:
            if os.readlink(mount / "Applications") != "/Applications":
                raise ValueError("Invalid Applications shortcut in DMG")
            app = mount / "Nodehammer.app"
            if app.is_symlink() or not app.is_dir():
                raise ValueError("Missing Nodehammer.app in DMG")
            _run("codesign", "--verify", "--deep", "--strict", REQUIREMENT, app)
            _run("spctl", "--assess", "--type", "execute", app)
            info = plistlib.loads((app / "Contents/Info.plist").read_bytes())
            for key, value in {
                "CFBundleIdentifier": BUNDLE_ID,
                "CFBundleVersion": str(build),
                "CFBundleShortVersionString": version,
                "NHSourceRevision": commit,
                "SUPublicEDKey": _public_key(),
            }.items():
                if info.get(key) != value:
                    raise ValueError(f"Unexpected {key} in mounted Nodehammer.app")
            check_runtime(
                app / "Contents/Resources/web", info["NHVersion"], info["NHWebRuntimeSchema"]
            )
        finally:
            _run("hdiutil", "detach", mount)


def make_dmg(
    candidate: Path, output: Path, *, version: str, build: int, expected: dict | None = None
) -> None:
    """Keep the candidate intact. Expose only a fully verified, stapled DMG."""
    if output.exists() or output.is_symlink():
        raise FileExistsError(output)
    output.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=output.parent) as work:
        payload = Path(work) / "payload"
        manifest = _stage(candidate, payload, expected)
        app = payload / "Nodehammer.app"
        stamp_app(app, version=version, build=build)
        _sign_app(app)
        (payload / "Applications").symlink_to("/Applications")
        image = Path(work) / output.name
        _run(
            "hdiutil",
            "create",
            "-srcfolder",
            payload,
            "-volname",
            "Nodehammer",
            "-format",
            "UDZO",
            "-fs",
            "HFS+",
            image,
        )
        _run(
            "codesign", "--timestamp", "--identifier", f"{BUNDLE_ID}.dmg", "--sign", IDENTITY, image
        )
        _run("codesign", "--verify", "--strict", REQUIREMENT, image)
        _notarize(image)
        _run("xcrun", "stapler", "staple", image)
        verify_dmg(image, version=version, build=build, commit=manifest["commit"])
        os.link(image, output)
