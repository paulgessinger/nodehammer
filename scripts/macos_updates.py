"""Mac build identities and Sparkle signing for the local publisher."""

from __future__ import annotations

import hashlib
import html
import json
import re
import subprocess
import tarfile
import xml.etree.ElementTree as ET
from dataclasses import asdict, dataclass
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
CONFIG = ROOT / "packaging/macos"
REPOSITORY = "paulgessinger/nodehammer"
FEED = "appcast.xml"
RECORD = "macos-build.json"
BUNDLE_ID = "com.paulgessinger.nodehammer"
SPARKLE = "http://www.andymatuschak.org/xml-namespaces/sparkle"
ET.register_namespace("sparkle", SPARKLE)
VERSION = r"[0-9]+\.[0-9]+\.[0-9]+"
PROJECT = re.compile(f"v({VERSION})")
MAC = re.compile(r"macos-build-([1-9][0-9]*)")


@dataclass(frozen=True)
class Build:
    tag: str
    commit: str
    build: int
    version: str
    preview: bool
    candidate_sha256: str
    minimum_macos: str

    def __post_init__(self):
        if (
            type(self.build) is not int
            or self.build < 1
            or type(self.preview) is not bool
            or not re.fullmatch(VERSION, self.version)
            or not re.fullmatch("[0-9a-f]{40}", self.commit)
            or not re.fullmatch("[0-9a-f]{64}", self.candidate_sha256)
            or not re.fullmatch(r"[0-9]+\.[0-9]+(?:\.[0-9]+)?", self.minimum_macos)
            or (
                self.tag != f"macos-build-{self.build}"
                and (self.preview or self.tag != f"v{self.version}")
            )
        ):
            raise ValueError(f"Invalid build metadata for {self.tag}")

    @property
    def filename(self) -> str:
        return f"Nodehammer-{self.version}-build{self.build}-arm64.dmg"

    @property
    def url(self) -> str:
        return f"https://github.com/{REPOSITORY}/releases/download/{self.tag}/{self.filename}"

    def save(self, directory: Path) -> None:
        (directory / RECORD).write_text(json.dumps(asdict(self), indent=2) + "\n")

    @classmethod
    def read(cls, path: Path) -> Build:
        try:
            return cls(**json.loads(path.read_bytes()))
        except TypeError as error:
            raise ValueError(f"Invalid build record in {path.name}") from error


def signing_tool(work: Path) -> Path:
    # The signing Mac can consume CI artifacts without a native build. Never
    # execute a tool from a candidate with access to the maintainer's key.
    pin = json.loads((CONFIG / "sparkle.json").read_bytes())
    version = pin["version"]
    name = f"Sparkle-{version}.tar.xz"
    cache = ROOT / "build/Release/_deps/nh_sparkle-subbuild/nh_sparkle-populate-prefix/src"
    archive = cache / name
    if not archive.is_file():
        archive = work / name
        url = f"https://github.com/sparkle-project/Sparkle/releases/download/{version}/{name}"
        subprocess.run(["curl", "-fsSL", "--retry", "3", "-o", archive, url], check=True)
    tool = work / "sign_update"
    with archive.open("rb") as stream:
        if hashlib.file_digest(stream, "sha256").hexdigest() != pin["sha256"]:
            raise ValueError("Sparkle tool archive checksum mismatch")
        stream.seek(0)
        with tarfile.open(fileobj=stream, mode="r:xz") as package:
            tool.write_bytes(package.extractfile("./bin/sign_update").read())
    tool.chmod(0o700)
    return tool


class Signer:
    def __init__(self, tool: Path, key: bytes, public: Path):
        # The exporter compares against an existing key and refuses rotation.
        if not public.is_file():
            raise ValueError("Missing tracked Sparkle public key")
        subprocess.run(
            ["xcrun", "swift", ROOT / "scripts/sparkle_public_key.swift", public],
            input=key,
            check=True,
        )
        self.tool = tool
        self.key = key.strip() + b"\n"

    @classmethod
    def local(cls, work: Path) -> Signer:
        tool = signing_tool(work)
        key = subprocess.check_output(
            ["op", "read", "--cache=false", "op://Private/Nodehammer Sparkle/password"]
        )
        return cls(tool, key, CONFIG / "sparkle-ed25519.pub")

    def run(self, *args) -> str:
        return (
            subprocess.check_output([self.tool, "--ed-key-file", "-", *args], input=self.key)
            .decode()
            .strip()
        )


def field(name: str) -> str:
    return f"{{{SPARKLE}}}{name}"


def items(signer: Signer, path: Path) -> list[ET.Element]:
    signer.run("--verify", path)
    channel = ET.parse(path).find("channel")
    if channel is None or channel.findtext(field("bundleIdentifier")) != BUNDLE_ID:
        raise ValueError("Appcast belongs to another app")
    entries = channel.findall("item")
    if not entries:
        raise ValueError("Empty appcast")
    return entries


def write_feed(
    signer: Signer, build: Build, directory: Path, notes: str, previous: list[ET.Element]
) -> None:
    image = directory / build.filename
    signature = signer.run("-p", image)
    rss = ET.Element("rss", version="2.0")
    channel = ET.SubElement(rss, "channel")
    ET.SubElement(channel, "title").text = "Nodehammer"
    ET.SubElement(channel, field("bundleIdentifier")).text = BUNDLE_ID
    item = ET.SubElement(channel, "item")
    ET.SubElement(item, "title").text = f"Nodehammer {build.version} ({build.build})"
    ET.SubElement(item, field("version")).text = str(build.build)
    ET.SubElement(item, field("shortVersionString")).text = build.version
    ET.SubElement(item, field("minimumSystemVersion")).text = build.minimum_macos
    # GitHub release notes are Markdown. Display them literally as text in
    # Sparkle's HTML view, including user-provided titles and angle brackets.
    ET.SubElement(
        item, "description"
    ).text = f"<pre style='white-space:pre-wrap'>{html.escape(notes)}</pre>"
    ET.SubElement(
        item,
        "enclosure",
        {
            "url": build.url,
            "length": str(image.stat().st_size),
            "type": "application/octet-stream",
            field("edSignature"): signature,
        },
    )
    if build.preview:
        ET.SubElement(item, field("channel")).text = "preview"
        for old in previous:
            if old.find(field("channel")) is None:
                channel.append(old)
                break
    ET.indent(rss)
    path = directory / FEED
    ET.ElementTree(rss).write(path, encoding="utf-8", xml_declaration=True)
    signer.run(path)


def verify_feed(signer: Signer, build: Build, directory: Path) -> list[ET.Element]:
    entries = items(signer, directory / FEED)
    first = entries[0]
    image = directory / build.filename
    enclosure = first.find("enclosure")
    if (
        first.findtext(field("version")) != str(build.build)
        or first.findtext(field("shortVersionString")) != build.version
        or first.findtext(field("minimumSystemVersion")) != build.minimum_macos
        or first.findtext(field("channel")) != ("preview" if build.preview else None)
        or enclosure is None
        or enclosure.get("url") != build.url
        or enclosure.get("length") != str(image.stat().st_size)
        or not enclosure.get(field("edSignature"))
    ):
        raise ValueError("Signed appcast does not match the selected Mac build")
    signer.run("--verify", image, enclosure.get(field("edSignature")))
    return entries
