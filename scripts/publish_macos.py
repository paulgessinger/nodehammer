"""Prepare, publish or recover a numbered Nodehammer Mac release."""

from __future__ import annotations

import argparse
import contextlib
import hashlib
import re
import subprocess
import sys
import tempfile
import zipfile
from dataclasses import dataclass
from pathlib import Path

import macos_github as repo
import macos_sign as apple
from macos_github import gh
from macos_updates import (
    FEED,
    MAC,
    PROJECT,
    RECORD,
    ROOT,
    Build,
    Signer,
    field,
    items,
    verify_feed,
    write_feed,
)

OUTPUT = ROOT / "build/macos-releases"
CANDIDATE = "macos-app-candidate-arm64"


@dataclass
class History:
    high: int
    published: dict[int, dict]
    drafts: list[dict]
    reservations: dict[int, Build]

    @property
    def last(self) -> int:
        return max(self.published, default=0)


def history(remote: dict, releases: list[dict], work: Path) -> History:
    # Count tags even if a release was abandoned. Stable project tags have no
    # build number, so use the immutable DMG names and any draft build records.
    high = max(
        (int(m[1]) for ref in remote if (m := MAC.fullmatch(ref.removeprefix("refs/tags/")))),
        default=0,
    )
    published = {}
    drafts = []
    reservations = {}
    issued = set()
    for release in releases:
        tag = release["tag_name"]
        mac = MAC.fullmatch(tag)
        assets = gh.assets(release)
        if mac:
            high = max(high, int(mac[1]))
        if release["draft"]:
            drafts.append(release)
            if RECORD not in assets or assets[RECORD]["state"] == "starter":
                continue
            path = work / f"draft-{release['id']}.json"
            repo.download_asset(assets[RECORD], path)
            build = Build.read(path)
            if build.tag != tag or build.preview != release["prerelease"]:
                raise ValueError(f"Mismatched Mac reservation on {tag}")
            reservations[release["id"]] = build
            number = build.build
        elif mac or RECORD in assets:
            images = [name for name in assets if name.endswith(".dmg")]
            match = (
                re.fullmatch(r"Nodehammer-([0-9.]+)-build([1-9][0-9]*)-arm64\.dmg", images[0])
                if len(images) == 1
                else None
            )
            if not match or not {FEED, RECORD} <= assets.keys():
                raise ValueError(f"Incomplete published Mac release {tag}")
            number = int(match[2])
            if (mac and int(mac[1]) != number) or (not mac and tag != f"v{match[1]}"):
                raise ValueError(f"Conflicting Mac tag and DMG on {tag}")
            published[number] = release
        else:
            continue
        if number in issued:
            raise ValueError(f"Duplicate Mac build number {number}")
        issued.add(number)
        high = max(high, number)
    return History(high, published, drafts, reservations)


def target_sha(remote: dict, tag: str) -> str:
    sha = remote.get(f"refs/tags/{tag}")
    if not sha:
        raise ValueError(f"Missing remote tag {tag}")
    return sha


def check_number(remote: dict, build: Build) -> None:
    # A resumed Mac-only draft can already have its exact tag. Never move it
    # or let a separate project release claim the same number.
    tag = f"macos-build-{build.build}"
    commit = remote.get(f"refs/tags/{tag}")
    if commit and (build.tag != tag or commit != build.commit):
        raise ValueError(f"Conflicting remote tag {tag}")


def choose(
    target: str,
    preview: bool,
    manifest: dict,
    remote: dict,
    state: History,
) -> tuple[Build, dict | None]:
    commit = manifest["commit"]
    project = PROJECT.fullmatch(target)
    if project:
        if preview or target_sha(remote, target) != commit or manifest["tag"] != target:
            raise ValueError("Project builds must match the stable project tag exactly")
        matches = [r for r in state.drafts if r["tag_name"] == target]
        version = project[1]
    else:
        if target != "main" or not repo.ancestor(commit, remote["refs/heads/main"]):
            raise ValueError("Mac-only builds must be on origin/main")
        matches = [
            r
            for r in state.drafts
            if MAC.fullmatch(r["tag_name"])
            and r["target_commitish"] == commit
            and r["prerelease"] == preview
        ]
        version = repo.stable_version(remote, commit)
    if len(matches) > 1:
        raise ValueError("Ambiguous matching drafts")
    draft = matches[0] if matches else None
    if draft and draft["prerelease"] != preview:
        raise ValueError("Draft audience mismatch")
    number = state.high + 1
    reserved = state.reservations.get(draft["id"]) if draft else None
    if reserved:
        number = reserved.build
    elif draft and not project:
        number = int(MAC.fullmatch(draft["tag_name"])[1])
    tag = target if project else f"macos-build-{number}"
    build = Build(
        tag, commit, number, version, preview, manifest["sha256"], manifest["minimum_macos"]
    )
    if reserved and reserved != build:
        raise ValueError(f"Draft {tag} was prepared from another candidate")
    check_number(remote, build)
    if number <= state.last:
        raise ValueError("Mac build number already issued. Check the unfinished draft.")
    if state.last:
        last = state.published[state.last]
        previous = target_sha(remote, last["tag_name"])
        # Stable users can opt into preview, and preview users also get stable.
        if not repo.ancestor(previous, commit):
            raise ValueError("Source is older than or diverged from an advertised Mac build")
        if not project and previous == commit and last["prerelease"] == preview:
            raise ValueError(
                f"Already published. To repair the feed run just recover-macos {last['tag_name']}"
            )
    return build, draft


