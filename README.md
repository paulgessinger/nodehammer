<p align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="docs/assets/logo-dark.svg">
    <img src="docs/assets/logo.svg" width="520" alt="nodehammer">
  </picture>
</p>

<p align="center">
  <a href="https://github.com/paulgessinger/nodehammer/actions/workflows/ci.yml"><img src="https://github.com/paulgessinger/nodehammer/actions/workflows/ci.yml/badge.svg" alt="CI"></a>
  <a href="LICENSE"><img src="https://img.shields.io/badge/license-MIT-blue.svg" alt="MIT license"></a>
  <img src="https://img.shields.io/badge/C%2B%2B-23-00599C.svg" alt="C++23">
  <img src="https://img.shields.io/badge/wasm-WebGPU%20%2F%20WebGL2-654FF0.svg" alt="WebAssembly">
</p>

<p align="center">
  <strong>Turn High-Energy Physics detector geometry into a scene you can actually fly through.</strong>
</p>

---

Detector geometries (ROOT/TGeo, DD4hep, GDML, GeoModel, …) are huge, deeply
nested, and built for simulation — not for looking at. nodehammer converts
them into a clean, semantically-tagged scene graph and renders it in
real time with a physically-based pipeline, natively or straight in the
browser.

```
   TGeo / DD4hep / GDML (Geant4) / GeoModel
              │
              ▼
    Semantic scene graph (.nhb / .nhb.zst)
    nodes · shapes · materials · deduplicated transforms
              │
       ┌──────┴──────┐
       ▼             ▼
  glTF / OBJ    Render IR (NHR8, FlatBuffers)
                       │
                       ▼
              Interactive viewer
        native (Metal / GLCORE / D3D11) · web (WebGPU / GLES3, wasm)
```

Every stage is driven by declarative TOML config — `keep_if`/`drop_if`
selection rules with a small predicate-expression language
(`tag.sensitive == "true" && any(path ~= "**/Pixels/**")`), material
remapping, and analytical boolean cuts — so you can go from "the whole
detector" to "just the Pixel barrel" without touching code.

## Status

### ✅ Implemented

- **Importers** include ROOT/TGeo, DD4hep and GDML through Geant4, switchable at
  build time (`NODEHAMMER_WITH_TGEO`, `NODEHAMMER_WITH_DD4HEP`,
  `NODEHAMMER_WITH_GEANT4`). Enable `NODEHAMMER_WITH_GEOMODEL` to snapshot
  [live GeoModel geometry](docs/geomodel-import.md) or import SQLite databases
  in a full build. See [GDML import](docs/gdml-import.md) for coverage
  and Homebrew build instructions. The [CMS benchmark](docs/cms.md) compares
  the TGeo and GDML importers on the same detector.
- **Exporters**: glTF/GLB and OBJ (render IR), plus the native `.nhb`/`.nhb.zst`
  FlatBuffers semantic-scene container — a documented, zstd-compressible
  [on-disk format](docs/nhs9-current.txt).
