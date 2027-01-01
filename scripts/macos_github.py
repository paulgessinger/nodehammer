"""Git refs, CI provenance and release assets used by the Mac publisher."""

from __future__ import annotations

import contextlib
import json
import re
import secrets
import subprocess
import sys
import time
import zipfile
from dataclasses import dataclass
from pathlib import Path

from macos_updates import FEED, PROJECT, REPOSITORY, ROOT

sys.path.insert(0, str(ROOT / "ci"))
import project_release as gh

LOCK = gh.MACOS_PUBLISH_LOCK
BRANCH = "refs/heads/appcast"
PUBLIC_FEED = f"https://raw.githubusercontent.com/{REPOSITORY}/appcast/{FEED}"


def git(*args, data: bytes | None = None) -> str:
    return subprocess.check_output(["git", *args], input=data, cwd=ROOT).decode().strip()


def check_checkout() -> None:
    if git("status", "--porcelain") or git("rev-parse", "--is-shallow-repository") != "false":
        raise ValueError("Run the publisher from a clean, full checkout")
    for flags in ([], ["--push"]):
        url = git("remote", "get-url", *flags, "--all", "origin").removesuffix(".git")
        if gh.REPO != REPOSITORY or url not in (
            f"git@github.com:{REPOSITORY}",
            f"https://github.com/{REPOSITORY}",
            f"ssh://git@github.com/{REPOSITORY}",
        ):
            raise ValueError(f"Expected a single origin pointing to {REPOSITORY}")


def refs() -> dict[str, str]:
    # Use the remote tags, including the peeled commits of annotated tags.
    lines = git(
        "ls-remote", "origin", "refs/heads/main", BRANCH, "refs/tags/v*", "refs/tags/macos-build-*"
    ).splitlines()
    result = {}
    for line in lines:
        sha, ref = line.split()
        name = ref.removesuffix("^{}")
        if ref != name or name not in result:
            result[name] = sha
    if "refs/heads/main" not in result:
        raise ValueError("No main branch on origin")
    return result


def fetch_history(remote: dict[str, str]) -> None:
    # No tracking branch, local tag or working tree changes.
    git("fetch", "--no-tags", "--no-write-fetch-head", "--refmap=", "origin", *remote)


def ancestor(old: str, new: str) -> bool:
    return (
        subprocess.run(
            ["git", "merge-base", "--is-ancestor", old, new], cwd=ROOT, check=False
        ).returncode
        == 0
    )


def stable_version(remote: dict[str, str], commit: str) -> str:
    versions = {}
    for ref, sha in remote.items():
        if match := PROJECT.fullmatch(ref.removeprefix("refs/tags/")):
            versions.setdefault(sha, []).append(match[1])
    for revision in git("rev-list", "--topo-order", commit).splitlines():
        if revision in versions:
            return max(versions[revision], key=lambda version: tuple(map(int, version.split("."))))
    raise ValueError("No stable project tag in this commit's history")


def snapshot(files: dict[str, bytes], message: str, parent: str | None = None) -> str:
    tree = "".join(
        f"100644 blob {git('hash-object', '-w', '--stdin', data=content)}\t{name}\n"
        for name, content in files.items()
    )
    tree_id = git("mktree", data=tree.encode())
    return git("commit-tree", tree_id, *(["-p", parent] if parent else []), "-m", message)


@contextlib.contextmanager
def publish_lock():
    # A unique empty commit makes acquisition atomic across different Macs.
    # Delete only this invocation's lock, even if someone manually unlocked it.
    token = snapshot({}, f"Nodehammer Mac publication {secrets.token_hex(16)}")
    git("push", "--no-follow-tags", f"--force-with-lease={LOCK}:", "origin", f"{token}:{LOCK}")
    try:
        yield
    finally:
        git("push", "--no-follow-tags", f"--force-with-lease={LOCK}:{token}", "origin", f":{LOCK}")


def current_feed(tip: str | None) -> bytes | None:
    if tip is None:
        return None
    return subprocess.check_output(["git", "show", f"{tip}:{FEED}"], cwd=ROOT)


def advance_feed(tip: str | None, contents: bytes, tag: str) -> None:
    if contents != current_feed(tip):
        commit = snapshot({FEED: contents}, f"Publish {tag}", tip)
        # No force. A concurrent change must fail rather than rewrite history.
        git("push", "--no-follow-tags", "origin", f"{commit}:{BRANCH}")
    # The raw CDN can still have the old XML for a few minutes.
    for delay in (0, 5, 15, 40):
        if delay:
            print(f"Waiting {delay}s for the public appcast", flush=True)
            time.sleep(delay)
        try:
            actual = subprocess.check_output(["curl", "-fsSL", "--max-time", "20", PUBLIC_FEED])
        except subprocess.CalledProcessError:
            continue
        if actual == contents:
            return
    raise ValueError(f"Public feed has not propagated yet. Retry just recover-macos {tag}")


@dataclass(frozen=True)
class CiRun:
    id: int
    commit: str
    mac_attempt: int
    stage_attempt: int | None = None


