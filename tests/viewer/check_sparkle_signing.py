"""Round-trip an update and signed feed with a disposable, in-memory Sparkle key."""

import argparse
import base64
import secrets
import subprocess
import sys
import tempfile
import xml.etree.ElementTree as ET
from pathlib import Path

SPARKLE = "http://www.andymatuschak.org/xml-namespaces/sparkle"


def check(sparkle: Path, work: Path) -> None:
    seed = secrets.token_bytes(32)
    key = base64.b64encode(seed).decode("ascii") + "\n"
    signer = [sparkle / "bin" / "sign_update", "--ed-key-file", "-"]

    def run(*args):
        return subprocess.check_output([*signer, *args], input=key, text=True).strip()

    update = work / "Nodehammer.dmg"
    update.write_bytes(b"Nodehammer fixture")
    signature = run("-p", update)
    feed = work / "appcast.xml"
    feed.write_text(
        f"""<?xml version="1.0" encoding="utf-8"?>
<rss version="2.0" xmlns:sparkle="{SPARKLE}">
  <channel><title>Nodehammer</title>
  <sparkle:bundleIdentifier>com.paulgessinger.nodehammer</sparkle:bundleIdentifier>
  <item>
    <sparkle:version>43</sparkle:version>
    <sparkle:shortVersionString>0.3.0</sparkle:shortVersionString>
    <enclosure url="https://example.invalid/{update.name}" type="application/octet-stream"
               length="{update.stat().st_size}" sparkle:edSignature="{signature}"/>
  </item></channel>
</rss>
""",
        encoding="utf-8",
    )
    run(feed)
    run("--verify", feed)
    enclosure = ET.parse(feed).find("channel/item/enclosure")
    signature = enclosure.attrib[f"{{{SPARKLE}}}edSignature"]
    run("--verify", update, signature)

    # Exercise the same public-key export as the maintainer, without using 1Password.
    swift = ["xcrun", "swift", "-module-cache-path", work / "module-cache"]
    public_key = work / "sparkle-ed25519.pub"
    script = Path(__file__).resolve().parents[2] / "scripts/sparkle_public_key.swift"
    export = [*swift, script, public_key]
    subprocess.run(export, input=key, text=True, check=True)
    subprocess.run(export, input=key, text=True, check=True)
    for invalid in (b"invalid", base64.b64encode(secrets.token_bytes(32))):
        if subprocess.run(export, input=invalid, capture_output=True).returncode != 1:
            sys.exit("Expected to reject an invalid or mismatched Sparkle key")

    # Verify independently with only the exported public key.
    verify = """
        import Foundation
        import CryptoKit
        let bytes = FileHandle.standardInput.readDataToEndOfFile()
        let key = try Curve25519.Signing.PublicKey(rawRepresentation: bytes)
        let update = try Data(contentsOf: URL(fileURLWithPath: CommandLine.arguments[1]))
        guard let signature = Data(base64Encoded: CommandLine.arguments[2]),
              key.isValidSignature(signature, for: update) else { exit(1) }
    """
    raw_key = base64.b64decode(public_key.read_bytes().strip(), validate=True)
    subprocess.run([*swift, "-e", verify, update, signature], input=raw_key, check=True)

    # Change one byte in each copy, keeping the XML valid and both lengths intact.
    for original, args in ((update, [signature]), (feed, [])):
        altered = work / f"altered-{original.name}"
        altered.write_bytes(original.read_bytes().replace(b"Nodehammer", b"NodeHammer", 1))
        result = subprocess.run(
            [*signer, "--verify", altered, *args], input=key, text=True, capture_output=True
        )
        if result.returncode != 1 or "failed to pass signing verification" not in result.stdout:
            sys.exit(f"Expected a signature failure for {altered.name}, got {result}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("sparkle", type=Path, help="Sparkle distribution containing bin/")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as directory:
        check(args.sparkle, Path(directory))
