# Event display

Open **View > Events** and choose **Load ODD demo**. The two synthetic
collisions and the sensor example use the C++ event builder. You can also
start the native viewer with just the events, without loading any geometry.

```bash
nodehammer viewer open --event-demo
```

Use the arrows or the event key to switch collisions. **Frame event** fits the
event to the camera. **Detector** toggles the detector independently. Turn on
**Ignore detector cut** to keep tracks and deposits visible across a cutaway.
By default the event follows the same azimuth cut as the detector.

## Reproduce the ODD cutaway

From the repository root, with the built executable on your path, run

```bash
nodehammer viewer -i odd.nhb.zst -c fixtures/configs/odd_tracker.toml shot \
  --event-demo --event-world-scale 0.1 --event-full-azimuth \
  --angle-cut --cut-start 340 --cut-end 205 \
  --camera-target-x 0 --camera-target-y 0 --camera-target-z 0 \
  --camera-distance 377 --camera-yaw 27 --camera-pitch 64 \
  --shot-width 1120 --shot-height 840 --supersample 2 -o event.png
```

Use `open` in place of `shot` and omit the last line for an interactive view.
Event positions are in millimetres. The ODD detector uses centimetres, so
choose **cm** in the Events panel or supply 0.1 world units per mm. The
default scale is 1 for detectors in millimetres.

## Inspect the sensors on a track

With the bundled `odd.nhb.zst` loaded, choose **Load ODD demo**, select
`demo/sensors`, choose **cm** and click **Frame event**. Hide **Detector**
for a clear view of the five outlines or enable **X-ray** to see them through
material. This command opens a cutaway with the event visible in the gap.

```bash
nodehammer viewer -i odd.nhb.zst -c fixtures/configs/odd_tracker.toml open \
  --event-demo --event-key demo/sensors --event-world-scale 0.1 \
  --event-full-azimuth --angle-cut --cut-start 300 --cut-end 57 \
  --camera-target-x 5.1 --camera-target-y 0 --camera-target-z -49.5 \
  --camera-distance 27 --camera-yaw 55 --camera-pitch 25
```

Expand **Barrel pixels**. Rows 0 and 1 have different channel IDs on the
same sensor. Select either to turn that sensor's outline amber. Row 2 has
only an element ID, so there is an outline without a point. **Endcap pixels**
shows the same lookup on trapezoids. Select **Linked track** row 0 to
highlight the two sensors reached through a track state and a direct hit
link. Hide either hit collection to remove its outlines. Switch to `demo/1`
to clear the outlines and select **Frame event** to see the full collision.

**Sensor outlines** uses the original placements even when detector meshes
are merged. Outlines normally respect depth and event clipping. **X-ray**
(`--event-outline-xray`) disables depth testing for outlines only. Click a
hit or select a tree row to highlight a sensor. Clicking a detector module
directly is still future work.

The readout IDs are synthetic and live in memory. The example checks the
compressed fixture bytes and the unit scale. A different file, even a
recompressed copy, disables the outlines. Independently positioned objects
still draw. External JSON events do not carry this demo mapping.

## Load JSON

Open **View > Events** and choose **Open events…**. In the native and web
viewers the file stays local, even on a locked detector, and leaves the
saved project unchanged. **Unload** removes the overlay. For a JSON file
already in **Project**, right-click it and choose **Open events**.

The viewer detects Phoenix or EDM4hep from the collections inside each
event. If the file is inconclusive, choose a reader in **Events**. To
override detection up front, use the arrow beside **Open events…** or the
project file's context menu. Choose **Phoenix (GeV)**, **Phoenix (MeV)**
or **EDM4hep**. Automatic detection assumes GeV. A file mixing both formats
is rejected. A failed import keeps the previous event visible.

Import reads the entire file into memory. Only the selected event has
display geometry on the GPU. The arrows follow the file's key order,
which can differ from numerical event order.

You can navigate an event while the detector project is incomplete or still
loading. The viewer keeps the saved detector camera and cut settings during
an event-only session. Scripted captures with detector geometry require
both `--input` and `--config` and wait for the detector to finish loading.