def successful_attempt(jobs: list[dict], name: str) -> int:
    # GitHub appends matrix details in parentheses to the macOS job name.
    matches = [j for j in jobs if j["name"] == name or j["name"].startswith(name + " (")]
    attempt = max((j["run_attempt"] for j in matches), default=0)
    latest = [j for j in matches if j["run_attempt"] == attempt]
    if (
        len(latest) != 1
        or latest[0]["status"] != "completed"
        or latest[0]["conclusion"] != "success"
    ):
        raise ValueError(f"Expected one successful latest attempt of '{name}'")
    return attempt


def ci_run(target: str, commit: str | None, run_id: int | None) -> CiRun:
    project = PROJECT.fullmatch(target)
    if run_id is None:
        selector = f"head_sha={commit}" if commit else "branch=main"
        status = "completed" if project else "success"
        runs = gh.api(f"actions/workflows/ci.yml/runs?event=push&status={status}&{selector}")
        run = next((r for r in runs["workflow_runs"] if r["head_branch"] == target), None)
        if not run:
            raise ValueError(f"No eligible CI push run for {target}")
    else:
        run = gh.api(f"actions/runs/{run_id}")
    if (
        run["path"] != ".github/workflows/ci.yml"
        or run["event"] != "push"
        or run["status"] != "completed"
        or (run["conclusion"] != "success" and not (project and run["conclusion"] == "failure"))
        or run["head_branch"] != target
        or run["repository"]["full_name"] != REPOSITORY
        or (run.get("head_repository") or {}).get("full_name") != REPOSITORY
        or (commit and run["head_sha"] != commit)
    ):
        raise ValueError("Expected a completed, eligible CI push run for the selected source")
    # A partial rerun can reuse the Mac job from an earlier attempt. Use each
    # producer's latest result, never a previous success after a failed retry.
    jobs = gh.api(f"actions/runs/{run['id']}/jobs?filter=all&per_page=100", paginate=True)
    mac = successful_attempt(jobs, "nodehammer-macos-aarch64 + wheel cp312-macosx_arm64")
    stage = None
    if project:
        # The independent PyPI upload may fail on a version already uploaded.
        successful_attempt(jobs, "CI gate")
        stage = successful_attempt(jobs, "Stage project release")
    return CiRun(run["id"], run["head_sha"], mac, stage)


def artifact(run_id: int, name: str, folder: Path, names: set[str]) -> None:
    candidates = gh.api(f"actions/runs/{run_id}/artifacts?name={name}", paginate=True)
    matches = [a for a in candidates if a["name"] == name and not a["expired"]]
    if len(matches) != 1:
        raise ValueError(f"Expected one unexpired {name} artifact in CI run {run_id}")
    item = matches[0]
    folder.mkdir()
    archive = folder / "artifact.zip"
    with archive.open("wb") as out:
        subprocess.run(
            [
                "gh",
                "api",
                "--hostname",
                "github.com",
                f"repos/{REPOSITORY}/actions/artifacts/{item['id']}/zip",
            ],
            stdout=out,
            check=True,
        )
    if item.get("digest") != f"sha256:{gh.sha256(archive)}":
        raise ValueError(f"CI artifact digest mismatch for {name}")
    with zipfile.ZipFile(archive) as bundle:
        if sorted(bundle.namelist()) != sorted(names):
            raise ValueError(f"Unexpected contents of CI artifact {name}")
        for filename in names:
            (folder / filename).write_bytes(bundle.read(filename))


def project_assets(run: CiRun, tag: str, commit: str, release_id: int, work: Path) -> dict:
    if not run.stage_attempt or run.commit != commit:
        raise ValueError("Missing project staging job for this commit")
    name = "project-release-assets"
    folder = work / name
    artifact(run.id, f"{name}-{run.stage_attempt}", folder, {f"{name}.json"})
    record = json.loads((folder / f"{name}.json").read_bytes())
    if (record["tag"], record["commit"], record["release_id"]) != (tag, commit, release_id):
        raise ValueError("CI inventory does not belong to this project draft")
    if not record["assets"] or not all(
        re.fullmatch("[0-9a-f]{64}", digest) for digest in record["assets"].values()
    ):
        raise ValueError("Missing or invalid CI asset digests")
    return record["assets"]


def download_asset(asset: dict, path: Path) -> None:
    gh.download(asset["id"], path)
    if asset["state"] != "uploaded" or asset.get("digest") != f"sha256:{gh.sha256(path)}":
        raise ValueError(f"Invalid GitHub asset {path.name}")


def verify_assets(release: dict, expected: dict[str, str]) -> None:
    actual = gh.assets(release)
    if actual.keys() != expected.keys():
        raise ValueError(f"Unexpected release inventory: {sorted(actual.keys() ^ expected.keys())}")
    for name, digest in expected.items():
        if actual[name]["state"] != "uploaded" or actual[name].get("digest") != f"sha256:{digest}":
            raise ValueError(f"Missing or incorrect release digest for {name}")
