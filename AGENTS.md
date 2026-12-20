# Working on nodehammer

Before starting work, check for `AGENTS.local.md` beside this file. If present,
read it and apply its additional instructions for this checkout. Keep personal
preferences and machine-specific notes in that ignored file. Put shared guidance
here. Claude Code imports this file through `CLAUDE.md`.

## Build and test

Use the [Justfile](Justfile) from the repository root. For a fresh native build,
run these commands in order.

```sh
just deps       # Export local recipes and install Conan dependencies
just configure  # Configure CMake with Ninja, the viewer and tests
just build
just test       # Run the native CTest suite
```

- For routine edits, rerun `just build` and the relevant tests. Use
  `just configure-incremental` to keep the CMake cache. On Windows the native
  recipes load MSVC through [windows-msvc-cmake.ps1](scripts/windows-msvc-cmake.ps1).
- Filter native Catch2 cases by name, for example
  `ctest --preset conan-relwithdebinfo -R BuildPipeline --output-on-failure`.
  Tests generally mirror `src/` under `tests/` and use `NODEHAMMER_FIXTURES_DIR`
  for data in `fixtures/`. Run `just odd` for an end-to-end conversion of the
  bundled detector to `build/odd.glb`.
- Run `just lint` for the repository's prek hooks. Some hooks rewrite files,
  so review the diff afterward.

## Where to make changes

nodehammer converts detector geometry into a semantic scene (`.nhb` or
`.nhb.zst`), then builds meshes for export to glTF/OBJ or interactive viewing.

- **Geometry and configuration.** See `src/ir/` for importers, exporters and
  scene representations. Edit FlatBuffers schemas in `schemas/`. CMake
  regenerates the headers. Selection rules live in `src/config/` and
  `src/selection/`. See [predicate expressions](docs/predicate-expressions.md).
- **Scene builds.** The CLI, native viewer and web builds share the GPU-free
  [BuildPipeline](src/tessellation/build_pipeline.hpp). Keep preparation,
  deferred wedge cutting and tessellation in that pipeline. Its phase numbers
  are part of the [web worker protocol](src/web/compute_worker.js). Cover
  changes in [the pipeline tests](tests/tessellation/test_build_pipeline.cpp).
- **Interfaces.** Public C++ headers live in `include/nodehammer/`. The CLI
  also runs inside other processes, including Python. Return errors through
  the CLI's existing handlers and avoid process exits in `src/cli/`.
- **Viewer.** Panels in `src/viewer/ui/` call `UiActions` for application
  operations. Use [ProjectFs](src/viewer/project_fs.hpp) for project files so
  the same code works with directories and archives.

## Browser testing

With the Emscripten SDK active in a Bash shell, run `just wasm` to build and
test, then `just wasm-serve` to exercise the local viewer. A gallery that loads
a published viewer cannot verify local renderer edits. For WebGPU changes, use
localhost or HTTPS and confirm the viewer selected WebGPU. An available adapter
alone does not rule out WebGL fallback.

## C++ conventions

Follow [STYLE.md](STYLE.md) and [.clang-format](.clang-format). Brace all
control-flow bodies. Prefer range loops, iterators or `.at()` unless the index
is known to be valid. Use ASCII punctuation in console output for Windows
compatibility.
