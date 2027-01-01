"""Round-trip an update and signed feed with a disposable, in-memory Sparkle key."""

import argparse
import base64
import secrets
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "scripts"))
from macos_updates import Build, Signer, field, verify_feed, write_feed


def check(sparkle: Path, work: Path) -> None:
    seed = secrets.token_bytes(32)
    key = base64.b64encode(seed).decode("ascii") + "\n"
    signer = [sparkle / "bin" / "sign_update", "--ed-key-file", "-"]

    # Exercise the same public-key export as the maintainer, without using 1Password.
    swift = ["xcrun", "swift", "-module-cache-path", work / "module-cache"]
    public_key = work / "sparkle-ed25519.pub"
    script = Path(__file__).resolve().parents[2] / "scripts/sparkle_public_key.swift"
    export = [*swift, script, public_key]
    subprocess.run(export, input=key, text=True, check=True)
    subprocess.run(export, input=key, text=True, check=True)
    for invalid in (b"invalid", base64.b64encode(secrets.token_bytes(32))):
        if subprocess.run(export, input=invalid, capture_output=True, check=False).returncode != 1:
            sys.exit("Expected to reject an invalid or mismatched Sparkle key")

    # Rehearse a stable project release, two previews, a promotion and a version bump.
    signing = Signer(signer[0], key.encode(), public_key)
    previous = []
    feed = work / "appcast.xml"
    for number, tag, preview, expected in (
        (41, "v0.3.0", False, ["41"]),
        (42, "macos-build-42", True, ["42", "41"]),
        (43, "macos-build-43", True, ["43", "41"]),
        (44, "macos-build-44", False, ["44"]),
        (45, "v0.4.0", False, ["45"]),
    ):
        version = "0.4.0" if number == 45 else "0.3.0"
        build = Build(tag, "a" * 40, number, version, preview, "b" * 64, "13.3")
        update = work / build.filename
        update.write_bytes(f"Nodehammer fixture {number}".encode())
        write_feed(signing, build, work, "Changes & <script> ", previous)
        previous = verify_feed(signing, build, work)
        assert [e.findtext(field("version")) for e in previous] == expected
        assert previous[-1].find(field("channel")) is None
        assert "&lt;script&gt;" in previous[0].findtext("description")
        assert previous[0].find("enclosure").get("url").endswith(f"/{tag}/{build.filename}")
    signature = previous[0].find("enclosure").get(field("edSignature"))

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
            [*signer, "--verify", altered, *args],
            input=key,
            text=True,
            capture_output=True,
            check=False,
        )
        if result.returncode != 1 or "failed to pass signing verification" not in result.stdout:
            sys.exit(f"Expected a signature failure for {altered.name}, got {result}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("sparkle", type=Path, help="Sparkle distribution containing bin/")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as directory:
        check(args.sparkle, Path(directory))
