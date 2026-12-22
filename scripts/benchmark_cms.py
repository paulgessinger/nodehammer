"""Retrieve the pinned CMS geometry and compare the two import paths locally."""

import argparse
import hashlib
import json
import math
import os
import struct
import subprocess
import time
import urllib.request
from pathlib import Path

REPO = Path(__file__).resolve().parents[1]
URL = (
    "https://media.githubusercontent.com/media/celeritas-project/regression/"
    "7b88994ee77afb926a0f8c687bcfddd8f0fcf1d3/input/cms2018.gdml"
)
SHA256 = "a6538d8f196fbfe4c14e806df3439d5a0d7050d538d364faabe882c750970e63"


def run(directory, *cmd):
    start = time.monotonic()
    subprocess.run(cmd, cwd=directory, check=True)
    print(f"{Path(cmd[0]).stem} took {time.monotonic() - start:.3f} s", flush=True)


def prepare(directory):
    gdml = directory / "cms2018.gdml"
    if not gdml.exists():
        with urllib.request.urlopen(URL, timeout=90) as response:
            data = response.read()
        if hashlib.sha256(data).hexdigest() != SHA256:
            raise ValueError("CMS download failed checksum verification")
        gdml.write_bytes(data)
    elif hashlib.sha256(gdml.read_bytes()).hexdigest() != SHA256:
        raise ValueError(f"Unexpected CMS input in {gdml}")
    macro = directory / "export_cms.C"
    macro.write_text(
        """
#include <TGeoManager.h>
void export_cms() {
    TGeoManager::LockDefaultUnits(false);
    TGeoManager::SetDefaultUnits(TGeoManager::kRootUnits);
    TGeoManager::LockDefaultUnits(true);
    auto *manager = TGeoManager::Import("cms2018.gdml");
    if (!manager || !manager->GetTopVolume() || manager->GetTopVolume()->CountNodes() != 2104795) {
        gSystem->Exit(1);
    }
    if (manager->Export("cms2018.root") <= 0) {
        gSystem->Exit(1);
    }
}
""",
        encoding="ascii",
    )
    run(directory, "root", "-l", "-b", "-n", "-q", macro.name)
    if not (directory / "cms2018.root").is_file():
        raise RuntimeError("ROOT did not export cms2018.root")


def mesh_area(model, binary, primitive):
    """Sum triangle areas in mesh coordinates, including internal faces."""

    def accessor(index, component, kind, layout):
        acc = model["accessors"][index]
        if (acc["componentType"], acc["type"]) != (component, kind):
            raise ValueError("Unexpected nodehammer GLB accessor format")
        view = model["bufferViews"][acc["bufferView"]]
        start = view.get("byteOffset", 0) + acc.get("byteOffset", 0)
        stride = view.get("byteStride", layout.size)
        return [
            layout.unpack_from(binary, start + stride * i) for i in range(acc["count"])
        ]

    points = accessor(
        primitive["attributes"]["POSITION"], 5126, "VEC3", struct.Struct("<3f")
    )
    indices = accessor(primitive["indices"], 5125, "SCALAR", struct.Struct("<I"))
    if primitive.get("mode", 4) != 4 or len(indices) % 3:
        raise ValueError("Expected indexed GLB triangles")
    area = 0.0
    for i in range(0, len(indices), 3):
        a, b, c = (points[j] for (j,) in indices[i : i + 3])
        x, y, z = (q - p for p, q in zip(a, b))
        u, v, w = (q - p for p, q in zip(a, c))
        area += math.hypot(y * w - z * v, z * u - x * w, x * v - y * u) / 2
    if not math.isfinite(area) or area <= 0:
        raise ValueError("Invalid GLB surface area")
    return area


