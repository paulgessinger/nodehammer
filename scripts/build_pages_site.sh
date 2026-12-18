#!/usr/bin/env bash
# Assemble the GitHub Pages site from a built wasm viewer runtime.
#
# The site shows both web postures the viewer supports (docs/viewer-project-
# strategy.md §"Postures"):
#
#   /app/         application mode — no sidecar, so the viewer comes up empty,
#                 restores the last project from IndexedDB, and accepts dropped
#                 .nhproj / loose files.
#   /odd/         viewer mode — a sidecar names a locked .nhproj holding the
#   /odd-simple/  full / simplified ODD scene; opening the page just builds it.
#
# Each posture is a self-contained directory (shell + runtime + payload), which
# is exactly the layout the viewer's own "Publish package" emits — so the site
# doubles as a check that a published package is servable as-is. The runtime is
# ~7 MB per copy; three copies keep every posture independently droppable.
#
# Requires Python 3.11+ and Zensical from ci/gallery-requirements.txt.
# Usage:
#   scripts/build_pages_site.sh <runtime-dir> <out-dir> [results-dir ...]
#
# `runtime-dir` holds the built nodehammer-{gles3,wgpu,compute}.{js,wasm}
# bundles and the nh_runtime.json stamp: an install tree's
# share/nodehammer/web (which also carries the shell and the worker script), or
# build/emscripten/Release locally (which does not -- see
# scripts/stage_wasm_viewer.sh for which copy wins).

set -euo pipefail

if [ "$#" -lt 2 ]; then
    echo "usage: $0 <runtime-dir> <out-dir> [results-dir ...]" >&2
    exit 2
fi

root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"

# Absolute, so a relative runtime dir keeps working once we stage per posture.
runtime="$(cd "$1" && pwd)"
out="$2"

case "$out" in
    /*) ;;
    *) out="$root/$out" ;;
esac

rm -rf "$out"
mkdir -p "$out"

# posture dir : scene (none = application mode)
stage() {
    "$root/scripts/stage_wasm_viewer.sh" copy "$2" "$out/$1" "$runtime" >/dev/null
    echo "  staged $1/ ($2)"
}

stage app none
stage odd odd
stage odd-simple odd_simple

# Use the same gallery template for local builds and CI. With no example
# results, the app and ODD run locally and other cards use hosted publications.
shift 2
if [ "$#" -gt 0 ]; then
    set -- --results "$@"
fi
python3 "$root/scripts/build_example_gallery.py" --runtime "$runtime" --site "$out" "$@"

echo "site assembled in $out"
