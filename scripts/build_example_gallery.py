#!/usr/bin/env python3
"""Build the detector gallery, Zensical documentation and example publications."""
import argparse
from html import escape
import json
import re
from pathlib import Path
import shutil
import subprocess
import tempfile
import tomllib
from urllib.parse import urlsplit

ROOT = Path(__file__).resolve().parents[1]
GALLERY = ROOT / "docs/site/gallery"
PUBLISHED = "https://paulgessinger.github.io/nodehammer/"


def gallery_page(rows, *, local_runtime=False):
    """Enhance normal publication links with the original gallery's previews."""
    base = "" if rows or local_runtime else PUBLISHED
    detectors = tomllib.loads((GALLERY / "detectors.toml").read_text(encoding="utf-8"))
    tiles = []
    for model, detector in detectors.items():
        key = detector.pop("publication")
        if rows and key != "odd" and key not in rows:
            continue
        if not (GALLERY / "models" / f"{model}.glb").is_file():
            raise ValueError(f"missing preview model: {model}")
        if key == "odd":
            url = base + "odd/"
        else:
            url = ("" if rows else PUBLISHED) + f"viewers/{key}/"
        metadata = json.dumps(detector, ensure_ascii=False, separators=(",", ":"))
        tiles.append(
            f'      <a class="btn" href="{escape(url)}" data-model="{escape(model)}" '
            f'data-detector="{escape(metadata)}">'
            f'{escape(detector["name"])} · {escape(detector["era"])}</a>'
        )
    template = (GALLERY / "index.html").read_text(encoding="utf-8")
    return template.replace("@@BASE@@", base).replace("<!-- TILES -->", "\n".join(tiles))


def readme_page(text):
    """Resolve README links without maintaining a second copy of the overview."""
    def link(url):
        if url == "docs/assets/logo.svg":
            return "assets/logo.svg"
        if url.startswith(("#", "/")) or urlsplit(url).scheme:
            return url
        return "https://github.com/paulgessinger/nodehammer/blob/main/" + url

    # The documentation theme is always light, whatever the browser prefers.
    text = re.sub(r"[ \t]*<source [^>]*>\n", "", text)
    text = re.sub(r'(\]\()([^\s)]+)(\))',
                  lambda match: match[1] + link(match[2]) + match[3], text)
    text = re.sub(r'((?:src|href)=")([^"]+)(")',
                  lambda match: match[1] + link(match[2]) + match[3], text)
    return "[Explore the detector catalog](catalog.md)\n\n" + text


def detector_cards(entries):
    """Name-only cards; a separate title span leaves room for future thumbnails."""
    cards = ['<div class="detector-grid">']
    for title, href in entries:
        cards.append(f'<a class="detector-card" href="{escape(href, quote=True)}">'
                     f'<span class="detector-card__title">{escape(title)}</span></a>')
    return "\n".join([*cards, '</div>', ''])


def source_catalog():
    catalog = tomllib.loads((ROOT / "examples/catalog.toml").read_text(encoding="utf-8"))
    lines = ["# Detector catalog", "",
             "Available presets and pinned inputs. Build results were not supplied;",
             "this documentation-only build does not include viewer publications or validation results.", "",
             detector_cards((row["title"],
                 "https://github.com/paulgessinger/nodehammer/blob/main/" + row.get("config", "examples/catalog.toml"))
                 for row in catalog["examples"]),
             "## Inputs and configurations", "",
             "| Example | Source | Configuration |", "| --- | --- | --- |"]
    for row in catalog["examples"]:
        entry = catalog["inputs"][row["input"]]
        source = catalog["base_url"] + entry["path"]
        config = (f"[Lua preset](https://github.com/paulgessinger/nodehammer/blob/main/{row['config']})"
                  if "config" in row else "Generated depth-2 overview")
        lines.append(f"| {row['title']} | [Input]({source}) | {config} |")
    lines += ["", "FCC-ee examples are generated from the CI Key4hep release's k4geo installation.", ""]
    return "\n".join(lines)


def fixture_links():
    lines = ["", "## Authored FCC-ee configurations", "",
             "Simplified and detailed presets use the same full imports as CI.",
             "IDEA detailed omits dual-readout calorimeter internals and uses assembly proxies.", "",
             "Detailed TOML downloads also need [shared physical materials](configs/fccee/physical-materials.toml);",
             "IDEA additionally needs [drift-chamber settings](configs/fccee/idea-drift.toml) in the parent directory.", "",
             "[Fixture provenance and input restrictions](https://github.com/paulgessinger/"
             "nodehammer/blob/main/fixtures/configs/fccee/README.md)", "",
             "| Model | Simplified | Detailed |", "| --- | --- | --- |"]
    for model in sorted((ROOT / 'fixtures/configs/fccee').iterdir()):
        if not model.is_dir():
            continue
        base = f"configs/fccee/{model.name}"
        lines.append(f"| {model.name} | [TOML]({base}/simplified.toml) | "
                     f"[TOML]({base}/detailed.toml) |")
    return "\n".join(lines) + "\n"