def check_draft(entry: dict, build: Build, project: dict) -> None:
    if PROJECT.fullmatch(build.tag):
        gh.verify_target(entry, build.tag, build.commit, False)
    elif (
        not entry["draft"]
        or entry["tag_name"] != build.tag
        or entry["target_commitish"] != build.commit
        or entry["prerelease"] != build.preview
    ):
        raise ValueError("Mac draft changed during preparation")
    files = gh.assets(entry)
    names = {RECORD, build.filename, FEED}
    if names & project.keys() or files.keys() - names != project.keys():
        raise ValueError("Draft differs from CI's project inventory")
    for name, digest in project.items():
        if files[name]["state"] != "uploaded" or files[name].get("digest") != f"sha256:{digest}":
            raise ValueError(f"Incorrect CI release asset {name}")
    if (build.filename in files or FEED in files) and files.get(RECORD, {}).get(
        "state"
    ) != "uploaded":
        raise ValueError("Cannot resume an unrecorded Mac upload")


def notes_for(build: Build, state: History) -> str:
    previous = [n for n, r in state.published.items() if build.preview or not r["prerelease"]]
    base = state.published[max(previous)]["tag_name"] if previous else f"v{build.version}"
    return gh.api(
        "releases/generate-notes",
        "POST",
        {
            "tag_name": build.tag,
            "target_commitish": build.commit,
            "previous_tag_name": base,
        },
    )["body"]


def prepare_image(build: Build, candidate: Path, manifest: dict, draft: dict | None) -> Path:
    # Standalone notarization can be reused when this exact proposal still wins.
    directory = OUTPUT / build.tag / f"{build.build}-{build.candidate_sha256}"
    directory.mkdir(parents=True, exist_ok=True)
    record = directory / RECORD
    if record.exists() and Build.read(record) != build:
        raise ValueError(f"Local record conflict at {record}")
    build.save(directory)
    image = directory / build.filename
    remote = gh.assets(draft).get(build.filename) if draft else None
    if not image.exists() and remote and remote["state"] == "uploaded":
        with tempfile.TemporaryDirectory(dir=directory) as tmp:
            copy = Path(tmp) / image.name
            repo.download_asset(remote, copy)
            copy.rename(image)
    if image.exists():
        apple.verify_dmg(image, version=build.version, build=build.build, commit=build.commit)
    else:
        apple.make_dmg(
            candidate, image, version=build.version, build=build.build, expected=manifest
        )
    print(f"Verified {image}", flush=True)
    return directory


def upload_files(draft: dict, build: Build, directory: Path, project: dict) -> dict[str, str]:
    expected = dict(project)
    for name in (RECORD, build.filename, FEED):
        path = directory / name
        digest = gh.sha256(path)
        expected[name] = digest
        current = gh.release(draft["id"])
        check_draft(current, build, project)
        existing = gh.assets(current).get(name)
        if existing and existing["state"] == "starter":
            # GitHub may leave a zero-length placeholder after a failed upload.
            gh.api(f"releases/assets/{existing['id']}", "DELETE")
        elif existing:
            if existing.get("digest") != f"sha256:{digest}":
                raise ValueError(f"Refusing to overwrite a different {name} in the draft")
            continue
        gh.upload(current["id"], path)
    return expected


def check_previous(state: History, xml: bytes | None) -> None:
    if not state.last:
        if xml is not None:
            raise ValueError("Unrecognized existing appcast")
        return
    last = state.published[state.last]
    digest = gh.assets(last)[FEED].get("digest")
    if xml is None or digest != "sha256:" + hashlib.sha256(xml).hexdigest():
        raise ValueError(
            f"Repair the last release first with just recover-macos {last['tag_name']}"
        )


