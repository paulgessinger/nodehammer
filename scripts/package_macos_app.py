"""Assemble a tested Release app for transfer to the signing Mac."""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import plistlib
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

from check_pages_site import RUNTIME_FILES

ROOT = Path(__file__).resolve().parents[1]
BUILD = ROOT / "build"
OUTPUT = BUILD / "app-candidate"
ARCH = "arm64"
NOTICES = "THIRD-PARTY-NOTICES.txt"


def git(*args: str) -> str:
    return subprocess.check_output(["git", *args], cwd=ROOT, text=True).strip()


def install(build: Path, component: str, prefix: Path) -> None:
    subprocess.run(
        ["cmake", "--install", build, "--component", component, "--prefix", prefix], check=True
    )


def check_runtime(web: Path, version: str, schema: int) -> None:
    # Only the installed, standalone viewer belongs here. A publication
    # sidecar, for example, would turn every new project into the same site.
    expected = {*RUNTIME_FILES, NOTICES}
    if web.is_symlink() or not web.is_dir():
        raise ValueError(f"Expected an installed WebRuntime directory at {web}")
    actual = {entry.name for entry in web.iterdir()}
    if actual != expected:
        raise ValueError(
            f"{web}: missing {sorted(expected - actual)}, unexpected {sorted(actual - expected)}"
        )
    for name in expected:
        path = web / name
        if path.is_symlink() or not path.is_file() or not path.stat().st_size:
            raise ValueError(f"Expected a nonempty regular file at {path}")

    # Interactive overrides can use any compatible version. The release app
    # always ships with the runtime from its own source revision.
    stamp = json.loads((web / "nh_runtime.json").read_bytes())
    if (
        not isinstance(stamp, dict)
        or type(stamp.get("schema")) is not int
        or stamp.get("schema") != schema
        or stamp.get("version") != version
    ):
        raise ValueError(f"{web}: expected schema {schema} and version {version}, got {stamp!r}")


def source_identity(revision: str) -> dict:
    if git("rev-parse", "HEAD") != revision or os.getenv("GITHUB_SHA", revision) != revision:
        raise ValueError("The app was configured for a different commit. Rebuild before packaging.")
    tags = git("tag", "--points-at", "HEAD", "--list", "v[0-9]*").splitlines()
    ref = os.getenv("GITHUB_REF", "")
    tag = next(iter(tags), None)
    if ref.startswith("refs/tags/"):
        tag = ref.removeprefix("refs/tags/")
        if tag not in tags:
            raise ValueError(f"{tag} does not identify the built project version")
    return {
        "commit": revision,
        "tag": tag,
        "ci_run": int(os.environ["GITHUB_RUN_ID"]) if os.getenv("GITHUB_ACTIONS") else None,
        "dirty": bool(git("status", "--porcelain", "--untracked-files=no")),
    }


def package(work: Path, web: Path | None) -> None:
    native = BUILD / "Release"
    cache = (native / "CMakeCache.txt").read_text().splitlines()
    if "CMAKE_BUILD_TYPE:STRING=Release" not in cache:
        raise ValueError("Expected a native Release build")
    minimum_os = (ROOT / "packaging/macos/deployment-target.txt").read_text().strip()
    install(native, "Desktop", work)
    app = work / "Nodehammer.app"
    subprocess.run(["codesign", "--verify", "--deep", "--strict", app], check=True)
    info = plistlib.loads((app / "Contents/Info.plist").read_bytes())
    manifest = source_identity(info["NHSourceRevision"])
    version = info["NHVersion"]
    schema = info["NHWebRuntimeSchema"]
    short_version = info["CFBundleShortVersionString"]
    if short_version == "0.0.0":
        raise ValueError("No project version found. Fetch the Git tags and reconfigure.")
    if web is None:
        install(BUILD / "emscripten/Release", "WebRuntime", work)
        web = work / "share/nodehammer/web"
    check_runtime(web, version, schema)

    # Reuse the same license install rules as the CLI. Only the .app goes
    # into the ZIP, so the temporary prefix can also hold the native CLI.
    install(native, "Runtime", work)
    notices = work / "share/nodehammer"
    resources = app / "Contents/Resources"
    shutil.copytree(web, resources / "web")
    shutil.copytree(notices / "licenses", resources / "licenses")
    shutil.copy2(notices / NOTICES, resources)
    subprocess.run(["codesign", "--force", "--sign", "-", app], check=True)

    archive = work / "Nodehammer.app.zip"
    subprocess.run(
        ["ditto", "-c", "-k", "--keepParent", "--sequesterRsrc", app, archive], check=True
    )
    extracted = work / "unpacked"
    subprocess.run(["ditto", "-x", "-k", archive, extracted], check=True)
    moved = extracted / app.name
    subprocess.run(
        [
            sys.executable,
            ROOT / "tests/viewer/check_macos_bundle.py",
            moved,
            short_version,
            "--arch",
            ARCH,
            "--minimum-os",
            minimum_os,
        ],
        check=True,
    )
    resources = moved / "Contents/Resources"
    check_runtime(resources / "web", version, schema)
    if not all((resources / name).stat().st_size for name in ("LICENSE", NOTICES)):
        raise ValueError("Missing project license or dependency notices")
    licenses = resources / "licenses"
    dependencies = json.loads(
        (native / "generators/third_party_licenses/manifest.json").read_bytes()
    )
    expected = {Path(dep["dir"]) / name for dep in dependencies for name in dep["files"]}
    actual = {p.relative_to(licenses) for p in licenses.rglob("*") if p.is_file()}
    if not expected or actual != expected:
        raise ValueError("Bundled licenses differ from the current Conan dependencies")

    with archive.open("rb") as stream:
        digest = hashlib.file_digest(stream, "sha256").hexdigest()
    sparkle = moved / "Contents/Frameworks/Sparkle.framework/Resources/Info.plist"
    manifest.update(
        version=version,
        short_version=short_version,
        architecture=ARCH,
        minimum_macos=minimum_os,
        web_schema=schema,
        sparkle_version=plistlib.loads(sparkle.read_bytes())["CFBundleShortVersionString"],
        archive=archive.name,
        sha256=digest,
    )
    metadata = work / "manifest.json"
    metadata.write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
    OUTPUT.mkdir(exist_ok=True)
    for file in (archive, metadata):
        file.replace(OUTPUT / file.name)
    print(f"Verified {OUTPUT / archive.name} ({digest})")


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--web-runtime",
        type=Path,
        help="Installed WebRuntime from CI. Defaults to installing the local Release build.",
    )
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(dir=BUILD, prefix="app-stage-") as directory:
        package(Path(directory), args.web_runtime)


if __name__ == "__main__":
    try:
        main()
    except (ValueError, OSError, subprocess.CalledProcessError) as error:
        sys.exit(f"macOS candidate: {error}")
