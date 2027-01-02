# Event display

In Explore, choose **File > ODD demo event** in the native macOS viewer
or **Open > ODD demo event** in other viewers. The two synthetic
collisions and the sensor example use the C++ event builder. You can also
start the native viewer with just the events, without loading any geometry.

```bash
nodehammer viewer open --event-demo
```

Use the arrows or the event key to switch collisions. **Frame event** fits the
event to the camera. **Detector** toggles the detector independently.
By default, a wedge cut removes only detector geometry. Uncheck **Ignore
detector cut** to apply the same cut to event objects, sensor outlines and
picking. Native `open`, `shot` and `bench` accept `--event-follow-cut` for
this behavior. `--event-full-azimuth` explicitly selects the default.

Detector exposure, contrast, saturation, tone mapping and ambient occlusion
leave event colors and sensor outlines unchanged. Transparent overlays and
antialiased edges still blend with the detector or sky behind them.

## Play a collision

Choose **Play collision** in **Events** to animate the current event. Rotate
the camera to see the two incoming beams along the detector's Z axis. Viewed
end-on, the beams appear as contracting rings. A flash at the origin sends a
pulse across the actual tracks, hits, jets and calorimeter deposits. The
2.4-second animation illustrates distance from the origin. Its timing and
light effects are artistic and carry no measured time or energy information.

The playback controls are also available under **Controls > Events** in
the compact web layout. All three options are off by default.

- **Hide unlit** hides each part of the event until the pulse reaches it.
  With this option enabled, sensor outlines and event picking in the scene
  also pause until the sweep finishes. Detector geometry stays visible if
  enabled. Leave **Hide unlit** off to see a dim preview of the entire event.
- **Cycle events** starts with the current event in a multi-event file or
  the ODD demo. After each sweep, the viewer holds the result for 1.2 seconds,
  then advances. After the last event, it returns to the first. Empty events
  stay on screen for 1.2 seconds without a sweep. Uncheck **Cycle events**
  to stop, even during a seek. Minimizing the native viewer pauses cycling.
  For published recordings, each pass can fetch the event data again.
  Open a local copy for continuous playback without repeated downloads.
- **Auto** plays the effect whenever you select another file event or
  receive a new blocking live step. You still control when to advance.
  Cycling works independently of **Auto**.

**Skip collision** immediately restores the ordinary display and stops
cycling. Picking an event object or selecting an inspector row stops the
loop so you can inspect the selection. Cycling also stops when you navigate
manually, open another source, enter a debug view or export a screenshot.
A load error or a live producer taking over ends the loop too.

Live events never cycle. **Next** and **Stop** remain available during
playback. To animate a monitoring sample, choose **Pause** first. Playback
preserves filters and recorded data. Screenshot exports and benchmarks use
the ordinary display.

## See events through the detector

Use **Events > X-ray** to reveal the parts of an event hidden behind detector
material. Occluded portions appear dimmer. You can use X-ray with **Sensor
outlines** turned off or with events that have no sensor links.

- **Off** (default) lets the detector obscure event objects and outlines.
- **Selected** reveals the selected object and its visible sensor outlines.
  Selecting a track also reveals its linked hits. Selecting a cluster reveals
  its linked calorimeter cells. With no selection, this works like **Off**.
- **All** reveals every visible event collection and any enabled sensor outlines.

X-ray respects visibility, opacity, energy thresholds and event clipping.
Where several event objects overlap behind the detector, you see the
nearest one eligible for the chosen mode. Use **Selected** to follow a
track behind a cluster.

Native `open`, `shot` and `bench` accept `--event-xray off`, `--event-xray selected`
or `--event-xray all`. For a scripted capture without a selection, use
`--event-xray all`.

## Adjust calorimeter towers

Open **Events > Calorimeter** when cells or clusters have energy-dependent
lengths. The same scale applies across events. Changing it keeps the camera,
selection and energy cuts. The inspector always reports the signed source
energy, and cuts always use its absolute value.

- **Quantity** uses either the magnitude of the energy or its transverse
  component, `|E| sin(θ)`. The angle is the direction from the interaction
  point to the deposit, independent of any shower orientation.
