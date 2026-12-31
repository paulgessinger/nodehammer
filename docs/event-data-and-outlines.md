# Event data and detector outlines

**Design proposal, December 2026.** This expands the
[event display design](event-display-design.md). The connector supports
[`EventScene` and Phoenix JSON](connector.md#events-in-memory) and
[EDM4hep JSON import](connector.md#reading-edm4hep-json). The [event viewer](event-viewer.md)
draws world-space and angular data. The [ODD sensor example](event-viewer.md#inspect-the-sensors-on-a-track)
uses an in-memory detector catalog. The [external detector catalog](event-catalog.md)
binds NHE records to annotated NHB geometry. The [Geometry panel](event-viewer.md#inspect-and-hide-detector-parts)
links picked sensors to event rows. Shape overrides and virtual segmentation
remain proposals.

An event should be useful with only world coordinates. A hit can also identify
the sensor that recorded it. The viewer can then draw the sensor boundary even
if the detector renderer combined a whole layer into one mesh. The same lookup
can highlight a calorimeter cell or list the hits on a picked sensor.

## Phase 1 implementation

The two JSON readers share an ordered event parser.
[ATLAS JiveXML](connector.md#event-readers-and-jivexml) uses pugixml. The [connector SDK](connector.md), full native library
and WebAssembly use the same C++20 implementation.
The [builder](../tests/ingest/event_builder.cpp), [Phoenix](../tests/ingest/phoenix.cpp)
and [EDM4hep](../tests/ingest/edm4hep.cpp) fixtures exercise both native and WASM builds.
A world-space event needs no detector catalog, native event encoding or live
transport.

Defer TrackML CSV, CMS `.ig` and EDM4hep ROOT input.
A later connector adapter could use the experiment's installed libraries
to read a `podio::Frame` or ROOT file.

## What lives where

**NHB owns detector annotations. EventScene records one event.**
The viewer decides how to display it. Geometry-only exports can include
optional fields set to `none` or empty catalog columns.

| Lifetime | Data | Owner |
| --- | --- | --- |
| Geometry and alignment revision | Source solids, placements, transforms and an optional [detector-element catalog](#detector-element-catalog-in-nhb) | `.nhb`, loaded once |
| One event | Physics objects, attributes, associations and references into the detector | `EventScene` in memory and experimental [NHE records](event-record.md) on disk |
| Current view | Visible collections, cuts, energy scale, selected objects and GPU batches | Viewer |

## One event in memory

Keep the input file or live source responsible for listing and fetching events.
A Phoenix file can contain multiple events. The renderer takes one immutable
event and can replace it without rebuilding the detector.

- **Header.** Schema version, event key, optional run/event numbers and time,
  coordinate frame, units, and a geometry reference for bound events.
  Normalize once to detector-world mm, GeV, GeV/c, ns and radians. Apply an
  explicit transform into the loaded scene's world coordinates for display.
  The [viewer](viewer-embed.md) preserves DD4hep/TGeo centimetres, while
  [GeoModel](geomodel-import.md) uses millimetres. Record any import defaults.
- **Typed collections.** Give each collection an event-local ID, name and kind.
  An object reference is a collection ID and original row index. Keep row order
  intact when filtering or batching. Preserve unknown attributes and source
  IDs for inspection. Keep imported style hints separate from measured values.
- **Links.** Typed relations connect objects across collections, for example
  cluster → calorimeter hits, track → tracker hits and vertex → tracks.
  Preserve optional contribution weights when supplied. A missing relation
  means unavailable information. An empty list means a known empty membership.
- **Detector references.** A hit or cell can carry its source ID and a
  separate element key `(readout, uint64 ID)`. Encode 64-bit IDs as strings
  in JSON to preserve them through JS. Many pixels can refer to one sensor.
  When a cell ID already identifies the drawable element, use that ID once
  with the corresponding readout. An NHE never needs a copy of the detector
  catalog, solid or world transform.

| Kind | Minimum useful payload | Additional data to retain |
| --- | --- | --- |
| Tracker hit | World point, segment endpoints, box center and dimensions, or element key alone for an outline | Time, signal, channel and element keys |
| Track | Global estimate, ordered states or an explicit trajectory | Charge, fit quality, times, hit and element links |
| Vertex | World point | Covariance, vertex type and track links |
| Calorimeter hit or cell | Energy and a world position, imported footprint or resolvable cell key | Time, layer and channel ID |
| Calorimeter cluster | Energy and a centroid, pointing direction or drawable constituents | Independent shower axis, hit links, shape and uncertainties |

An element key alone identifies the sensor without specifying a hit position.
Do not place a synthetic hit at its center. Likewise, keep parameter-only
tracks even when no propagation model is configured.

The [builder](connector.md#events-in-memory) keeps a track's optional reference
estimate separate from ordered states. Both use a global position with optional
time. A producer can add a momentum vector or just the direction if it lacks
a momentum scale. A perigee is a possible state location. The connector
provides the global coordinates using its own beam and surface conventions.
A state can link to a hit and keep its own fitted position. A hole can identify
a sensor without a hit. Material crossings can coincide with either. Independent
track-to-hit links carry no implied pairing with states.

Keep explicit source trajectories such as Phoenix `pos` separate from states
and measurements. The viewer owns interpolation, propagation and level of
detail. Never persist extra points generated for drawing. The EDM4hep adapter
retains native helix parameters and pivots without assuming a field. The
Phoenix adapter preserves `dparams` privately for round trips without assuming
a beam origin.

Use the same [NHE record](event-display-design.md#4-nhe-records-and-indexed-files)
for a live step and for a single seek into a recording. The
[experimental codec](event-record.md) uses one FlatBuffer per event with
dense calorimeter columns and lossless integer ID deltas. A recording adds
an index over these records. Phoenix JSON remains a separate interchange format.

## Calorimeter clusters

[Phoenix's format guide](https://github.com/HSF/phoenix/blob/main/guides/developers/event_data_format.md#caloclusters-and-calocells)
describes a cluster by energy, η and φ. An optional θ overrides η for positioning.
The [renderer](https://github.com/HSF/phoenix/blob/3bb607063a46586d8c6b9e66cdc3eb0f7627001c/packages/phoenix-event-display/src/loaders/objects/phoenix-objects.ts#L602-L753)
projects from the origin onto a barrel or endcap and centers a radial box there.
The default cylinder has radius 1800 and half-length 3600 in scene units.
The square side defaults to 40. The length defaults to 0.03 times the input
energy and is clamped to at least the side. The file can override placement
(`radius` or `z`), dimensions (`side`, `length`), color and opacity. In this
implementation an explicit radius alone measures distance along the ray.
Phoenix also supports separate cell collections, including planar cells and
eight-corner solids. The standard cluster record supplies no cell membership.

Preserve the distinction between a measured centroid, a direction from the
interaction point and the intrinsic shower direction. [EDM4hep](https://github.com/key4hep/EDM4hep/blob/main/edm4hep.yaml)
stores a position, intrinsic angles and links to calorimeter hits. Offer two
views of the same cluster.

1. **Energy display.** Anchor a tower at the centroid when present. For
   angular data, intersect a ray with a configurable envelope for that
   collection. Honor explicit Phoenix placement and style hints in compatibility
   mode. Keep the energy in physical units when changing the drawing scale.
2. **Constituent display.** Resolve linked cells through the NHB catalog or
   use footprints supplied by the input format. Color or extrude the cells
   by deposited energy. A virtual cell can occupy only part of a sensitive
   volume. If only the enclosing module is known, offer a module highlight
   and show the available hit positions or tower. Never infer membership
   from proximity.

For example, a cluster with a calibrated energy of 12 GeV may reference
rows 4 and 9 in collection 3. Selecting the tower highlights both hits.
Hiding row 4 changes the visible highlights while preserving its membership
and the 12 GeV measurement. Keep the calibrated value even if the sum of the
deposits differs. For a Phoenix tower with only angles, keep the projected
position in the viewer so that changing the envelope moves the tower without
creating a fictitious measured centroid.

## Rendering stress test with ATLAS AllCalo

Use event **`8504001/330000`** from the pinned
[Phoenix ATLAS sample](https://raw.githubusercontent.com/HSF/phoenix/3bb607063a46586d8c6b9e66cdc3eb0f7627001c/docs/assets/files/event_data/atlas.json).
The source contains two events. Keep the original file outside Git and select
by key so a change in event ordering cannot change the benchmark. From the
repository root, this command fetches the file into the ignored build tree.

```sh
curl -fL --create-dirs -o build/events/atlas.json https://raw.githubusercontent.com/HSF/phoenix/3bb607063a46586d8c6b9e66cdc3eb0f7627001c/docs/assets/files/event_data/atlas.json
```

The file SHA-256 is `b18b1e7a62fcc52545ac709ff68791e8572299bc3d67ac06af3e686fa5f6a09c`.
Run 330000, event 8504001 has **187,650** rows in `CaloCells.AllCalo`,
including 90,965 negative energies and 2,703 zeros. It also has 24 clusters,
1,821 tracker hits, 46 tracks and 3 jets.

- Start with all cells enabled and no energy cut. Keep signed energies and
  original row indices even if a drawing policy hides some rows.
- Record import time, time to first frame, peak memory, draw calls and
  frame time while orbiting. Measure the cell collection alone and with the
  other collections and detector visible. Repeat on native and WASM.
- Sweep the energy cut, pick a visible cell and check its original row.
  Switch to `8504040/330000` and back. Check for stale picks, growing GPU
  allocations and unnecessary detector rebuilds.

### Live delivery and collision playback measurements

A local Apple M4 Pro run used the two pinned ATLAS events above, converted
from MeV to GeV, with all cells enabled. Treat these numbers as a baseline
for this workload. They measure different stages and should not be added.

- **Native NHE reads.** Alternating the two events, the median indexed read
  fell from 11.70 to 9.45 ms after changing the checksum loop to process
  eight bytes at a time. Decoding a record already in memory fell from
  9.50 to 8.47 ms. These are medians of three runs of 32 operations after
  two warmups each. Both events re-encoded byte for byte.
- **Native drawing.** A local Metal harness alternated full redraws of the
  same view, with 72 samples each after warmup. The median was 8.44 ms
  without the effect and 8.54 ms during the sweep. Each measurement waited
  for GPU completion at 2560 × 1440, with simplified ODD geometry, ambient
  occlusion, denoising and FXAA. The first event submitted 189,567 instances
  in ten event draws in both cases. This excludes event loading, UI input
  and display pacing. An idle viewer can cache the whole scene.
- **Live browser delivery.** The [Connector SDK probe](../examples/event_display/live_probe/README.md)
  sent the two records eight times in order over loopback. Headless Chromium
  ran with `?backend=wgpu` (forced WebGPU) and ODD visible at 830 × 500.
  From receipt of response headers to sending the presentation acknowledgement,
  the single cold sample per mode took 44.5 ms with `compute=main` and
  58.7 ms with `compute=worker`. The next
  15 steps had the same median of 31.8 ms in both modes. Synchronous time
  inside the browser's live C++ decode entry point fell from 9.1 to 3.2 ms
  with the warm worker. That frees the viewer thread while unpacking runs.
  Preparing draw data and uploading it still happen on the viewer thread.
  The acknowledgement follows frame submission and excludes user dwell time.

The detector here is a rendering workload. The ATLAS recording has no ODD
sensor correspondence. Repeat on the target hardware before choosing
an event rate or a memory budget.

### Calorimeter storage experiment

An exploratory FlatBuffer retained only the first event's key, run and
event numbers, collection name and ordered energy, η and φ values. The
source values were unscaled. Both float64 layouts decoded bit-for-bit.
The measurements exclude all other collections.

| Encoding | Bytes | Bytes with zstd 1.5.7 level 3 |
| --- | ---: | ---: |
| Compact JSON | 15,087,686 | 3,309,386 |
| Interleaved float64 triplets | 4,503,768 | 1,534,907 |
| Separate float64 columns | 4,503,808 | 969,312 |

This comparison favors separate columns within FlatBuffers. The
[event schema](../schemas/event.fbs) uses dense vectors for fully populated
columns, source row indices for sparse columns and no storage for absent ones.
Each event is compressed independently for byte-range access. The reader
currently materializes the cells after verification.

### Single-record and range access

A local probe tested the access pattern with the two events in the
[EDM4hep fixture](../tests/ingest/edm4hep.cpp). It stored each single-event
JSON map in a separate zstd frame with a decoded length, followed by a table
of stored offsets and lengths and a fixed footer. The existing
[static server](../src/web/static_server.cpp) returned partial responses for
the footer, index, second record alone and both records together. The second
record was byte-identical in both reads. The existing decoder recovered
`Event 3` directly and preserved the first event's `18446744073709551615` ID.

This initial experiment tested local HTTP delivery with JSON payloads.

### Full event replay with NHE1

Packing the pinned 30,603,108-byte ATLAS file with
`events pack --event-energy-scale 0.001` produced a 2,027,471-byte
FlatBuffers recording. The original NHE1 payload produced 2,016,649 bytes.
Both include **all imported collections** with energy converted to GeV,
one zstd level 3 frame per event, a 122-byte index and a 32-byte footer.
The table gives individual record sizes including their 28-byte headers.

| Event | Raw FlatBuffers | Compressed FlatBuffers | Compressed legacy | Negative AllCalo energies |
| --- | ---: | ---: | ---: | ---: |
| 8504001/330000 | 4,680,796 | 998,675 | 994,032 | 90,965 |
| 8504040/330000 | 4,741,812 | 1,028,642 | 1,022,463 | 90,945 |

Both events retained 187,650 cells. Neither AllCalo collection provides cell
IDs. Packing the JSON directly produced the same NHF2 bytes as encoding the
original imported scenes. A native range read recovered both events.

An earlier Chromium WASM run with the legacy recording requested 32 footer
bytes, 122 index bytes and
994,032 event bytes to open the first key. Seeking to the second fetched
only its record. Returning to the first fetched it again under the default
one-event policy. The inspector reported `AllCalo[181429]` at 3.24474 GeV.
The [live delivery measurements](#live-delivery-and-collision-playback-measurements)
cover a separate loopback workload. The renderer study remains open for peak
memory, time to first frame, cells-only drawing, WASM frame time and the
energy-cut sweep.

### Integer ID compression

A separate test used 100 MC23 events with only AllCalo cell hashes and
signed energies. The 187,650 hashes per event were nearly consecutive in
source order. With one level 3 zstd frame per event, the recording took
59,582,813 bytes with absolute u64 IDs and 36,910,194 bytes with u64 deltas.
All 18,765,000 reconstructed hashes and energies matched the local extraction.
The extraction has not been independently checked in Athena. Savings depend
on the order and distribution of IDs.

## Detector-element catalog in NHB

The experiment client can annotate selected readouts while it still has
access to the detector description. A catalog entry binds one element key
to a **physical occurrence** and, occasionally, a different display shape.
A logical volume can have thousands of placements. Names can repeat, and a
render mesh can contain many sensors. The current connector supports
the first two fields. The remaining fields describe proposed extensions.

| Logical field | Meaning |
| --- | --- |
| Readout and element ID | Unique within this geometry revision. ID zero is valid. |
| Source occurrence | The placement of the solid, or the host placement of a virtual element |
| Optional shape override | A shared NHB solid or local polygon template |
| Optional transform | From the override's local frame to its host frame. Defaults to identity. |

### Shape fidelity

The goal is a recognizable sensor outline. An exact model of the active area
is optional. Use the following order when preparing a catalog.

1. **Inherit the source solid and transform.** Accept the full drawable
   [NHB shape vocabulary](../schemas/shared.fbs#L23-L66), including Boolean
   solids. An ATLAS ITk endcap strip sensor modeled as a trapezoid intersected
   with a disc can keep that intersection. Do not fit it to a trapezoid.
2. **Reference a simpler solid** if the source shape is unavailable, too
   expensive to tessellate or a poor representation of the readout. A producer
   can point several elements at the same replacement shape.
3. **Approximate with a polygon** when a solid is impractical. Share a local
   planar contour and place it with the host transform. Preserve holes with
   inner contours when needed. The producer chooses the approximation and
   records it as such on the template.

An explicit override wins for display and leaves the detector solid intact.
For a virtual cell or an omitted sensor, use a retained ancestor as host
and supply the relative placement. Without a drawable shape or fallback,
keep the measurement and report the missing outline.

### Resolving identifiers

For DD4hep, the [current importer](../src/ir/dd4hep/semantic/shared_importer.cpp#L167-L252)
already follows placements and annotates sensitivity. Extend the client to
capture the readout and [VolumeID](https://dd4hep.web.cern.ch/dd4hep/reference/classdd4hep_1_1VolumeManager.html)
of each relevant sensitive placement. Resolve
[channel IDs](https://dd4hep.web.cern.ch/dd4hep/usermanuals/DDRecManual/DDRecManualse4.html)
with the experiment's segmentation in the client. This keeps detector-specific
decoders out of the browser. Other experiments can supply their own keys.

An NHE using detector references identifies the **complete annotated NHB**
by the digest of its uncompressed bytes. Include the alignment revision in
the catalog when applicable. Compute the digest after serialization and
store it in each bound record so a single pushed or extracted event
retains its detector identity. Recompression preserves the binding.
A geometry name can help locate a file. Only a matching revision
authorizes the lookup. Missing, ambiguous or stale bindings suppress the
outline and produce a diagnostic. Independently positioned hits remain
usable if their frame is compatible.

Plain Phoenix XYZ hits still work. A producer can supply the key as an
extra attribute, or the importer can map a known field under an explicit
readout convention. A spatial query by position alone can suggest candidates.
Overlaps and alignment shifts make it unreliable as an authoritative link.

## Keeping NHB compact

The [NHS9 root](../schemas/shared.fbs) has one optional catalog and keeps
the existing [column encoding and whole-file zstd](nhs9-current.txt).
The following design separates the implemented columns from future overrides.

- **Keep empty catalogs cheap.** An empty input catalog writes no table
  and preserves the existing feature mask. A populated catalog sets bit 2
  so older readers reject it explicitly. Pass an empty catalog to
  `withDetectorCatalog` for geometry-only export.
- **Write only annotated elements.** Group by readout, store each readout
  name once and sort by source occurrence, then element ID. No per-node
  fields, string tags for IDs, expanded tree, full path strings or per-element
  FlatBuffer tables. A pixel detector needs one row per sensor even if the
  electronics address millions of channels.
- **Two columns cover the common case.** Store unsigned 64-bit ID deltas
  modulo 2⁶⁴ and unsigned LEB128 gaps between source ordinals, each starting
  from zero per readout. Equal ordinals allow several keys on one host.
  Reject duplicate keys, malformed gaps, overflow in ordinal sums, ordinals
  outside the graph and inconsistent column lengths.
- **Keep exceptions sparse.** Store override row indices and references to
  pooled shapes, contours and transforms only where needed. Reuse existing
  shape and transform indices. Keep override-only shapes and their Boolean
  operands reachable during catalog cleanup. Generate highlight meshes on
  demand. Never serialize an extra mesh or world matrix per sensor.
- **Limit virtual segmentation costs.** Start with selected readouts and
  shared cell templates. For large regular grids, evaluate a single range
  and pitch per module before enumerating every cell. If irregular maps
  dominate distribution size, consider a separately loadable catalog bound
  to a specific NHB.

A source ordinal is the zero-based depth-first preorder index in the exact
serialized graph, with the root at zero and daughters in stored order. It is
local to that file. The stable event-facing key remains the readout and ID.
The in-memory [element catalog](../src/ir/semantic/element_catalog.hpp)
owns a reference to the immutable source scene and groups bindings by readout.
It reuses the [selector's subtree counts and child offsets](../src/ir/semantic/occurrence_index.hpp)
to descend to a placement and compose its world transform without expanding
the tree. Several keys can reference the same placement. An unknown key
returns no placement. The built-in ODD demo uses the same catalog as external events.

Viewer filters, merging, LOD and cuts leave this numbering intact. Exporting
a pruned or reordered NHB changes it. Remap retained entries during projection,
discard removed targets unless explicitly re-anchored, and issue a new binding.
Never reuse a render ID or an ordinal from a previous file.

### Size check on ODD

The earlier geometry-only ODD fixture was 427,089 bytes compressed. A sizing
experiment used its 18,824 sensitive tracker silicon placements in source order,
one readout and no overrides. Duplicating a 4 × 4 double matrix alone would
cost 2,409,472 bytes before compression. The proposed two columns took
169,445 bytes raw, including 18,853 bytes of ordinal gaps.

| Synthetic ID distribution | Two columns compressed with zstd level 3 |
| --- | ---: |
| Structured IDs derived from the placement route | 616 bytes |
| Uniformly random 64-bit IDs | 150,854 bytes |

These measurements exclude FlatBuffer framing, readout names and any
overrides. The fixture lacks real readout IDs. To repeat the experiment,
select the [tracker placements](#first-test-on-the-open-data-detector) and omit the common
first route component, pack the remaining daughter indices plus one into seven
9-bit fields from most to least significant, and pad the tail with zeros.
For the second case, initialize `rng = random.Random(42)` once in Python and
call `rng.getrandbits(64)` for each row. Compress the little-endian
ID delta column followed by the ordinal gaps as one frame (zstd 1.6.0).

Before accepting the encoding, compare full files with the catalog off and on
for real tracker IDs, a segmented calorimeter and repeated Boolean shapes.
Record raw and compressed byte deltas, bytes per element, load time and peak
WASM memory. Round-trip geometry with absent and empty catalogs and check
that both preserve the same placements, shapes, transforms and metadata.
Measure empty-catalog overhead across increasing placement counts. Check
that unused geometry adds no catalog rows, repeated shapes add only
references and adding pixel channels alone adds no sensor entries. Verify
that decoding stays within FlatBuffers and wasm32 size limits.

## Sharing the outline with picking

The [current implementation](../src/viewer/event_outlines.cpp) groups hit,
cell and track-state keys by physical placement. A selected track or cluster
can also highlight visible elements through its explicit links. The
[renderer](../src/viewer/outline_renderer.cpp) instances local solid edges.
The [shader](../shaders/outline.glsl) tests the two adjacent face normals
against the camera and expands silhouette edges to screen-width strokes.
This works in the existing scene pass. It clips strokes at a wedge without
adding new edges along the cut.

[Mesh merging](../src/tessellation/tessellation_pass.cpp) consumes child
nodes. Each merged instance records the source ordinals of its contributors.
The [geometry tree](../src/viewer/detector_tree.cpp) uses those ordinals
and the [uncut source](../src/viewer/build_controller.cpp) to recover the
placement hierarchy, including ancestors skipped by a rendering preset.
The merged parent controls visibility for the whole mesh.

The [detector picker](../src/viewer/detector_pick.cpp) tests the camera ray
against visible meshes on the CPU. In **Sensitive** mode, it tests the
original sensor solids inside candidate merged meshes, caching local
triangles by shape. A sensitivity tag or catalog entry identifies a sensor.
A replacement hull without retained contributors cannot identify individual
sensors inside it.

The viewer resolves distinct element keys once per event, caches outline
meshes by shape and draws one outline per placement with visible contributors.
**Event links** uses the reverse list of contributing rows for the selected
source ordinal. This requires the same detector and scale match as the
event outlines. The list changes on every event. The catalog stays immutable.

A future screen-space mask could capture more complex silhouettes, including
visible holes in Boolean shapes. Separate transient IDs could distinguish
touching sensors. A fill pass could color the same elements by energy,
occupancy or detector status.

## First test on the Open Data Detector

The checked-in [ODD fixture](../odd.nhb.zst) has 325,232 occurrences.
Within `OpenDataTracker`, selecting material `Silicon` and `sensitive=true`
gives 14,168 box placements sharing three shapes and 4,656 trapezoid placements
sharing seven shapes. All ten shapes have a thin axis. The boxes are thin in
local Z and the trapezoids in local Y. These are solid boundaries. The fixture
has sensitivity and subdetector tags, with no authoritative readout IDs.

The following sketch uses **synthetic** hit and sensor IDs. The route, scale
and transformed coordinates come from the fixture. Add one NHB catalog entry
for `(demo.pixel, 42)` at route `[0,0,1,0,0,0,0]` (source ordinal 5255).
It inherits the placement's shape and transform. In the NHE sketch,
`<annotated-nhb-revision>` stands for the [content identifier](event-catalog.md#matching-a-detector)
of the resulting uncompressed file. The original fixture has no catalog.

```json
{
  "version": 1,
  "eventKey": "two-pixels",
  "frame": "detector-world",
  "units": {"length": "mm", "energy": "GeV", "momentum": "GeV/c", "time": "ns", "angle": "rad"},
  "geometry": "<annotated-nhb-revision>",
  "elements": [{"readout": "demo.pixel", "id": "42"}],
  "collections": [{
    "id": 1, "name": "PixelHits", "kind": "trackerHit",
    "rows": [
      {"position": [32.51222, -2.69750, -470.25], "channelId": "9007199254740993", "element": 0},
      {"position": [31.97352,  1.77014, -468.75], "channelId": "9007199254740994", "element": 0}
    ]
  }]
}
```

The following checks would establish parity between native and WASM.

- Both hits land on the same 16.8 × 72 mm barrel sensor. Draw two points and
  one outline. Picking the sensor lists rows 0 and 1 of collection 1.
  Verify the channel IDs survive a JSON round trip exactly.
- Merge the module, change LOD and move the cut. The placement stays fixed.
  Advance to an empty event and clear both hits and the outline without
  retessellating. Load an incompatible NHB and suppress the outline.
- Repeat on the trapezoid at `[0,0,0,0,0,0,0,0]`. Its two end widths are 17 and
  29 mm. Test repeated names and shared volumes with the existing
  [occurrence fixtures](../tests/ir/test_shared_geometry.cpp).
- Instance a trapezoid–disc intersection twice. Highlight one placement and
  check its curved edge. Repeat with a shared polygon override and verify
  that both sensor IDs still resolve independently.
- Independently compare an angular Phoenix cluster against the
  [ATLAS calibration sample](https://github.com/HSF/phoenix/blob/main/docs/assets/files/event_data/ATLAS_calibration.json)
  and a centroid-based cluster with two linked cells. Changing the tower scale
  must leave the measured energy, centroid and links intact.