def build(runtime, site, results):
    rows = {}
    for directory in results:
        report = json.loads((directory / "summary.json").read_text(encoding="utf-8"))
        for key, row in report.items():
            if key in rows or row["status"] not in ("passed", "packaged"):
                raise ValueError(f"duplicate or unsuccessful example: {key}")
            archive = directory / row["archive"]
            if not archive.is_file():
                raise ValueError(f"missing project: {archive}")
            subprocess.run([str(ROOT / "scripts/stage_wasm_viewer.sh"), "copy",
                            str(archive.resolve()), str(site / "viewers" / key),
                            str(runtime)], check=True, stdout=subprocess.DEVNULL)
            rows[key] = row
    # Keep each detector's lighter preset first, independent of worker completion order.
    rows = dict(sorted(rows.items(), key=lambda item: (
        item[0].rsplit("-", 1)[0], "detailed" in item[0], item[0])))
    lines = [
        "# nodehammer examples", "",
        "Preconfigured detector scenes, built with the same revision as the web viewer.",
        "Choose **simplified** for a lighter scene with subsystem colors. Detailed scenes need more GPU memory.", "",
        "[Open the application](app/) · [ODD full](odd/) · [ODD simplified](odd-simple/)", "",
        "## Detector examples", "",
        detector_cards((row["title"], f"viewers/{key}/") for key, row in rows.items()),
        "## Build validation", "",
        "| Example | Validation | Render nodes | Unique triangles |", "| --- | --- | ---: | ---: |",
    ]
    for key, row in rows.items():
        status = "Import + tessellation + package" if row["status"] == "passed" else "Package only"
        lines.append(f"| [{row['title']}](viewers/{key}/) | {status} | "
                     f"{row.get('render_nodes', '—')} | {row.get('triangles', '—')} |")
    lines += [
        "", "## What the checks cover", "",
        "The Key4hep build imports the FCC-ee DD4hep models, ATLAS Phase 2 SQLite,",
        "and sPHENIX ROOT and GDML. ATLAS Phase 1 uses a pinned NHB snapshot.",
        "One ATLAS detailed preset and both sPHENIX inputs are tessellated;",
        "the other ATLAS presets are packaged without duplicating those tests.",
        "FCC-ee smoke checks and sPHENIX use bounded depth-2 overviews.",
        "FCC-ee simplified and detailed presets are package-only publications.", "",
        "CI validates native processing, project archives, and the static site layout.",
        "Browser rendering is not automatically tested.",
        "Only successful builds deploy. Counts describe unique meshes, not instanced GPU cost.", "",
        "[Download machine-readable results](results.json)", "",
        "## Input provenance", "",
    ]
    for key, row in rows.items():
        lines += [f"### {row['title']}", ""]
        if "sha256" in row:
            lines += [f"[Source input]({row['source']})", "", f"SHA256: `{row['sha256']}`", ""]
        else:
            lines += ["From the pinned Key4hep release's k4geo installation.", ""]
        lines += [f"[Download project](viewers/{key}/{Path(row['archive']).name})", ""]
    with tempfile.TemporaryDirectory(prefix="nodehammer-docs-") as temporary:
        temp = Path(temporary)
        docs = temp / "pages"
        authored = ROOT / "docs/site/pages"
        if authored.exists():
            shutil.copytree(authored, docs)
        else:
            docs.mkdir()
        for reserved in ("index.md", "index.html", "overview.md", "catalog.md"):
            if (docs / reserved).exists():
                raise ValueError(f"reserved generated documentation page: {reserved}")
        readme = (ROOT / "README.md").read_text(encoding="utf-8")
        (docs / "overview.md").write_text(readme_page(readme), encoding="utf-8")
        catalog = "\n".join(lines) if results else source_catalog()
        (docs / "catalog.md").write_text(catalog + fixture_links(), encoding="utf-8")
        shutil.copytree(ROOT / "fixtures/configs/fccee", docs / "configs/fccee")
        (docs / "assets").mkdir(exist_ok=True)
        for image in ("logo.svg", "logo-dark.svg", "icon.svg"):
            shutil.copy2(ROOT / "docs/assets" / image, docs / "assets" / image)
        if results:
            (docs / "results.json").write_text(json.dumps(rows, indent=2) + "\n", encoding="utf-8")
        shutil.copy2(ROOT / "docs/site/zensical.toml", temp / "zensical.toml")
        subprocess.run(["zensical", "build", "--clean", "--config-file", "zensical.toml"],
                       cwd=temp, check=True)
        shutil.copytree(temp / "site", site, dirs_exist_ok=True)
        shutil.copytree(GALLERY, site / "gallery", dirs_exist_ok=True,
                        ignore=shutil.ignore_patterns("index.html", "detectors.toml"))
        (site / "index.html").write_text(gallery_page(rows, local_runtime=runtime is not None), encoding="utf-8")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--runtime", type=Path)
    parser.add_argument("--site", required=True, type=Path)
    parser.add_argument("--results", type=Path, nargs="+", default=[])
    args = parser.parse_args()
    if args.results and not args.runtime:
        parser.error("--runtime is required when publishing --results")
    build(args.runtime.resolve() if args.runtime else None, args.site.resolve(), args.results)


if __name__ == "__main__":
    main()
