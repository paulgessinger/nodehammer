# Opening, saving and sharing events

**Proposal.** A physicist should be able to open a detector, inspect a private
run, then send a colleague either one reproducible example or a link into a
large recording. Opening the private run should leave the detector project
unchanged.

## What works today

- **View > Events > Open events…** adds a local overlay in the native and web
  viewers, including on a locked detector. **Unload** clears it. Adding files
  through the **Project** panel or a regular drop can put their bytes in the
  project. A project event file can be opened from its context menu.
- The [archive manifest](../src/viewer/project_manifest.hpp) names the detector
  config and geometry. The viewer also reads `[view]`, detector units and
  an optional opening event from the project.
- [CLI staging](../src/web/stage.cpp) can put an indexed NHE recording or
  a JSON map up to 64 MiB beside the archive and identify it in
  `nh_manifest.json`. [Browser publishing](../src/viewer/app.cpp) packages
  the working archive and runtime. Its sidecar carries only the archive
  and lock settings. Republishing a site this way drops its external
  recording, starting event and scale. Private overlays also stay local.

These commands show the same second event locally, in a browser and in a
static site. The detector in this example uses centimetres, so one mm of
event data spans 0.1 detector units. Without an explicit scale or an exact
[catalog match](event-catalog.md#matching-a-detector), the viewer assumes
millimetres. For events alone, omit both the detector and the scale.

```sh
nodehammer viewer detector.nhproj open --event-file run.nhe --event-index 1 --event-world-scale 0.1
nodehammer viewer detector.nhproj serve --event-file run.nhe --event-index 1 --event-world-scale 0.1
nodehammer project publish detector.nhproj --event-file run.nhe --event-index 1 --event-world-scale 0.1 -o site/
```

## Proposed user workflow

| Intent | Action | What a colleague gets |
| --- | --- | --- |
| Inspect privately | **Open events…** or connect a live producer | Saving or sharing the project adds no event data. |
| Send one example | **Include current event in project**, then save or download | One portable `.nhproj` that opens on the example offline. |
| Share a run | **Publish** and explicitly select a recording and starting event | The site loads the detector once and seeks into a separate recording. |

Show the active source in **Events** as **Local**, **Project**, **Published**
or **Live**. If a drop could be event data, offer **Open events** and
**Add file to project** before copying the bytes. **Unload** lasts for the
session. Reopening restores the saved default. Removing that default and
deleting the file are separate edits. Before saving or publishing, show
which event files will travel, including any ordinary project files.
Replacing a default must never silently discard the old file.

The [viewer project strategy](viewer-project-strategy.md) defines two web
modes. Native currently has no mode switch. The native **Open publication**
action below would add one.

| Mode | Native | Web |
| --- | --- | --- |
| Application | Open an editable archive or a watched project folder. Save archives to their path or save a copy. | Open a local archive. Recover via IndexedDB and download a copy. |
| Viewer | Proposed **Open publication** reads a local publication directory through its sidecar. | Open the site URL. Reload from the publication, leaving application recovery alone. |

A watched folder rejects file drops. Allow private overlays there, and
require an editable archive for **Include current event in project**.
Pack the folder into an archive first.

A locked publication permits navigation and private overlays. For persistent
edits, open a copy in Application mode. Today's web viewer also accepts
`?lock=0` for edits in place without IndexedDB recovery. Anyone who
can download the archive can read every member, including a bundled example
hidden by another source. Downloading only the archive leaves a separate
recording behind. Offer the whole publication for offline replay.

## Project and publication settings

The root `nodehammer.toml` inside the project names the detector files.
The detector scale and event table are optional. A bundled example is an
indexed NHE member, even for a single event.

```toml
[project]
config = "detector.toml"
geometry = "detector.nhb"
world_scale = 0.1  # detector units per mm

[events]
source = "events/example.nhe"
initial_index = 0
```

When packing a folder, `nodehammer project pack` keeps the detector scale
if the config and geometry blob match the entries in the root manifest.
The folder's recording stays private. Use `--event-file` to publish a separate run.

Use `nodehammer project info detector.nhproj` to check the saved settings
and files. The native viewer accepts `--event-index` or a unique
`--event-key` to select a different event in a bundled recording.

The separate `nh_manifest.json` next to the web runtime names the published
archive and any external recording. Its `events.source` is relative to the
site. The recording takes precedence over a bundled example. An explicitly
opened private source or live connection takes precedence over either.
Event selections apply only to their own source. A missing or ambiguous
event produces a diagnostic and leaves the detector available for inspection.

In the [web application](viewer-project-strategy.md), local edits are
recoverable via IndexedDB. A published URL reloads the deployment and
leaves that recovery copy alone. Download the archive and open it in the
application for persistent editing. The native application opens archives
and watched folders. A separate native **Open publication** action remains
future work.
