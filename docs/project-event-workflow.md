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
  config and geometry. The viewer also reads `[view]`. There is no default
  event source in the archive.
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

## Proposed storage and selection rules

Keep the existing `.nhproj` container. Add an optional detector scale to
`[project]` and an optional `[events]` table for one offline example.
This `nodehammer.toml` syntax is illustrative.

```toml
[project]
config = "detector.toml"
geometry = "detector.nhb"
world_scale = 0.1  # detector units per mm, here cm

[events]
source = "events/example.nhe"
initial_index = 0
```

Resolve the source as an archive member through [ProjectFs](../src/viewer/project_fs.hpp).
Use an [indexed NHE recording](event-recording.md) even for one event.
Save the complete event with its associations, independently of visible
cuts or animation progress.

Apply the detector scale to private, live, published and bundled events.
An explicit session override wins, followed by the configured detector
scale, then an exact catalog match for the event, then 1. Show the unit
choice. Publish a configured scale as `events.worldScale` even without a
recording. Leave this field absent when no scale is configured so that a
fallback for one event cannot mask a catalog match for another.

Archive members materialize in memory. Keep large recordings outside the
archive, with the existing sidecar's `events.source` relative to the site.
Both publishing paths should write the same sidecar. Use immutable filenames,
HTTP range reads on web and indexed file reads on native.
[Pack JiveXML or JSON](events-cli.md) once for replay.

1. Pick one source. Explicit local file or live input takes precedence,
   followed by the publication source, then the bundled example. Stop a live
   session before switching to a file.
2. Select within that source. An explicit ordinal or unique key overrides
   its own default, then fall back to index zero. A shared `?eventIndex=1`
   applies only to the publication's chosen recording. Never carry a selector
   across sources. Report missing records and ambiguous keys. Keep the
   detector usable if its event fails to load.
3. Keep [detector revision and scale checks](event-catalog.md#matching-a-detector).
   Suppress incompatible sensor outlines. Seeking or replaying an animation
   must neither rebuild the detector nor advance a waiting producer.

Keep local paths, live endpoints, credentials and producer session IDs out
of saved defaults and links. Require explicit export to turn a live step
into an offline example. A published project never starts a listener.

## Suggested first release

Start with one explicitly included example. Keep full runs external until
we have measured browser memory for larger archives. Open a native publication
through an explicit **Open publication** action so that opening a watched
project directory keeps its current behavior.

Use the same acceptance check on both platforms. Open a detector, attach
a private recording and save. A clean reopen should contain only the detector.
Include one event and reopen offline to check the event key, detector scale,
associations and camera. Publish the full run separately and open a link to
the second event. Verify that downloading the archive alone contains only
the explicitly included example and no local paths or live connection details.
