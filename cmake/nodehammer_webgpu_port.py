"""Load our browser compatibility bindings after emdawnwebgpu's bindings."""

from pathlib import Path

LICENSE = "MIT"
deps = ["emdawnwebgpu"]


def get(ports, settings, shared):
    return []


def clear(ports, settings, shared):
    pass


def linker_setup(ports, settings):
    # --js-library is processed before port libraries regardless of argument
    # order. A dependent port ensures our overrides are loaded last.
    settings.JS_LIBRARIES.append(
        str(Path(__file__).resolve().parent.parent / "src/web/webgpu_bindings.js")
    )