def publish(
    build: Build,
    draft: dict | None,
    project: dict,
    state: History,
    directory: Path,
    previous: bytes | None,
    signer: Signer,
    work: Path,
) -> dict:
    old_items = []
    if previous:
        old = work / "previous.xml"
        old.write_bytes(previous)
        old_items = items(signer, old)
    notes = (draft["body"] or "") if draft else notes_for(build, state)
    existing = gh.assets(draft).get(FEED) if draft else None
    if existing and existing["state"] == "uploaded":
        repo.download_asset(existing, directory / FEED)
    else:
        write_feed(signer, build, directory, notes, old_items)
    verify_feed(signer, build, directory)
    if not draft:
        if not MAC.fullmatch(build.tag):
            raise ValueError("A project release needs its CI draft")
        draft = gh.api(
            "releases",
            "POST",
            {
                "tag_name": build.tag,
                "target_commitish": build.commit,
                "name": f"Nodehammer for macOS {build.version} ({build.build})",
                "draft": True,
                "prerelease": build.preview,
                "body": notes,
                "make_latest": "false",
            },
        )
    expected = upload_files(draft, build, directory, project)
    remote = repo.refs()
    now = history(remote, gh.releases(), work)
    if (
        now.last != state.last
        or now.high != max(build.build, state.high)
        or now.reservations.get(draft["id"]) != build
        or repo.current_feed(remote.get(repo.BRANCH)) != previous
    ):
        raise ValueError("Release history changed during signing. Check the draft before retrying.")
    check_number(remote, build)
    if PROJECT.fullmatch(build.tag):
        if target_sha(remote, build.tag) != build.commit:
            raise ValueError("Project tag moved during signing")
    else:
        repo.git(
            "fetch", "--no-tags", "--no-write-fetch-head", "--refmap=", "origin", "refs/heads/main"
        )
        if not repo.ancestor(build.commit, remote["refs/heads/main"]):
            raise ValueError("Source is no longer on main")
    check_previous(now, previous)
    current = gh.release(draft["id"])
    check_draft(current, build, project)
    repo.verify_assets(current, expected)
    published = gh.api(
        f"releases/{draft['id']}",
        "PATCH",
        {
            "draft": False,
            "prerelease": build.preview,
            "make_latest": "true" if PROJECT.fullmatch(build.tag) else "false",
        },
    )
    gh.verify_target(published, build.tag, build.commit, build.preview, draft=False)
    print(f"Published {build.tag}. For a feed retry run just recover-macos {build.tag}", flush=True)
    repo.verify_assets(published, expected)
    return published


def recover(tag: str, signer: Signer, work: Path, expected: Build | None = None) -> None:
    # Recovery only reads the published release. Never rebuild or patch it.
    remote = repo.refs()
    state = history(remote, gh.releases(), work)
    release = state.published.get(state.last)
    if not release or tag != release["tag_name"]:
        raise ValueError("Can only advertise the newest published Mac release")
    directory = work / "published"
    directory.mkdir(parents=True)
    assets = gh.assets(release)
    repo.download_asset(assets[RECORD], directory / RECORD)
    build = Build.read(directory / RECORD)
    if (
        build.tag != tag
        or build.build != state.last
        or build.preview != release["prerelease"]
        or target_sha(remote, tag) != build.commit
        or (expected and build != expected)
    ):
        raise ValueError("Published Mac metadata does not match the tag or requested build")
    image = directory / build.filename
    # Fetch the URL seen by Sparkle with no GitHub authorization.
    subprocess.run(["curl", "-fsSL", "--retry", "3", "-o", image, build.url], check=True)
    if assets[image.name].get("digest") != f"sha256:{gh.sha256(image)}":
        raise ValueError("Public DMG digest mismatch")
    repo.download_asset(assets[FEED], directory / FEED)
    verify_feed(signer, build, directory)
    apple.verify_dmg(image, version=build.version, build=build.build, commit=build.commit)
    tip = remote.get(repo.BRANCH)
    xml = (directory / FEED).read_bytes()
    if tip:
        repo.git("fetch", "--no-tags", "--no-write-fetch-head", "--refmap=", "origin", repo.BRANCH)
        current = work / "current.xml"
        current.write_bytes(repo.current_feed(tip))
        if current.read_bytes() != xml:
            highest = max(int(item.findtext(field("version"))) for item in items(signer, current))
            if highest >= build.build:
                raise ValueError("Refusing to replace an equally new or newer appcast")
    repo.advance_feed(tip, xml, tag)
    print(f"Verified {tag} and its public appcast")


