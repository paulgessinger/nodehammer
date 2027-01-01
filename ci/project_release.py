"""Stage project archives in a GitHub draft. Only project prereleases publish in CI."""

import hashlib
import json
import os
import re
import subprocess
import sys
from pathlib import Path
from urllib.parse import quote

REPO = "paulgessinger/nodehammer"
GH = ["gh", "api", "--hostname", "github.com"]
MACOS_PUBLISH_LOCK = "refs/heads/macos-publish-lock"


def api(endpoint: str, method="GET", payload=None, *, paginate=False):
    """Call the repository API. Flatten paged arrays and Actions listings."""
    args = [*GH, f"repos/{REPO}/{endpoint}", "--method", method]
    data = None
    if payload is not None:
        args.extend(["--input", "-"])
        data = json.dumps(payload).encode()
    if paginate:
        args.extend(["--paginate", "--slurp"])
    result = subprocess.check_output(args, input=data)
    if not result:
        return None
    pages = json.loads(result)
    if not paginate:
        return pages
    items = []
    for page in pages:
        if isinstance(page, dict):
            (key,) = page.keys() & {"workflow_runs", "artifacts", "items", "jobs"}
            page = page[key]
        items.extend(page)
    return items


def releases() -> list[dict]:
    # The list endpoint includes drafts for maintainers. Lookup by tag does not.
    return api("releases?per_page=100", paginate=True)


def release(release_id: int) -> dict:
    return api(f"releases/{release_id}")


def assets(entry: dict) -> dict[str, dict]:
    by_name = {asset["name"]: asset for asset in entry["assets"]}
    if len(by_name) != len(entry["assets"]):
        raise ValueError("Duplicate release asset names")
    return by_name


def upload(release_id: int, path: Path) -> dict:
    url = f"https://uploads.github.com/repos/{REPO}/releases/{release_id}/assets"
    return json.loads(
        subprocess.check_output(
            [
                *GH,
                f"{url}?name={quote(path.name)}",
                "--method",
                "POST",
                "--header",
                "Content-Type: application/octet-stream",
                "--input",
                path,
            ]
        )
    )


def download(asset_id: int, path: Path) -> None:
    with path.open("wb") as stream:
        subprocess.run(
            [
                *GH,
                f"repos/{REPO}/releases/assets/{asset_id}",
                "--header",
                "Accept: application/octet-stream",
            ],
            stdout=stream,
            check=True,
        )


def sha256(path: Path) -> str:
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def project_files(root: Path, version: str) -> dict[str, Path]:
    # Each producing job uploads exactly one file per artifact. Keep the
    # candidate, benchmark results and any unrelated artifacts private.
    expected = {
        "sdist": f"nodehammer-{version}.tar.gz",
        "nodehammer-web-wheel": f"nodehammer_web-{version}-py3-none-any.whl",
        "nodehammer-windows-x86_64": "nodehammer-windows-x86_64.zip",
    }
    for name in ("linux-x86_64", "linux-aarch64", "macos-aarch64", "wasm32"):
        expected[f"nodehammer-{name}"] = f"nodehammer-{name}.tar.gz"
    for platform, arch in (("manylinux", "x86_64"), ("manylinux", "aarch64"), ("macosx", "arm64")):
        expected[f"wheel-cp312-{platform}_{arch}"] = (
            f"nodehammer-{version}-cp312-abi3-{platform}*_{arch}.whl"
        )

    files = {}
    for directory, pattern in expected.items():
        folder = root / directory
        paths = list(folder.iterdir())
        if len(paths) != 1 or not paths[0].match(pattern):
            raise ValueError(f"Expected exactly one {pattern} in {directory}, got {paths}")
        path = paths[0]
        if path.is_symlink() or not path.is_file() or not path.stat().st_size or path.name in files:
            raise ValueError(f"Invalid or duplicate release asset: {path}")
        files[path.name] = path
    return files


def create_draft(tag: str, commit: str, prerelease: bool) -> dict:
    previous = subprocess.check_output(
        [
            "git",
            "describe",
            "--tags",
            "--match",
            "v[0-9]*",
            "--exclude",
            tag,
            "--abbrev=0",
            "--always",
            commit,
        ],
        text=True,
    ).strip()
    target = {"tag_name": tag, "target_commitish": commit}
    notes = dict(target)
    if previous.startswith("v"):  # git returns the SHA for the first project tag
        notes["previous_tag_name"] = previous
    body = api("releases/generate-notes", "POST", notes)["body"]
    return api(
        "releases",
        "POST",
        {
            **target,
            "name": tag,
            "body": body,
            "draft": True,
            "prerelease": prerelease,
        },
    )


def verify_tag(tag: str, commit: str) -> None:
    # GitHub ignores target_commitish when the tag already exists.
    if api(f"commits/tags/{tag}")["sha"] != commit:
        raise ValueError(f"Tag {tag} no longer points to {commit}")