- **Analytical geometry surgery**: semantic-level azimuthal wedge cuts and
  boolean operations via [manifold](https://github.com/elalish/manifold),
  correct on non-manifold swept primitives, cooperative with UI progress.
- **Projects** support opening and saving `.nhproj` archives, automatic browser
  persistence in IndexedDB and sharing views by URL. Publish a static site
  with `nodehammer project publish` or **File > Publish package** on native and web.
  The [staging script](scripts/stage_wasm_viewer.sh) lists the runtime files
  to serve alongside the project archive and manifest.
- **[Event display](docs/event-viewer.md)** supports local files, indexed replay,
  live debugging and monitoring in the native and web viewers.
- **Viewer rendering pipeline**
  - Full offscreen HDR pipeline with ACES / Reinhard / AgX tonemapping and
    exposure control
  - GTAO screen-space ambient occlusion with selectable quality presets
    on all backends except WebGL2
  - Nishita single-scattering atmospheric sky (real Rayleigh + Mie, a real
    sun disc) baked into the IBL pipeline, plus a visible background dome
  - Adjustable Studio lighting, a cut-following wedge light and optional
    directional shadows
  - FXAA 3.11 antialiasing with adjustable edge search and subpixel blending
  - Progressive antialiasing for still views, with up to 32 samples
  - [Calorimeter hull LOD](docs/calo-moire-plan.md) that switches between
    detailed layers and a convex hull based on each stack's size on screen
  - Optional dynamic render scaling during navigation and a power-saving
    idle profile that renders on demand and caps the idle frame rate
  - Live ImPlot performance graphs in the debug panel
  - High-resolution, supersampled [PNG export](docs/png-export.md) on all
    five backends, with runtime checks recorded for Metal and D3D11
- **Builds on macOS, Linux, and Windows** natively (Metal, GLCORE, and D3D11
  respectively), plus a wasm build targeting both GLES3 and WebGPU from one
  configure. The [browser shell](web/index.html) checks the WebGPU adapter
  and required depth format before choosing a backend. All five configurations
  build and run the headless test suite in CI.
  The browser normally runs tessellation and boolean cuts in a
  [compute worker](src/web/compute_worker.js). On compact touch devices,
  it defaults to a cooperative main-thread build to save memory. Use
  `?compute=worker` to request a worker or `?compute=main` to disable it.
- **Modern C++**: C++23 throughout (`<print>`, the works); requires
  GCC ≥ 14, Clang ≥ 18/libc++, or MSVC ≥ 19.37.

### 🚧 Planned / in progress

- **Pending verification** includes [visual inspection of full-detector and LAr GeoModel
  imports](docs/geomodel-import.md#prototype-result-2026-10-16) and
  [PNG checks](docs/png-export.md#remaining-verification) on Windows,
  Linux OpenGL, WebGL2 and WebGPU.
- **[Rendering proposals](docs/viewer-rendering-fidelity-strategy.md)** include
  HDR environments from files, bloom and additional material properties.
- **[Project editing](docs/viewer-project-strategy.md)** includes planned
  editor windows, per-file saves and switching between named projects.
- The [desktop release plan](docs/desktop-app.md) covers CI builds, local
  notarization and Sparkle updates for the macOS app.
  [Single-instance viewing](docs/viewer-single-instance.md) is a separate proposal.

## Project model: the archive is the project

> One `ZipWorkingSet` is both the thing you **author** (edit / curate / drop
> files into) and the thing you **publish** (serialize → host → share).
> Authoring and publishing are the same object flowing in two directions.

A nodehammer project is a **`.nhproj`** archive: a ZIP container holding the
config, geometry, and materials for a scene, plus an optional root
`nodehammer.toml` that makes it self-describing. The same archive opens
natively, in the browser, and behind a published link.

[Include a single event](docs/project-event-workflow.md) for offline replay,
or publish an entire run alongside the detector. Opening events privately
leaves the project unchanged.

| Term | Meaning |
|---|---|
| **Working set** | the live, editable in-memory project (`ZipWorkingSet`) — what the viewer edits |
| **Archive** | a serialized `.nhproj` of a working set — the portable, publishable unit |
| **Project manifest** | root `nodehammer.toml` *inside* the archive: `[project]` roots and units, `[events]` example and `[view]` initial steer |
| **Sidecar** | `nh_manifest.json` next to `index.html` — names the archive and optional external recording, with lock and view settings |
| **Steer** | view-state (camera, angle cut, rotation, toggles) — the ephemeral per-link layer, committed to the URL query |
| **Provenance** | `Empty \| Local(name) \| Remote(url)` — where the working set came from; drives persistence and posture |
| **Package** | the self-contained static folder emitted by **Publish** — drop it on any static host, zero server code |

The web build has **two postures from one wasm binary**, branched on whether a
sidecar is present:

- **Application mode** (no sidecar) — empty start, editable, native-like; the
  working set auto-persists to IndexedDB and restores on reload. *Your document.*
- **Viewer mode** (sidecar present) — fetches the archive, content **locked**,
  re-fetched from source on reload. *A publication.*

Content-lock is a deployment property of the sidecar; **steer is never frozen**,
so a shared link keeps camera and cuts live. The only viewer→app bridge is
explicit: save the `.nhproj` and open it in application mode.

Full design of record, including backend mapping and mode transitions:
[docs/viewer-project-strategy.md](docs/viewer-project-strategy.md).

## CLI

```
nodehammer convert   # geometry in, anything out — the pipeline
nodehammer upgrade   # rewrite an NHB geometry in the current format
nodehammer inspect   # summary | tree | tags — ask about a scene
nodehammer config    # validate | flatten — TOML and Lua configs
nodehammer project   # pack | publish | info — .nhproj archives
nodehammer events    # pack | list | extract | recover — NHE recordings
nodehammer viewer    # open | serve | shot | bench — the app
nodehammer skills    # list | install — the agent skills shipped in the binary
```

See the [CLI design](docs/cli-design.md) for the original command structure
and the [recording guide](docs/events-cli.md) for `nodehammer events`.

`convert` spans the whole pipeline, and **the output format decides how far it
runs**: `-o scene.nhb` stops at the semantic scene, `-o scene.glb` tessellates
first, and asking for both in one command is one pass rather than two.
Tessellation is lossy by construction — solids become triangles — so `.nhb` is
the faithful stop and `.glb` is a one-way door.

```bash
nodehammer project pack -c scene.toml -i odd.xml -o odd.nhproj
nodehammer viewer odd.nhproj serve          # open it in a browser
nodehammer project publish odd.nhproj -o site/
```

### Agent skills

`--help` says what the flags are. It does not say which command blocks until a
human closes a window, which output is a stable contract and which is prose for
a reader, or that a missing importer is a compile-time option rather than a
broken file. [`skills/nodehammer/SKILL.md`](skills/nodehammer/SKILL.md) says
those things, and it ships **inside the binary** — so installing nodehammer,
by any route, is enough to have it:

```bash
nodehammer skills install                  # ~/.agents/skills, linked from ~/.claude
nodehammer skills install --scope project  # this repository instead
nodehammer skills list                     # what this build carries
```

The real copy goes to `.agents/skills/<name>/`, the cross-agent location read by
Claude Code, Codex CLI, Gemini CLI, Copilot and Cursor alike. `.claude/skills/`
gets a **symlink** to it — Claude Code reads only its own directory but follows a
link out of it, so one copy serves both and they cannot drift. That link is
created only if `.claude/` already exists; inventing a config directory for a
tool you may not have is not this command's business.

Because the bytes are compiled in, `uvx nodehammer skills install` works exactly
the same way — the wheel's `nodehammer` command and the compiled executable are
one implementation, so there is no packaging knob to get wrong and no way for a
development install to carry a different skill than a released one.

This repository links its own skill into `.agents/skills/` and `.claude/skills/`,
so a checkout is already live. That also means `skills install --scope project`
*here* refuses without `--force`, which is the point: those links go to the
source file, and writing through one would edit the tree.

## DD4hep plugins that require the global detector

Some detector plugins, including ALLEGRO's k4geo readout segmentation, look up
constants and geometry through `dd4hep::Detector::getInstance()`. The default
XML importer creates a private detector. In a DD4hep-enabled native build,
opt into the global detector for these plugins:

```bash
nodehammer convert -i ALLEGRO_o1_v03.xml --dd4hep-global -c scene.toml -o allegro.glb
```

Source the experiment's DD4hep/plugin environment first. The flag works before
or after the subcommand, including `inspect`, and applies only to DD4hep XML
loading. It loads one compact into a fresh default detector and leaves it alive
until process exit. An already populated detector or a second global import is
rejected; nodehammer never resets or replaces an existing detector. Selection
and export run normally in the same process, with plugin output on stderr.

If a plugin calls `exit()` during XML import, the native CLI prints `NH0302`
before exiting. In private-detector mode the warning suggests retrying with
`--dd4hep-global`. Successful imports and caught exceptions do not trigger it.
This uses `atexit`: it does not catch `abort()`, `_Exit()`, or fatal signals,
and it preserves the plugin's exit status.

The flag is also available through `runCli` and the Python console script in
DD4hep-enabled builds. Programmatic callers can pass backend options explicitly:

```cpp
auto result = nodehammer::readSemantic("detector.xml", {
    .importerOptions = {{"dd4hep.useGlobalDetector", true}},
});
```

```python
import nodehammer as nh

result = nh.read_semantic(
    "detector.xml",
    importer_options={"dd4hep.useGlobalDetector": True},
)
```

Omitting these options keeps private-detector behavior. Each call or CLI
invocation owns its options; they do not affect subsequent calls. Supplying
DD4hep options for another format, or without the backend compiled in, raises
`NH0105`. Unknown keys and incorrect value types also raise `NH0105`; values
are not coerced. The option map accepts `bool`, signed 64-bit integers, `double`,
and strings (Python: `bool`, `int`, `float`, `str`). Backends declare supported
keys and defaults; `dd4hep.useGlobalDetector` is a boolean defaulting to `false`.
Explicit options, including `false`, must belong to the selected backend.

Global mode rejects an already populated detector and any second load,
including retries after a failed load. It never destroys the singleton.
Applications that already own a detector can use `fromDD4hep(detector)`.

The exit-warning handler and stdout redirection remain native executable
policy. Library and Python calls do not install a process exit handler; a
plugin that exits can terminate their host process. No helper executable or
subprocess is required.

## Building

Dependencies are managed with [Conan](https://conan.io/); builds with CMake + Ninja.

```bash
just deps       # export local Conan recipes and install dependencies (viewer=True)
just configure  # cmake --preset conan-relwithdebinfo
just build
just test
```

On macOS with Xcode 26 or newer, run `just app` after `just deps` to build
[the desktop viewer](docs/desktop-app.md). Open `build/app/Nodehammer.app`
in Finder or run `open build/app/Nodehammer.app`. This development build
is signed ad hoc and has no automatic updates.

For an Apple silicon app with the web runtime included, activate Emscripten
and run [`just app-candidate`](docs/desktop-app.md#2-build-a-movable-app-locally-and-in-ci).
The ZIP and its build manifest go to `build/app-candidate/`. CI packages
the same files as `macos-app-candidate-arm64-<attempt>`. Both builds include
[Sparkle](docs/desktop-app.md#3-add-sparkle-to-the-app) with checks disabled.
The [maintainer workflow](docs/desktop-app.md#maintainer-commands) enables
updates, signs with Developer ID and notarizes the disk image locally.
Stable GitHub releases wait in draft until `just publish-macos vX.Y.Z`
verifies the CI assets and attaches the signed Mac build.

To build the native executable with a co-shipped WASM runtime for `viewer serve`
and `project publish`, activate Emscripten and build the bundle:

```bash
source ~/emsdk/emsdk_env.sh
just bundle
build/bundle/bin/nodehammer viewer serve --no-browser
```

`just bundle` prepares both Conan configurations, builds both halves, installs
them under `build/bundle`, and checks that the executable serves the runtime
without `--web-assets` or `NODEHAMMER_WEB_ASSETS`. Use `just bundle-build` for
incremental rebuilds, or `just bundle-install` to assemble existing builds and
`just bundle-check` to check them. Both builds use RelWithDebInfo. The native
build has the same importer options as `just configure`.

For native Geant4/GDML, DD4hep/ROOT and GeoModel SQLite support from installed Homebrew packages,
use `just bundle-homebrew` instead of `just bundle`. `just configure-homebrew`
also configures these backends independently. Subsequent `just bundle-build`
runs preserve those options. The WASM build keeps its existing importer set.
See [the Homebrew backend instructions](docs/gdml-import.md#homebrew-development-build)
for the DD4hep plugin environment needed when importing detector XML.
These native backends remain linked to your Homebrew installation; the bundle
does not copy their libraries.

The runtime lives in `share/nodehammer/web` beside `bin/`; keep those directories
together when moving the bundle. To choose another install prefix, pass
`just --set bundle_dir /absolute/path bundle` (use the same override for later
rebuilds and checks).

Or drive `conan`/`cmake` directly — see the [Justfile](Justfile) for the
exact flags, including the Emscripten/wasm targets (`just wasm-deps`,
requires [emsdk](https://github.com/emscripten-core/emsdk)) and the
spack-based dev configuration (`configure-full`) that turns on the TGeo and
DD4hep importers together.

Key CMake options:

| Option | Purpose | Status |
|---|---|---|
| `NODEHAMMER_WITH_VIEWER` | Build the sokol/Dear ImGui interactive viewer | ✅ |
| `NODEHAMMER_BUILD_APP` | Build Nodehammer.app with the viewer and native dialogs (macOS, default OFF) | [Desktop app](docs/desktop-app.md) |
| `NODEHAMMER_WITH_TGEO` | ROOT/TGeo importer | ✅ |
| `NODEHAMMER_WITH_DD4HEP` | DD4hep importer | ✅ |
| `NODEHAMMER_WITH_GEANT4` | GDML/Geant4 importer | ✅ GDML via Geant4 (requires GDML support) |
| `NODEHAMMER_WITH_GEOMODEL` | Live GeoModel adapter, plus SQLite import in full builds | [Fidelity notes](docs/geomodel-import.md) |
| `NODEHAMMER_FETCH_GEOMODEL` | Build pinned GeoModel Core, plus IO in full builds (default OFF) | [Build notes](docs/geomodel-import.md) |
| `NODEHAMMER_BUILD_TESTS` | Build the Catch2 unit-test binary | ✅ |
| `NODEHAMMER_CONNECTOR_ONLY` | Build the C++20 connector SDK with optional geometry backends | [Connector guide](docs/connector.md) |
| `NODEHAMMER_BUILD_SHARED` | Install `libnodehammer`, `libnodehammer_connector`, public headers and CMake package | ✅ |

With `NODEHAMMER_BUILD_SHARED=ON`, `cmake --install` adds both shared libraries,
`include/nodehammer/`, and a package config, so a consumer needs only:

```cmake
find_package(nodehammer CONFIG REQUIRED COMPONENTS Shared)
target_link_libraries(app PRIVATE nodehammer::shared)
```

No `find_dependency` for zstd, flatbuffers, manifold or the rest — the shared
library absorbs them. `ci/verify-shared-install.sh` checks the package and,
on ELF, checks that nothing third-party or internal escaped into the export
table. CI runs it on every native platform.

**A consumer needs only C++20.** nodehammer itself is built as C++23, but the
installed headers do not require it, and the exported target asks for no more
than `cxx_std_20`. `ci/shared_consumer` compiles at exactly that floor, so a
public header reaching past it fails there rather than in your build.

On Windows the library and its consumer must agree on the C runtime (`/MD` vs
`/MT`) and on `_ITERATOR_DEBUG_LEVEL` — so a Debug consumer needs a Debug
`nodehammer`. This is not specific to nodehammer; it is what passing `std::`
types across a DLL boundary requires, and mismatches usually surface as heap
corruption rather than as a link error.

## Try it

The repo ships a real detector fixture — the Open Data Detector — ready to convert:

```bash
just odd    # full ODD → glb (see the Justfile for single-stave recipes too)
build/RelWithDebInfo/nodehammer viewer open
```

### Viewer modes

Published packages open in **Present**. Move the pointer to reveal playback
controls and choose **Explore**. The bar fades away when idle. Press **H**
to switch between Present and the previous desktop mode. To start a local
project or event in Present, use `nodehammer viewer odd.nhproj open --present`
or `nodehammer viewer open --event-file run.nhe --present`.

**Explore** is the starting point for local files and live sessions. Open a
project, overlay your own events or browse the detector in the left sidebar.
Use **Cut** to drag the edges of a wedge, or **View** for camera and lighting
controls. Opening a private event leaves the published project unchanged.

Choose **Workspace** at the top right for dockable panels, precise cut inputs,
rendering settings and diagnostics. The **File** and **View** menu paths below
refer to Workspace. Switching modes keeps the current scene and camera.
The compact mobile controls stay available under **Web > Compact controls**.

### Keeping your viewer project

With no project or input arguments, `nodehammer viewer open` resumes your
last loose files or opens the current directory. To start a loose project,
choose **File > Close project**, then drop the files into the viewer. You can
quit and resume those files on the next ordinary launch. Explicit inputs and
event sessions leave that recovery slot alone. If recovery is unavailable,
the viewer warns you and prompts you to save before quitting.

When closing or replacing a project with unsaved changes, choose **Save**
or **Save archive as** to keep a `.nhproj`, **Discard** to continue without
saving, or **Cancel** to keep working. The native viewer also asks before
quitting with unsaved archive edits. In the web viewer, check that **Download
archive** completed before choosing **Discard**.

The web application keeps one recovery copy per browser origin. If you see
an autosave warning, download your changes before leaving. A failed restore
or a saved project found after you started editing pauses autosave for that
tab so the earlier copy survives. Reload to try restoring it again.
If the saved copy is unreadable, **File > Replace saved copy** lets you
confirm replacing it with your open project. An empty project deletes
the saved copy.

### Viewer background

Use **View > Render Quality > background** to select the sky or a solid color.
With Studio lighting, the sky option shows the fixed studio backdrop.
Choosing a solid color keeps Studio lighting and shadows active.
For a white figure, pass `--background white` to `viewer shot`. The same
option works with `open` and `bench`. Choose `sky`, `white`, `black`, `dark`
or a six-digit RGB value such as `3a7bc8`.

A published viewer accepts `?background=3a7bc8`. A project can set
`background = "white"` in the `[view]` section of `nodehammer.toml`.
CLI and URL choices take precedence over the project. These choices leave
the saved background preference intact. Events start with a dark backdrop
unless a background was specified. Toggle **Dark background** in **Events**
to switch back and forth.

### Progressive antialiasing

Open **View > Render Quality > progressive AA** to smooth thin detector layers
and edges. The viewer saves the sample count. Start with **8** (the default),
try **16–32** for dense geometry, or set **1** to turn it off.

While you move, the viewer renders one sample per frame. After 0.2 seconds
of stillness, the default setting redraws the scene **eight times**, once
per frame. The viewer averages those new samples and keeps the result until
the view changes. Higher counts take longer and use the same amount of GPU
memory. Samples span one scene pixel below 1× render scale and one output
pixel at 1× and above.

If enabled, FXAA runs normally during navigation and when progressive AA is
off. For stills, the viewer halves FXAA subpixel blending at 2–3 samples and
skips FXAA at 4 or more to keep fine details sharp. Debug views and benchmarks
bypass progressive AA. PNG exports use their own antialiasing settings.

### Lighting a cutaway

The viewer starts with the detector intact. Choose **Capped** in Explore
or **Boolean** in Workspace to cut a wedge with closed faces. The viewer
previews the opening while you drag and rebuilds the caps when you release.
Choose **Open** (called **Shader** in Workspace) for an uncapped cut.

Use `--angle-cut`, `?angleCut=1` or `angle_cut = true` under `[view]` in
`nodehammer.toml` for a capped cut. For shader clipping, add
`--shader-angle-cut`, `&booleanCut=0` or `boolean_cut = false`, respectively.
With `--angle-cut --no-shader-angle-cut`, the viewer hides only whole
instances inside the wedge.

The viewer starts with **Studio** lighting and remembers your settings.
To switch back to Studio, enable **PBR lighting** in Workspace and choose
**View > Lighting > sky model > Studio**.
Rotate the lights around the beam axis, tilt them toward an endcap and adjust
their intensity. The reflections move while the dark backdrop stays fixed.

With an angle or boolean cut active, enable **wedge light** to shine through
the middle of the opening. It follows the cut with any sky. Use its **tilt**
to aim toward either endcap.

**Cast shadows** lets the studio's main light and the wedge light cast shadows
at the same time. Each active light uses its own filtered 2048 × 2048 depth
map. Moving the camera reuses both maps. Turning a light updates only its
map. Changing the cut updates both. Turn shadows off if those edits are
slow on a large scene.

### Calorimeter reflections

If thin layers shimmer as you orbit, enable **PBR lighting** and open
**View > Render Quality > stack prefilter (AA)**. Try **calorimeter filter**
at **0.5**. At **0** (the default), each layer keeps its metallic response.
At **1**, layers too small to resolve take on the matte finish of the
distant hull. The viewer saves this setting.

The filter applies to merged stacks tagged with `average_material_stack = true`,
such as the [ODD calorimeter staves](fixtures/configs/odd/calorimeters.toml).
It leaves individually resolved layers and untagged meshes unchanged.

### Event display

Open **View > Events** and choose **Open events…** in the native or web viewer
to overlay Phoenix JSON, EDM4hep JSON, [ATLAS JiveXML](docs/event-viewer.md#load-jivexml)
or an experimental NHE recording without adding it to the detector project.
The viewer detects the format. Use the arrow beside the button to choose a
reader or select Phoenix input in MeV. You can also start with events alone
or try a [synthetic collision over the ODD tracker](docs/event-viewer.md).

```bash
build/RelWithDebInfo/nodehammer viewer open --event-file events.json
build/RelWithDebInfo/nodehammer viewer -i odd.nhb.zst -c fixtures/configs/odd_tracker.toml open \
  --event-demo --event-world-scale 0.1 --angle-cut --cut-start 340 --cut-end 205
```

To [step through a running job](docs/event-viewer.md#step-through-a-running-job),
start `viewer open --event-port 8080` or `viewer serve --live-events --port 8080`.
The Python and C++ examples wait for **Next** or **Stop** after each event.
The [Geant4 producer](docs/framework-events.md) also records each step.
[Publish a replay](docs/event-viewer.md#open-or-publish-a-recording) for
browser access by event key, or [follow a live job](docs/event-viewer.md#follow-a-running-job)
when intermediate events may be skipped.

### …in a browser

Open the [detector gallery](https://paulgessinger.github.io/nodehammer/) and
choose a cutaway to fly into its live nodehammer view. **Compare with preview**
lets you slide between the simplified model and the live scene. The
[catalog](https://paulgessinger.github.io/nodehammer/catalog.html) lists all
published presets and their inputs.

You can also open the viewer directly.

| | |
|---|---|
| [`/app/`](https://paulgessinger.github.io/nodehammer/app/) | the open application — empty start; drop a `.nhproj` or loose config/geometry files onto it |
| [`/odd/`](https://paulgessinger.github.io/nodehammer/odd/) | the full Open Data Detector, preconfigured and content-locked |
| [`/odd-simple/`](https://paulgessinger.github.io/nodehammer/odd-simple/) | the simplified ODD — same, lighter to build |

Run `just gallery` for a local preview using the hosted viewers. After
`just wasm-release`, `just pages-site` builds the gallery with a local app and
ODD viewers. See [the site build instructions](docs/site/README.md) for
including locally built examples.

## Project layout

```
src/           core pipeline: cli, config, ir (intermediate representation),
               scene building, tessellation, selection, the viewer, web glue
shaders/       sokol-shdc GLSL sources for the full render pipeline
schemas/       FlatBuffers schemas (render.fbs, semantic.fbs)
profiles/      Conan profiles (Emscripten cross-compilation)
recipes/       local Conan recipes for viewer dependencies and build tools
fixtures/      sample detector geometries and configs
docs/          format specs and design docs (nhb format, predicate expressions,
               orbit navigation, rendering-fidelity strategy, PNG export)
web/           browser viewer entry point
```

## License

MIT © Paul Gessinger — see [LICENSE](LICENSE). License texts for vendored
assets live under [LICENSES/](LICENSES). Conan builds collect dependency
licenses, including [Font Awesome](recipes/fontawesome/README.md) and
[Inter](https://rsms.me/inter/), in
`THIRD-PARTY-NOTICES.txt`.

### Embedding the connector

Use the [C++20 connector](docs/connector.md) to read and write experiment
geometry as NHB files or bytes. Link `nodehammer::connector` from an installed SDK
or build it in your project with FetchContent and `NODEHAMMER_CONNECTOR_ONLY=ON`.
It reuses existing ROOT and DD4hep installations.
