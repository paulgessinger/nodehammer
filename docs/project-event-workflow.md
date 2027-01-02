# Opening, saving and sharing events

Choose **Workspace** at the top right for the panels in this guide.
In the native macOS viewer, you can also choose **View > Workspace**.
Start with **File > Open archive…** and choose a detector project. The same
`.nhproj` works in the native and web applications. What you do next determines
which data travels with it.

| Goal | Action | What a colleague receives |
| --- | --- | --- |
| Inspect a run privately | **File > Open events…** or connect a producer | The project stays unchanged. |
| Share one collision | **Include current event in project…**, then save or download | A portable `.nhproj` that opens on that event offline. |
| Publish a run | **File > Publish package…** and choose a recording and starting event | A static site with a separate recording and shareable event links. |

## Inspect privately

Open a local recording in **Events**. This works even on a locked detector.
The source label tells you where the displayed event came from. **Local**
and **Live** are session inputs. **Project** names a member of the archive.
**Published** refers to a recording supplied by the site.

When dropping a file that could contain events, choose **Open events** to
inspect it privately. **Add file to project** puts the **entire file** in
the project, including every event, even if you only look at one. JSON and
XML can also hold ordinary project data, so the viewer asks about those too.
You can drop one detector archive together with a recording. The viewer
opens the detector and asks how to handle the recording.

Use **Unload** to clear the display for this session. Reopening the project
loads its saved default again. For a [live producer](event-viewer.md#step-through-a-running-job),
stop the live session before switching to a file. Playing a collision or
including it in a project leaves the producer waiting for your next step.

## Send one example

1. Open the detector and select an event. For a native folder or loose scene,
   choose **File > Create archive from scene** first. On the web, you can
   also drop the config and geometry into an empty project and select them
   in **Project**. The first event edit saves those selections in the manifest.
2. In **Project > Event settings…**, choose the detector units. **Auto** uses
   an exact [catalog match](event-catalog.md#matching-a-detector) when available
   and otherwise assumes millimetres. The **Events** panel's mm/cm controls
   override the units for the session.
3. In **Events**, choose **Include current event in project…** and confirm.
   The viewer captures the complete event, including hidden collections,
   associations and metadata. Filters and animation progress do not trim it.
4. Choose **File > Save archive** or **Save archive as…** on native, or
   **Download archive…** on web. Check the listed files before sharing.

A new example becomes the opening event. Previous examples stay in the
archive. Use **Clear default** in project event settings to stop loading the
example automatically. To delete its bytes, remove the file in **Project**.
You can also right-click an existing indexed NHE member and choose **Set as
default event source**.

The archive contains the included event's own metadata. The viewer does
not add a private file path, live endpoint, credentials or producer session
ID to the project settings. Check the event contents before sharing data
from a private run. Anyone with the archive can read **every** member.

## Publish a run

For many events, [pack JiveXML or JSON into an indexed NHE recording](events-cli.md)
once. Archive members are loaded into memory. A separate indexed recording
supports file seeks on native and HTTP range requests on the web.

Choose **File > Publish package…** in Workspace or in the native macOS
viewer. In Explore on other platforms and on the web, choose **Save and
share > Publish package…**. On a locked site this downloads a separate ZIP with
project editing locked. The original site stays unchanged. Private overlays
stay local unless you explicitly choose their file as a recording.

- **Project contents only** includes every project member, including any
  examples, without adding a separate run.
- **Include a recording** adds a separate file. Select an indexed `.nhe`
  or a JSON map. For JSON, check the format and energy units. Choose the
  initial event by zero-based index. Index 1 opens the second event.
- **Keep published recording** on the web reuses the site's recording.
  Keep the published start or choose another index. Following a link to a
  different event leaves the original start intact.
- **Lock project editing** limits editing in the viewer. It leaves event
  navigation, private overlays and downloads available.

On native, choose a new or empty output folder and click **Publish**. If
automatic discovery fails, set **Web runtime folder** to a matching web
build or installed runtime. On web, choose **Download package** and unzip
the resulting ZIP. Browser packaging accepts an external recording up to
64 MiB and can fetch a published recording from the same origin. For a
larger NHE file use native publishing or the CLI. JSON maps are limited to
64 MiB on both platforms.

Serve the resulting directory over HTTP or HTTPS. For indexed NHE, enable
[byte ranges](event-viewer.md#open-or-publish-a-recording) and disable extra
HTTP compression for the recording. Add `?eventIndex=1` to a published URL
to open the second event, or use **Sync to URL**. For offline deployment,
keep the entire folder and serve it locally. Downloading just the
`.nhproj` leaves the separate run behind.

A site can also override the detector units for its visitors. If the units
differ, downloading the archive prompts you about the difference. In an
editable project, choose **Project > Event settings… > Save site units in
project** to keep the site's scale in the archive.

These commands open the same second event in a native window, serve it
locally and publish it to a directory. The detector uses centimetres, so
one millimetre of event data spans 0.1 detector units.

```sh
nodehammer viewer detector.nhproj open --event-file run.nhe --event-index 1 --event-world-scale 0.1
nodehammer viewer detector.nhproj serve --event-file run.nhe --event-index 1 --event-world-scale 0.1
nodehammer project publish detector.nhproj --event-file run.nhe --event-index 1 --event-world-scale 0.1 -o site/
```

Use a clean deployment directory when replacing a run. The CLI leaves
earlier recording files in an existing destination. Removing a recording
from the site's settings does not revoke access to its old URL.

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
The folder's recording stays private. Use **Include current event in project…**
to add an example or `--event-file` when publishing a separate run.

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