- **Scaling** defaults to **Asinh**. Small deposits have nearly linear
  lengths and large deposits are compressed. With `x = quantity / 10 GeV`,
  choose `x`, `sqrt(x)`, `log(1 + x)` or `asinh(x)`. The viewer multiplies
  the result by 10 GeV and **Scale** (default 30 mm/GeV).
- **Max length** defaults to 1,800 mm. Each tower is at least as long as
  its width unless the maximum is smaller. Drag either slider and release
  to apply, or Ctrl-click to type a value.
- **Direction** appears for projected towers. **Outward** starts them
  at the projected surface. **Centered** places their midpoint there.
  Measured centroids stay centered, planar cells start at their plane,
  and explicit lengths and irregular cell geometry remain unchanged.

For example, a 1,201 GeV cluster at η = 4.17 draws a 1.64 m tower with
the defaults. Switching to transverse energy shortens it to about 0.61 m.
These lengths encode energy for display and do not measure shower depth.

## Project towers onto detector surfaces

For cells and clusters given only by angles, the viewer casts a ray from
the interaction point and places the tower at the first marked detector
surface it meets. Hiding a branch, cutting a wedge or switching between
simple and detailed rendering leaves these positions unchanged. The viewer
uses the original detector geometry, including placements omitted by the
display rules.

Mark envelope volumes by their exact, case-sensitive logical volume names
in the detector configuration. For example, a Lua configuration can include

```lua
config { calorimeter_volumes = { "EMBarrel", "EMEndcap" } }
```

In TOML, set `calorimeter_volumes = ["EMBarrel", "EMEndcap"]` at the top
level. The [ATLAS configuration](../fixtures/configs/lua/atlas/shared/scene.lua)
marks seven liquid-argon volumes. Projection estimates the front of the
calorimeter. It cannot identify a readout channel or the sampling layer
that measured the energy. Explicit positions, `display.radius` and
`display.z` take precedence. Planar and irregular cells keep their geometry.

**Events > Calorimeter > Use detector surfaces** is on by default for
configured detectors. Switch it off to compare with the nominal barrel
(radius 1,800 mm) and endcaps (|z| = 3,600 mm). Each ray that misses all
marked volumes uses this same fallback independently. With no markings,
no matching names or a conflicting event detector revision, all angular
towers use the nominal surfaces. The projected and fallback counts include
cells and clusters before energy cuts. Projection preserves signed energies,
selection and cuts.

Choose a few large envelopes. The viewer uses exact radial profiles for
coaxial, full-circle tubes, cones and polycones, and tests other shapes
against triangulated surfaces. It limits projection to 4,096 marked
placements and 262,144 triangles. If the panel reports a limit, simplify
the list. Uncovered directions still use the nominal surfaces.

## Reproduce the ODD cutaway

From the repository root, with the built executable on your path, run

```bash
nodehammer viewer -i odd.nhb.zst -c fixtures/configs/odd_tracker.toml shot \
  --event-demo --event-world-scale 0.1 \
  --angle-cut --cut-start 340 --cut-end 205 \
  --camera-target-x 0 --camera-target-y 0 --camera-target-z 0 \
  --camera-distance 377 --camera-yaw 27 --camera-pitch 64 \
  --shot-width 1120 --shot-height 840 --supersample 2 -o event.png
```

Use `open` in place of `shot` and omit the last line for an interactive view.
Event positions are in millimetres. The ODD detector uses centimetres, so
choose **cm** in the Events panel or supply 0.1 world units per mm. The
default scale is 1 for detectors in millimetres.

## Inspect and hide detector parts

Open the full ODD geometry to try hiding parts of the detector.

```bash
nodehammer viewer -i odd.nhb.zst -c fixtures/configs/odd.toml open
```

Open **Detector** in Explore or **Geometry** in Workspace. If you closed the
Workspace panel, choose **View > Geometry**. Click the eyes beside **ECal** and **HCal** to hide
both calorimeters. A partial eye means some children are hidden. **Isolate**
keeps just the selected branch. **Show all** restores every branch in the
current build. These controls leave event objects and their outlines alone.
Visibility and selection carry over to matching placements when you rebuild
with the same geometry. They stay local to the session.