The native `open`, `shot` and `bench` commands accept `--event-file`.
`--event-format` defaults to `auto`. Override it with `phoenix` or
`edm4hep`. Only Phoenix accepts `--event-energy-scale`. For the
[ATLAS AllCalo sample](event-data-and-outlines.md#rendering-stress-test-with-atlas-allcalo)
saved as `atlas.json`, use 0.001 to convert MeV to GeV.

```bash
nodehammer viewer open --event-file events.json
nodehammer viewer open --event-file atlas.json --event-energy-scale 0.001 \
  --event-key 8504001/330000 --event-cut 1
nodehammer viewer open --event-file events.json --event-format edm4hep
```

Without an event key the viewer opens the first event. Each collection has
visibility and colour controls. Cell and cluster thresholds apply to the
absolute energy in GeV. Negative deposits are blue. The command-line cut
initializes the cell thresholds. The counts show how many source rows have
display geometry before filtering. Changing events preserves controls for
collections with the same kind and name.

## Step through a running job

Start one viewer in a terminal. For a native window, run

```bash
nodehammer viewer open --event-port 8080
```

For a browser, use the [bundle](../README.md#building). With a separate
`just wasm` build, append `--web-assets build/emscripten/RelWithDebInfo`.
If the browser does not open automatically, open the printed URL including
`?liveEvents=1` in a single tab.

```bash
nodehammer viewer serve --live-events --port 8080
```

Both listeners use loopback and work without a detector. In a second
terminal at the repository root, send two synthetic events with the
[Python example](../examples/event_display/producer.py).

```bash
python3 examples/event_display/producer.py 8080
```

Inspect the first event in **View > Events**. The producer waits while you
orbit, pick rows or change cuts. Once the event appears, choose **Next**
to release one step. The next event keeps the camera and collection
settings. **Stop** ends the session, even during loading. Closing the
viewer cancels a pending step. When a job finishes or stops, you can
start another producer against the same viewer.

If a job crashes between events, choose **Stop** to free the viewer.
The browser can connect after the first event is sent. Once connected,
it renews a three-minute lease. A lost connection, sleeping computer or
frozen tab that misses this window cancels the pending event. A replacement
tab waits for control. Reload a disconnected tab to rejoin.

To try a locked detector, run the browser viewer with the bundled ODD tracker.
Select **cm** for **Detector units** after the first step arrives.

```bash
nodehammer viewer -i odd.nhb.zst -c fixtures/configs/odd_tracker.toml \
  serve --live-events --port 8080
```

To send your own event map, append `events.json` to the Python command for
Phoenix or `events.json --format edm4hep` for EDM4hep. Live input uses GeV
and accepts up to 32 MiB of JSON per event.

For a C++20 producer, run the [example](../examples/event_display/producer.cpp)
from a configured native tree.

```bash
cmake --build --preset conan-relwithdebinfo --target nodehammer_event_producer
build/RelWithDebInfo/nodehammer_event_producer 8080
```

Replace `makeScene` with your framework's conversion to `EventScene`. Call
[`showAndWait`](../examples/event_display/event_client.hpp) on the producer
thread for each step. After the final **Next**, call `finish()` to release
the session. The helper uses [Phoenix JSON](connector.md#phoenix-json) and
raises `NH1401` for unsupported data such as track states and detector
element references.

## Inspect an event object

Expand a collection in **Events** to browse the original rows. Scroll the
list inside a large collection to reach later rows. Dimmed rows are hidden by
visibility or energy controls. **Inspect only** marks collections with no
drawing layer. Select a row to inspect its source values.

You can also click a track, hit, vertex, cell, cluster or jet in the scene.
The tree opens the corresponding collection. The viewer highlights the
whole source row in white, including every segment of a selected track.
**Events** shows the collection name, zero-based row and original values in
event units. It also previews attributes, track states and linked cells with
weights when available. A missing momentum stays absent.

Picking uses the nearest event surface along the camera ray. It respects
collection visibility, energy cuts and event clipping. You can pick through
detector material. Hide the detector or use a cutaway to see an obscured
highlight. Curved shapes use analytic intersections, so clicks next to a
faceted edge can differ slightly from the rendered silhouette.

Click empty space or **Clear selection** to deselect. Hiding the selected
collection, filtering out the row or changing events also clears selection.
Dragging to orbit keeps the selection.

## What the display represents

- Tracks follow supplied trajectory points. Without a path the viewer marks
  available global positions. It does not extrapolate helices or infer a path
  from links to measurements.
- Hits and vertices use their supplied positions or shapes. An element ID
  alone can identify a sensor but provides no hit position.
- Calorimeter deposits and clusters use display towers. Direction-only data
  uses a nominal barrel and endcap envelope. Irregular cells use bounding
  boxes. Jets use cones. These approximations are for visual inspection.
- Muons, electrons, photons, missing energy and particle collections have
  no drawing layer yet. Their data stays in the event, as do rows without
  drawable coordinates.
- **Import notes** shows the first 100 diagnostics for the file. The
  EDM4hep reader groups repeated missing links by collection and relation.

See [event data and detector outlines](event-data-and-outlines.md) for the
data model and proposed detector catalog. The [event display design](event-display-design.md)
describes the live protocol and plans for hosted recordings.