def sample(path):
    # The sample is flat after hoisting. Compare each instance in order, since
    # ROOT and Geant4 use different name suffixes and asset identifiers.
    with path.open("rb") as stream:
        header = stream.read(20)
        magic, version, _, length, kind = struct.unpack("<4sIII4s", header)
        if (magic, version, kind) != (b"glTF", 2, b"JSON"):
            raise ValueError(f"Invalid GLB header in {path}")
        model = json.loads(stream.read(length))
        size, tag = struct.unpack("<I4s", stream.read(8))
        if tag != b"BIN\x00":
            raise ValueError(f"Missing GLB binary chunk in {path}")
        binary = stream.read(size)
    # Instances share meshes. Compute each primitive's area only once.
    areas = [
        [mesh_area(model, binary, p) for p in mesh["primitives"]]
        for mesh in model["meshes"]
    ]
    instances = []
    for node in model["nodes"]:
        if "mesh" not in node:
            continue
        m = node["matrix"]
        det = (
            m[0] * (m[5] * m[10] - m[6] * m[9])
            - m[4] * (m[1] * m[10] - m[2] * m[9])
            + m[8] * (m[1] * m[6] - m[2] * m[5])
        )
        if not det > 0:
            raise ValueError(f"Non-positive determinant in {node['name']}")
        for primitive, area in zip(
            model["meshes"][node["mesh"]]["primitives"], areas[node["mesh"]]
        ):
            pos = model["accessors"][primitive["attributes"]["POSITION"]]
            instances.append((m + pos["min"] + pos["max"], area))
    if len(instances) != 3612:
        raise ValueError(f"Expected 3612 sample instances, got {len(instances)}")
    return instances


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", type=Path, default=REPO / "build/RelWithDebInfo")
    parser.add_argument("--output", type=Path, default=REPO / "build/cms")
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument(
        "--from-nhb", action="store_true", help="reuse both imported NHB files"
    )
    mode.add_argument(
        "--prepare-only", action="store_true", help="only download and export"
    )
    parser.add_argument(
        "--shots", action="store_true", help="render sample PNGs with backface culling"
    )
    args = parser.parse_args()
    directory = args.output.resolve()
    directory.mkdir(parents=True, exist_ok=True)
    build = args.build.resolve()
    cli = build / "nodehammer"
    inputs = ["cms2018.root", "cms2018.gdml"]
    outputs = [name + ".nhb.zst" for name in inputs]
    if not args.from_nhb:
        prepare(directory)
        if args.prepare_only:
            return
        # Count source definitions before the CLI merges identical shapes.
        config = directory / "cms2018-import.toml"
        config.write_text("deduplicate_shapes = false\n", encoding="ascii")
        for source, target in zip(inputs, outputs):
            run(
                directory,
                cli,
                "convert",
                "-i",
                source,
                "-c",
                config,
                "-o",
                target,
                "--timing",
            )
    run(directory, build / "tests/nodehammer_cms_bench", *outputs)
    samples = []
    for source in outputs:
        target = source.removesuffix(".nhb.zst") + ".glb"
        run(
            directory,
            cli,
            "convert",
            "-i",
            source,
            "-o",
            target,
            "-c",
            REPO / "fixtures/configs/cms2018.toml",
            "--timing",
        )
        samples.append(sample(directory / target))
        if args.shots:
            run(
                directory,
                cli,
                "viewer",
                "shot",
                "-i",
                source,
                "-c",
                REPO / "fixtures/configs/cms2018.toml",
                "-o",
                target + ".png",
                "--cull",
                "force-on",
                "--camera-target-x",
                "0",
                "--camera-target-y",
                "0",
                "--camera-target-z",
                "0",
                "--camera-yaw",
                "35",
                "--camera-pitch",
                "25",
                "--camera-distance",
                "435",
                "--shot-width",
                "1200",
                "--shot-height",
                "900",
                "--supersample",
                "2",
            )
    for index, ((left, a1), (right, a2)) in enumerate(zip(*samples)):
        if not math.isclose(a1, a2, rel_tol=1e-5):
            raise ValueError(f"GLB area mismatch at instance {index}: {a1} vs {a2}")
        if not all(
            math.isclose(a, b, abs_tol=1e-5, rel_tol=1e-6) for a, b in zip(left, right)
        ):
            raise ValueError(f"GLB matrix or bounds mismatch at instance {index}")
    print("CMS pixel ring and ECAL crystal GLB matrices, bounds and areas agree.")
    if os.name == "posix":
        import resource
        import sys

        peak = resource.getrusage(resource.RUSAGE_CHILDREN).ru_maxrss
        print(
            f"Peak child RSS {peak / (1048576 if sys.platform == 'darwin' else 1024):.1f} MiB"
        )


if __name__ == "__main__":
    main()