Click a search result or a part in the scene to reveal it in the tree and
highlight it in the scene. The search matches part names regardless of case.
The **Selection** window appears over the scene. Drag its title to move
it, or dock it beside a panel in Workspace. Close it or press **Esc** to
clear the selection. **Frame** fits the part to the camera. The up arrow
moves to the parent. **Properties and event links** opens Workspace.

The Workspace inspector shows the placement path and, when available, the logical
volume, material, shape, position, tags and readout IDs. If the detector
supplies an [ID layout](event-catalog.md#describing-element-ids), the
inspector shows the named fields below the exact ID. Click a value to copy
it.

Choose **Pick mode** in **Explore → Detector** or **Workspace → Geometry**
to control what a scene click selects.

- **Auto** tries event objects first, even through material, then the detector.
- **Detector** picks the nearest visible detector surface, ignoring events.
- **Sensitive** looks through passive material for the nearest sensor. It
  requires sensitivity tags or a detector catalog. Inside a visible merged
  chamber, you can pick sensitive volumes even when the config omits their
  meshes. For example, click an ODD muon tube to inspect the gas inside it.
  If the config also omits an untagged parent, the viewer needs a catalog
  entry to find the sensor inside that filtered branch.

Detector picks respect the wedge and hidden branches. Once you select a sensor,
its orange outline shows the entire sensor, including the part inside the cut.
If a Boolean cut falls back to a bounding box, **Sensitive** can differ from
what you see because it tests the original sensor inside a merged mesh.

You can hide individual placements with an eye. A lock means the renderer
merged that part into a larger mesh. You can still inspect a retained
sensor and see its outline.
Follow **Merged into** to hide the whole mesh.

With a matching event, **Event links** lists hits and cells on that
placement, along with tracks that reference it in a track state. Click
an enabled link to inspect the row in **Events**. A track opens at its first
state on that placement. **Inspect geometry** takes you back to the element
for the selected hit, cell or track state if it is in the current build.

## Inspect the sensors on a track

With the bundled `odd.nhb.zst` loaded, choose **Load ODD demo**, select
`demo/sensors`, choose **cm** and click **Frame event**. Hide **Detector**
for a clear view of the five outlines or set **X-ray** to **All** to see
them through material. This command opens a cutaway with the event visible
in the gap.

```bash
nodehammer viewer -i odd.nhb.zst -c fixtures/configs/odd_tracker.toml open \
  --event-demo --event-key demo/sensors --event-world-scale 0.1 \
  --angle-cut --cut-start 300 --cut-end 57 \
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
are merged. For compatibility, `--event-outline-xray` still reveals only
outlines and cannot be combined with `--event-xray`. The X-ray control shows
**Outlines only** until you choose a mode. Click a hit or select an event
row to highlight a sensor. To pick the sensor itself,
show **Detector** and set [Pick mode](#inspect-and-hide-detector-parts) to **Sensitive**.

The synthetic hits use real DD4hep pixel IDs from the bundled ODD catalog.
Outlines require the matching detector revision and scale. Recompressing
the same NHB preserves the revision. Independently positioned objects
still draw if the detector differs.

## Load JiveXML

Add an XML file to **Project** in the native or web viewer, right-click it
and choose **Open JiveXML events**. The [JiveXML reader](connector.md#event-readers-and-jivexml)
loads one event with sampled tracks, space points, strips and vertices.
Tracks link to hits whose channel IDs uniquely identify an imported hit.

JiveXML omits the position along each TRT wire. The viewer shows drift
circles in two projection layers.

- **TRT (XY projection)** places barrel circles at z = 0. View along Z to
  compare them with the fitted track.
- **TRT (endcap projection)** keeps the recorded z and places circles along
  radial wires at a reference radius of 810 mm, or 700 mm when |z| exceeds
  2800 mm.

Hide these layers when you need measured three-dimensional positions.

For a native event-only session, run

```bash
nodehammer viewer open --event-file event.xml --event-format jivexml
```

To replay several events, pack their XML files in the order you want to
browse them. The recording preserves the projected circles and track-to-hit
links. The second command opens the second event.

```bash
nodehammer events pack -i first.xml -i second.xml -o run.nhe
nodehammer viewer open --event-file run.nhe --event-index 1
```

## Load JSON

In Explore, choose **File > Open events…** in the native macOS viewer
or **Open > Open events…** in other viewers. The file stays local,
even on a locked detector, and leaves the saved project unchanged.
**Unload** removes the overlay. For a JSON file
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

You can navigate an event while the detector project is incomplete. When a
published detector opens in a browser, the first view waits for the detector
even if the event arrives first. The viewer keeps the saved detector camera
and cut settings during an event-only session. Scripted captures with detector
geometry require both `--input` and `--config` and wait for the detector to
finish loading.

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

Without an event key the viewer opens the first event. Each drawable collection
has visibility and colour controls. Cell and cluster thresholds apply to the
absolute energy in GeV. Negative deposits are blue. Use `--event-cut 1` on
native or `?eventCut=1` in the browser to start with a 1 GeV cell threshold.
Use zero to show all cells. The counts show how many source rows have
display geometry before filtering. Changing events preserves controls for
collections with the same kind and name.

## Open or publish a recording

Opening a private overlay through **Events** leaves your detector archive
unchanged. To include one event or publish a run, see
[Opening, saving and sharing events](project-event-workflow.md).

[Pack JSON or JiveXML files](events-cli.md), or take an indexed recording from
[ACTS reconstruction](acts-events.md) or a [Geant4 run](framework-events.md).
An NHE recording contains independent
events, an index and a footer. The format is experimental. It preserves
detector references and associations across live delivery and replay.

```bash
nodehammer events pack -i events.json -o run.nhe
nodehammer events list -i run.nhe
nodehammer viewer open --event-file run.nhe --event-index 1
nodehammer viewer serve --event-file run.nhe --event-index 1
nodehammer project publish --event-file run.nhe --event-index 1 -o build/replay
```

The examples select the second event. Use `--event-key` for a unique key.
Use **Open events…** to browse a local recording on either platform, or
right-click a recording in a project. Disk and browser file pickers read
the index and requested event. An archive entry is already in memory.
A single extracted NHE record also opens without an index.

The native viewer checks `--event-file` before opening the window. Once
the window is open, it reads files and prepares indexed events on a
background thread. **Cancel** stops a pending file from replacing the
displayed event. If you skip ahead while a recording is loading, the
viewer shows your latest selection once it is ready. Detector builds
continue independently.

`viewer serve` and `project publish` accept a detector project or loose
geometry and configuration alongside the recording. The detector stays in
its own archive. Append `--web-assets build/emscripten/RelWithDebInfo`
for a local WASM build. Both commands also accept a JSON map up to 64 MiB
and the same format and energy options as native replay.

[WebGPU](https://developer.mozilla.org/en-US/docs/Web/API/Navigator/gpu)
requires a [secure context](https://developer.mozilla.org/en-US/docs/Web/Security/Defenses/Secure_Contexts).
The default `viewer serve` address, `http://127.0.0.1`, qualifies on the
machine running the browser. An SSH tunnel works too if you open its local
port on that address. For a phone connecting to a computer by LAN address
or hostname, use trusted HTTPS to enable WebGPU. The default viewer selects
WebGL2 when the browser does not expose WebGPU.

Share a particular event with `?event=8504001%2F330000` or `?eventIndex=1`.
A URL choice overrides the manifest default. Repeated keys require the
zero-based index. For a published source, **Sync to URL** writes the
displayed event's index and removes any earlier key. Local files and live
steps leave the URL's event selection unchanged.
The default fetches one event at a time. Add
`&eventWindow=4` to read up to four adjacent records together. The viewer
keeps one window of stored bytes, capped at eight records and 16 MiB,
and decodes each record when selected. A larger event loads on its own.

For local files, published recordings and live NHE steps, the browser uses a
worker to check and decompress records of at least 1 MiB, measured before
or after compression. You can select another event while the worker runs. If workers
are unavailable, replay continues on the main thread. Compact devices
default to this mode to save memory. Use `?compute=worker` to opt in to
background processing on these devices.

Serve `.nhe` with byte ranges and no extra HTTP compression. A server that
ignores ranges can serve whole recordings up to 64 MiB. Keep recording
URLs immutable. See the [manifest and range requirements](event-display-design.md#5-static-hosting-and-wasm).

Choose the detector units in **Project > Event settings…**. **Auto** uses
the units from an exact [catalog match](event-catalog.md) and otherwise
assumes millimetres. A session override takes precedence. For example,
use `--event-world-scale 0.1` for a detector in centimetres.
World-space hits can still draw without a matching catalog.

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
The bundled geometry uses cm.

```bash
nodehammer viewer -i odd.nhb.zst -c fixtures/configs/odd_tracker.toml \
  serve --live-events --port 8080 --event-world-scale 0.1
```

To send your own event map, append `events.json` to the Python command for
Phoenix or `events.json --format edm4hep` for EDM4hep. Live input uses GeV
and accepts up to 32 MiB per JSON or binary submission.

For a reproducible check of the [Connector SDK client](../examples/event_display/live_probe/README.md),
start either listener and run one of these commands after a native test build.
The first generates three collisions and writes a new recording. The second
sends the same records, one per **Next**, without converting them to JSON.

```bash
build/RelWithDebInfo/nodehammer_live_probe --port 8080 --record build/sample.nhe
build/RelWithDebInfo/nodehammer_live_probe --port 8080 --input build/sample.nhe
```

For a smaller C++20 producer, run the [example](../examples/event_display/producer.cpp)
from a configured native tree.

```bash
cmake --build --preset conan-relwithdebinfo --target nodehammer_event_producer
build/RelWithDebInfo/nodehammer_event_producer 8080
```

Replace `makeScene` with your framework's conversion to `EventScene`. Call
[`showAndWait`](../examples/event_display/event_client.hpp) on the producer
thread for each step. After the final **Next**, call `finish()` to release
the session. The default binary format preserves the full event. Use
`showRecordAndWait` to send a stored record unchanged, or choose
`Format::Phoenix` for [Phoenix-compatible data](connector.md#phoenix-json).
The [Geant4 example](framework-events.md) and [ACTS writer](acts-events.md)
record the same bytes they send. For fitted tracks, select a row and browse
**State** to see flags, parameters and attributes. Use **Inspect linked hit**
to select the associated measurement when its collection is visible.

## Follow a running job

Start either live viewer above. For a producer that should keep running
during inspection, try the optional monitor.

```bash
python3 examples/event_display/producer.py 8080 --monitor --repeat 30 --interval 0.3
```

**Pause** holds the displayed event. The server can replace a queued
sample while the producer continues. **Resume** resumes delivery, skipping
superseded samples. **Stop** ends monitoring. Use blocking mode to inspect
every step. The two modes cannot run concurrently in one viewer.

## Inspect an event object

Expand a collection in **Events** to browse the original rows. Scroll the
list inside a large collection to reach later rows. Dimmed rows are hidden by
visibility or energy controls. **Inspect only** marks source-only collections
and arrow collections with no drawable rows. Select a row to inspect its
source values. Hide a collection and use **Frame event** to fit the remaining
layers in view.

You can also click a track, hit, vertex, cell, cluster, jet or arrow in the scene.
The tree opens the corresponding collection. The viewer highlights the
whole source row in white, including every segment of a selected track.
**Events** shows the collection name, zero-based row and original values in
event units. It also previews attributes, track states and linked cells with
weights when available. A missing momentum stays absent.

In **Auto** mode, picking uses the nearest event surface along the camera ray.
It respects collection visibility, energy cuts and event clipping. You can
pick through detector material. Use [X-ray](#see-events-through-the-detector)
in **Selected** mode to see an obscured highlight. Curved shapes use analytic
intersections, so clicks next to a faceted edge can differ slightly from the
rendered silhouette.

Click empty space or close **Selection** to deselect. Hiding the selected
collection, filtering out the row or changing events also clears selection.
Dragging to orbit keeps the selection.

## Hits and tracks

Open **Events → Hits and tracks**. To study one candidate, click its line
or select its collection row, enable **Isolate selected track** and set
**Hits** to **Selected only**. This follows both direct track links and
state-to-hit links. You can still select another candidate from the list.
Clear the selection to restore the other tracks.

- **Hits** can show all hits, only linked hits or the inspected hit, or no
  hits. Collection visibility still applies. **Sensor outlines** is separate.
- **States** defaults to **Selected track**. Choose **All** to compare
  tracks or **Hidden** to remove the markers. By default, a lone accepted
  measurement remains pickable even when there is no curve.
- By default, curves and markers use fitted positions at accepted measurements.
  A measurement can also be a material crossing. **Include all track states**
  adds passive crossings, holes and outliers to the curve and markers, and
  shows reference markers. The inspector always lists the original states
  in order. Tracks without flags on their global estimates keep all positions.
  If a flagged track has no accepted position or supplied trajectory, select
  it from the collection list and enable **Include all track states**.
- **Size**, **Minimum** and **Opacity** control hits and tracks independently.
  Point hits start at 2.5 mm diameter with a 3 px minimum. Track lines start
  at 1 mm with a 1.5 px minimum. Set a minimum to zero for pure world sizing.
  Explicit hit boxes retain their dimensions.
- **Track color** uses collection colors, charge sign or logarithmic momentum
  magnitude. The panel shows the color key. Missing values use the collection
  color. For Phoenix fits, a nonzero signed inverse momentum gives the sign
  and, assuming unit charge when unspecified, the momentum magnitude.

The inspector's **Display path** identifies the source of each line.
The viewer uses the following order and leaves the recording unchanged.

1. Follow a supplied trajectory of at least two points exactly.
2. With two or more distinct global fitted positions, interpolate in state
   order with cubic Hermite segments. Momentum or direction gives the tangent.
   Missing tangents follow the chord. Only states included by the display
   settings contribute to the curve.
3. For an isolated global initial estimate, **Fallback Bz** specifies an
   approximate uniform axial field in tesla. The default is +2 T. A bend
   requires charge and vector momentum. Neutral particles and zero-field
   estimates follow a straight line given a direction. The preview stops
   at 1,800 mm radius, 3,600 mm in either z direction, or one turn, whichever
   comes first. This approximation omits material effects and field variation.

Hit links never supply a fitted position. A local helix pivot or Phoenix
`dparams` alone cannot place a track in the detector.

## Missing transverse energy and particle directions

Look along Z to see the magenta missing transverse energy (MET) arrow.
It starts at the origin and points along `(etx, ety)` in the XY plane.
Click the shaft or tip to inspect the components, magnitude and azimuth.
The length uses the same nonlinear scale across events. For a magnitude
`E` in GeV the arrow spans `0.1 + 0.9 × E / (E + 50)` of the nominal
barrel radius. This keeps small vectors visible and puts 50 GeV at 55%
of the radius. A zero vector has no direction and stays in the list.

Short arrows mark muons in green, electrons in blue and photons in yellow
by default. Their tips lie on the nominal barrel or endcap in the supplied
`(eta, phi)` direction. These fixed-length markers convey direction only.
They give no information about the particle's path, position or energy.
Rows missing either angle remain available in the event tree. If no row
in a collection can be drawn, the collection shows **Inspect only**.

Try this example with **Phoenix (GeV)**. The second muon has only a
transverse momentum, so only the first muon has an arrow.

```json
{
  "example": {
    "MissingEnergy": {"MET": [{"etx": -30, "ety": 40}]},
    "Muons": {"M": [{"eta": 0.2, "phi": 0}, {"pt": 8}]},
    "Electrons": {"E": [{"eta": -1.7, "phi": -1.5}]},
    "Photons": {"P": [{"eta": 0, "phi": 3.14}]}
  }
}
```

## What the display represents

- Hits and vertices use their supplied positions or shapes. An element ID
  alone can identify a sensor but provides no hit position.
- Calorimeter deposits and clusters use display towers. Direction-only data
  uses a nominal barrel and endcap envelope. Irregular cells use bounding
  boxes. Jets use cones. These approximations are for visual inspection.
- Calorimeter contributions, generic reconstructed particles and Monte
  Carlo particles are available for inspection in the event tree.
- **Import notes** shows the first 100 diagnostics for the file. The
  EDM4hep reader groups repeated missing links by collection and relation.

See [event data and detector outlines](event-data-and-outlines.md) for the
data model, catalog and proposed extensions. The [event display design](event-display-design.md)
describes the live protocol and hosted recordings.