def candidate_inputs(args, remote: dict, work: Path) -> tuple[Path, dict, int | None]:
    target = args.target
    project = PROJECT.fullmatch(target)
    commit = target_sha(remote, target) if project else None
    run = None
    if args.local:
        if commit and commit != repo.git("rev-parse", "HEAD"):
            raise ValueError("Check out the project tag before building locally")
        subprocess.run(["just", "app-candidate"], cwd=ROOT, check=True)
        args.candidate = ROOT / "build/app-candidate"
    supplied = None
    if args.candidate:
        candidate = args.candidate.resolve()
        manifest = apple.verify_candidate(candidate)
        if manifest.get("ci_run") is None:
            if manifest["commit"] != repo.git("rev-parse", "HEAD"):
                raise ValueError("Local candidates must match HEAD")
            if project and args.command == "publish":
                run, _ = repo.ci_run(target, commit, None)
            return candidate, manifest, run
        # A downloaded directory by itself cannot prove push-run provenance.
        supplied = manifest
        if type(manifest["ci_run"]) is not int:
            raise ValueError("Invalid run ID in candidate")
    run, source = repo.ci_run(target, commit, supplied["ci_run"] if supplied else args.run)
    print(f"Using push run {run} at {source}")
    candidate = work / "candidate"
    repo.artifact(run, CANDIDATE, candidate, {"manifest.json", "Nodehammer.app.zip"})
    manifest = apple.verify_candidate(candidate)
    if (
        manifest["commit"] != source
        or manifest.get("ci_run") != run
        or (supplied and supplied != manifest)
    ):
        raise ValueError("Candidate does not match the selected workflow run")
    return candidate, manifest, run


def execute(args, work: Path) -> None:
    repo.check_checkout()
    if args.command == "recover":
        with repo.publish_lock():
            recover(args.target, Signer.local(work), work)
        return
    if args.target != "main" and (not PROJECT.fullmatch(args.target) or args.preview):
        raise ValueError("Choose main, main --preview, or a stable vX.Y.Z tag")
    candidate, manifest, run = candidate_inputs(args, repo.refs(), work)
    publishing = args.command == "publish"
    guard = repo.publish_lock() if publishing and not args.plan else contextlib.nullcontext()
    with guard:
        remote = repo.refs()
        repo.fetch_history(remote)
        state = history(remote, gh.releases(), work)
        build, draft = choose(args.target, args.preview, manifest, remote, state)
        project = {}
        if publishing and PROJECT.fullmatch(build.tag):
            if not draft:
                raise ValueError(f"Missing CI draft for {build.tag}, or already published")
            project = repo.project_assets(run, build.tag, build.commit, draft["id"], work)
        if publishing and draft:
            check_draft(draft, build, project)
        previous = repo.current_feed(remote.get(repo.BRANCH))
        if publishing:
            check_previous(state, previous)
        print(
            f"{build.tag}: {build.version} ({build.build}) at {build.commit}, "
            f"{'preview' if build.preview else 'stable'}; candidate {build.candidate_sha256}",
            flush=True,
        )
        if args.plan:
            return
        directory = prepare_image(build, candidate, manifest, draft)
        if publishing:
            signer = Signer.local(work)
            publish(build, draft, project, state, directory, previous, signer, work)
            recover(build.tag, signer, work, expected=build)


def parse_args(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="command", required=True)
    for cmd in ("publish", "notarize"):
        sub = commands.add_parser(cmd)
        if cmd == "publish":
            sub.add_argument("target", help="main or vX.Y.Z")
        else:
            sub.add_argument("--target", default="main", help="main (default) or vX.Y.Z")
        source = sub.add_mutually_exclusive_group(required=cmd == "notarize")
        source.add_argument("--run", type=int, help="successful CI push run ID")
        source.add_argument(
            "--local", action="store_true", help="build HEAD using just app-candidate"
        )
        if cmd == "notarize":
            source.add_argument("candidate", nargs="?", type=Path, help="local candidate directory")
        else:
            source.add_argument("--candidate", type=Path, help="reuse a local build of HEAD")
        sub.add_argument("--preview", action="store_true", help="opt-in prerelease on main")
        sub.add_argument(
            "--plan", action="store_true", help="check inputs without signing or publishing"
        )
    commands.add_parser("recover").add_argument("target", help="published vX.Y.Z or macos-build-N")
    return parser.parse_args(argv)


if __name__ == "__main__":
    try:
        with tempfile.TemporaryDirectory(prefix="nodehammer-publish-") as temp:
            execute(parse_args(), Path(temp))
    except (
        ValueError,
        KeyError,
        OSError,
        subprocess.CalledProcessError,
        zipfile.BadZipFile,
    ) as error:
        sys.exit(f"Mac release stopped: {error}")