def verify_target(entry: dict, tag: str, commit: str, prerelease: bool, *, draft=True) -> None:
    if entry["tag_name"] != tag or entry["draft"] != draft or entry["prerelease"] != prerelease:
        raise ValueError(f"Unexpected release state for {tag}")
    target = entry["target_commitish"]
    if re.fullmatch("[0-9a-f]{40}", target) and target != commit:
        raise ValueError(f"Release {tag} targets a different commit")


def pending(entry: dict, files: dict[str, Path], sums: dict[str, str]) -> set[str]:
    existing = assets(entry)
    extra = existing.keys() - files.keys()
    version = re.escape(entry["tag_name"][1:])
    for name in extra:
        if entry["prerelease"] or not (
            name in {"appcast.xml", "macos-build.json"}
            or re.fullmatch(rf"Nodehammer-{version}-build[1-9][0-9]*-arm64\.dmg", name)
        ):
            raise ValueError(f"Unexpected release asset: {name}")
    missing = set()
    for name, path in files.items():
        asset = existing.get(name)
        if not asset or (
            asset["state"] != "uploaded"
            or asset["size"] != path.stat().st_size
            or asset.get("digest") != f"sha256:{sums[name]}"
        ):
            missing.add(name)
    if extra and missing:
        raise ValueError("Mac release preparation has started. Refusing to change project assets.")
    return missing


def check_publisher_idle() -> None:
    refs = api("git/matching-refs/" + MACOS_PUBLISH_LOCK.removeprefix("refs/"))
    if any(ref["ref"] == MACOS_PUBLISH_LOCK for ref in refs):
        raise ValueError("Mac publisher is active. Retry CI when it finishes.")


def stage(tag: str, commit: str, root: Path) -> dict | None:
    if not re.fullmatch(r"v[0-9][0-9a-z.]*", tag):
        raise ValueError(f"Unexpected project tag: {tag}")
    prerelease = not re.fullmatch(r"v[0-9]+\.[0-9]+\.[0-9]+", tag)
    matches = [r for r in releases() if r["tag_name"] == tag]
    if len(matches) > 1:
        raise ValueError(f"Multiple releases for {tag}")
    if matches and not matches[0]["draft"]:
        print(f"{tag} is already published, leaving it unchanged.")
        return None

    files = project_files(root, tag[1:])
    sums = {name: sha256(path) for name, path in files.items()}
    verify_tag(tag, commit)
    if not prerelease and not matches:
        check_publisher_idle()
    entry = matches[0] if matches else create_draft(tag, commit, prerelease)
    release_id = entry["id"]
    verify_target(entry, tag, commit, prerelease)
    for name in sorted(pending(entry, files, sums)):
        # Refresh only this job's own files in an open draft. A full rebuild
        # can change archive timestamps. A failed upload can leave a starter.
        if not prerelease:
            check_publisher_idle()
        current = release(release_id)
        verify_target(current, tag, commit, prerelease)
        if name not in pending(current, files, sums):
            continue
        prior = assets(current).get(name)
        if prior:
            api(f"releases/assets/{prior['id']}", "DELETE")
        upload(release_id, files[name])

    verify_tag(tag, commit)
    current = release(release_id)
    verify_target(current, tag, commit, prerelease)
    if missing := pending(current, files, sums):
        raise ValueError(f"Missing or corrupt project assets: {sorted(missing)}")
    if prerelease:
        published = api(
            f"releases/{release_id}",
            "PATCH",
            {
                "draft": False,
                "prerelease": True,
                "make_latest": "false",
            },
        )
        verify_target(published, tag, commit, True, draft=False)
        print(f"Published prerelease {tag}.")
        return None
    print(f"Verified draft {tag}. Finish it locally with just publish-macos {tag}.")
    return {"tag": tag, "commit": commit, "release_id": release_id, "assets": sums}


def main() -> None:
    if (
        os.environ["GITHUB_REPOSITORY"] != REPO
        or os.environ["GITHUB_EVENT_NAME"] != "push"
        or os.environ["GITHUB_REF_TYPE"] != "tag"
    ):
        raise ValueError(f"Expected a tag push to {REPO}")
    inventory = stage(os.environ["GITHUB_REF_NAME"], os.environ["GITHUB_SHA"], Path("artifacts"))
    if inventory:
        path = Path(os.environ["RUNNER_TEMP"]) / "project-release-assets.json"
        path.write_text(json.dumps(inventory, indent=2) + "\n")
        with open(os.environ["GITHUB_OUTPUT"], "a") as output:
            print(f"inventory={path}", file=output)


if __name__ == "__main__":
    try:
        main()
    except (ValueError, KeyError, OSError, subprocess.CalledProcessError) as error:
        sys.exit(f"Project release stopped: {error}")
