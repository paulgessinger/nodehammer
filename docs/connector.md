# The nodehammer connector

Link `nodehammer::connector` to convert geometry and exchange event data in a
native C++20 application. The connector reads and writes raw or zstd-compressed
[NHB geometry](#saving-and-loading-geometry) in files and memory. It can use
the application's existing ROOT, DD4hep and GeoModel installations.
For events it supports [building an event](#events-in-memory),
[JiveXML import](#event-readers-and-jivexml),
[Phoenix JSON import and export](#phoenix-json),
[EDM4hep JSON import](#reading-edm4hep-json) and experimental
[NHE records](event-record.md) with [indexed replay](event-recording.md).
The [ACTS](acts-events.md) and [Geant4](framework-events.md) examples demonstrate live debugging
and [detector-element bindings](event-catalog.md).
The [public API guide](public-api-sketch.md) lists the available functions.

## Build from source inside a parent project

An experiment package can build the connector in the same CMake invocation as
its own component. This uses the parent's compiler and requires CMake 3.25 or
newer. No separate nodehammer install or Conan setup is needed. Set
`NODEHAMMER_REVISION` to a commit that provides the connector target.

```cmake
include(FetchContent)

set(NODEHAMMER_CONNECTOR_ONLY ON)
set(NODEHAMMER_BUILD_TESTS OFF)
FetchContent_Declare(nodehammer
    GIT_REPOSITORY https://github.com/paulgessinger/nodehammer.git
    GIT_TAG "${NODEHAMMER_REVISION}"
)
FetchContent_MakeAvailable(nodehammer)

target_link_libraries(my_experiment PRIVATE nodehammer::connector)
```

During development, point the same build at an editable checkout with
`-DFETCHCONTENT_SOURCE_DIR_NODEHAMMER=/absolute/path/to/nodehammer`.
CMake skips the nodehammer download and builds the local sources. A parent
that already owns the checkout can also use `add_subdirectory` with the
same options.

Resolve experiment backends in the parent before calling
`FetchContent_MakeAvailable`. For example, for DD4hep use

```cmake
find_package(ROOT REQUIRED COMPONENTS Geom)
find_package(DD4hep REQUIRED)
set(NODEHAMMER_WITH_DD4HEP ON) # also enables TGeo
```

For ROOT alone set `NODEHAMMER_WITH_TGEO ON`. The connector reuses existing
backend targets. An application that calls backend APIs directly also links
the corresponding targets, such as `ROOT::Geom` or `DD4hep::DDCore`.

For a live GeoModel tree, resolve Core in the parent before adding nodehammer.
Skip the lookup if the parent already provides `GeoModelCore::GeoModelKernel`.

```cmake
find_package(GeoModelCore 6.29.0 CONFIG REQUIRED)
set(NODEHAMMER_WITH_GEOMODEL ON)
# After FetchContent_MakeAvailable(nodehammer)
target_link_libraries(my_experiment PRIVATE nodehammer::connector GeoModelCore::GeoModelKernel)
```

The connector-only build needs just GeoModelCore. Full builds also use
GeoModelIO to load SQLite databases. See the [GeoModel guide](geomodel-import.md)
for a live conversion example and the supported shapes.

The connector resolves glm, unordered_dense, FlatBuffers, nlohmann_json and zstd from existing
targets, compatible packages or FetchContent. To build offline, provide any
missing sources through `FETCHCONTENT_SOURCE_DIR_<NAME>` overrides for
`GLM`, `UNORDERED_DENSE`, `FLATBUFFERS`, `NLOHMANN_JSON` and `ZSTD`. A fetched FlatBuffers
build supplies `flatc` on native builds. Installed packages and cross builds
need a host `flatc` matching the exact FlatBuffers header version. For cross
builds, set `-DNH_CONNECTOR_FLATC_EXE=/path/to/host/flatc` to override host
program discovery. Generated schema headers stay in the build tree.

## Installed SDK components

| Installation | Components | CMake targets |
| --- | --- | --- |
| `NODEHAMMER_CONNECTOR_ONLY=ON` | `Connector` | `nodehammer::connector` |
| Full build with `NODEHAMMER_BUILD_SHARED=ON` | `Connector`, `Shared` | `nodehammer::connector`, `nodehammer::shared` |
| Default full build | None | Executable only |

```cmake
find_package(nodehammer CONFIG REQUIRED COMPONENTS Connector)
target_link_libraries(my_experiment PRIVATE nodehammer::connector)
```

For general file I/O, format discovery, configuration, tessellation or the
callable CLI, use `COMPONENTS Shared` and link `nodehammer::shared`. The full
library includes the connector implementation. Without explicit components,
`find_package` loads all available targets. Link one library per consumer and
exchange serialized bytes between independent deployments.

## Events in memory

Construct one event with [`EventBuilder`](../include/nodehammer/event_builder.hpp).
Its `finish()` method returns an immutable, cheaply copyable
[`EventScene`](../include/nodehammer/event_scene.hpp). Readers return the same
handle type. Select events by `key()`, `runNumber()` or `eventNumber()`.
These return owned strings and preserve leading zeros. Missing run and event
numbers yield `std::nullopt`. On a default or moved-from handle, `valid()`
returns false and identity access throws `nodehammer::Error` with `NH1407`.
Collection rows remain private.

```cpp
#include <nodehammer/event_builder.hpp>

using namespace nodehammer;

EventBuilder event{"run42/event17", {.runNumber = "42", .eventNumber = "17"}};
auto hits = event.hits("PixelClusters");
auto tracks = event.tracks("CombinedTracks");
auto hit = hits.add({
    .position = Vec3{32.1, 12.3, 45.6},
    .element = DetectorElementKey{"Pixel", 12345},
});

auto track = tracks.add({.charge = 1, .chi2 = 12.4, .ndof = 18});
track.setReference({
    .position = {0.1, 0.2, 1.3},
    .momentum = Vec3{2.1, 0.8, 3.4},
    .time = 0.0,
});
track.addState({
    .parameters = TrackParameters{.position = {32.1, 12.32, 45.6},
                                  .momentum = Vec3{2.08, 0.84, 3.4},
                                  .time = 0.2},
    .flags = {.measurement = true, .material = true},
    .location = StateLocation::FirstHit,
    .hit = hit,
});
track.addState({
    .flags = {.hole = true},
    .element = DetectorElementKey{"Pixel", 67890},
});

auto cell = event.caloCells("ECAL").add({
    .energy = 1.2, .cellId = 7, .element = DetectorElementKey{"ECAL", 7},
});
auto cluster = event.caloClusters("Showers").add({
    .energy = 4.2, .position = Vec3{1200, 32, 140},
});
cluster.addCell(cell, 0.5);
auto scene = event.finish();
```

- Use detector-world mm, GeV, GeV/c, ns and radians. A missing optional time
  means unknown. Zero is a supplied time. The header timestamp is an opaque
  source value independent of these times. Use `event.setAttributes(...)` for
  event decorations. `EventHeader::attributes` holds source header fields
  that Phoenix cannot represent.
- Reopening a collection by kind and name returns the same collection, even
  if empty. Handles survive appends and moves of the owning builder. Finishing
  or destroying the builder invalidates its handles. A stale handle, a second
  `finish()` or a link across builders throws `nodehammer::Error` with `NH1406`.
  The builder also rejects nonfinite physical values with this code at
  insertion time.
- A fitted position and its measurement can differ. Use `addState` for
  ordered states and `addHit` for independent associations. A hit can have a
  position, segment, box, drift circle or just a detector element. Box dimensions are full
  extents. A hole can identify a sensor without a hit. It excludes measurement
  and outlier flags. Any of these states can also mark a material crossing.
- `hits.addDriftCircle({center, radius, axis}, metadata)` records a measurement
  in the plane perpendicular to the wire. The axis defaults to +Z. Supply
  a nonnegative radius in mm and a nonzero axis of any length. Zero radius
  draws a small wire marker. The optional `HitInput` carries IDs and other
  metadata. [NHE1](event-record.md#flatbuffers-payload) preserves the full
  circle, detector element and links. Earlier readers reject records
  containing drift circles with `NH1412`. Phoenix export uses a
  `CircularPoint` at the center with a `nodehammerDriftCircle` decoration
  containing `radius` and `axis`. Other readers may only display the center.
- If you set state flags on global estimates, set `measurement` on each
  accepted measurement. The [viewer](event-viewer.md#hits-and-tracks) uses
  those states for curves and markers by default and excludes outliers.
  Leave the flags unset throughout the track if the source lacks this information.
- `setReference` replaces the track-level estimate. Both references and states
  use global `TrackParameters`. Supply a position and optionally a momentum
  vector or a direction. The builder normalizes a finite, nonzero direction
  and leaves momentum unknown. A supplied zero momentum is a known value.
  Time is independent of either vector.
- The producer resolves its own reference surface and beam position. Use
  `StateLocation::Perigee` to label a state at closest approach. Scalar
  `TrackInput` fields such as `d0`, `z0`, `pt` and `momentum` are source
  summaries for display and cuts. They never determine geometry.
- `setTrajectory` copies a span of ordered world positions from the producer.
  The builder never samples a fitted track or infers a path through hits.
- A cell or cluster can omit its direction. When present, supply `phi` and
  either `eta` or `theta`, including explicit zeros. Jets require a direction.
  A cell weight multiplies its signed energy. Omitting the weight leaves it
  unspecified. A weight of zero is explicit. Membership and weights leave the
  cluster's calibrated energy unchanged.
- For a planar collection, let `n` be the unit vector along the plane normal.
  Local (0, 0) is at `distance * n`. Rotate the global X and Y axes by the
  shortest rotation from +Z to `n`. Use the identity for +Z and a half turn
  around Y for -Z, giving axes -X and +Y on the back endcap. This follows
  [Phoenix's plane rotation](https://github.com/HSF/phoenix/blob/3bb607063a46586d8c6b9e66cdc3eb0f7627001c/packages/phoenix-event-display/src/loaders/objects/phoenix-objects.ts#L862-L879)
  and the [Three.js opposite-vector convention](https://github.com/mrdoob/three.js/blob/dev/src/math/Quaternion.js#L439-L475).

A telescope operating without a magnetic field can supply a fitted direction
even when it cannot measure momentum. This reference has unit direction
(0, 0.6, 0.8) and unknown momentum and time.

```cpp
nodehammer::EventBuilder event{"telescope"};
auto track = event.tracks("Tracks").add();
track.setReference({.position = {0.5, -0.2, 12}, .direction = nodehammer::Vec3{0, 3, 4}});
auto scene = event.finish();
```

### Building from arrays

`extend` copies columns for point hits and calorimeter cells. For example,
given spans of doubles for energy, eta and phi and a span of `std::uint64_t`
cell IDs, a connector can append a whole collection at once. This example
links the fifth and tenth cells of the new batch to one cluster.

```cpp
nodehammer::EventBuilder event{"run42/event18"};
auto cells = event.caloCells("AllCalo");
auto first = cells.extend({.energy = energies, .eta = etas, .phi = phis, .cellId = ids});
auto cluster = event.caloClusters("TopoClusters").add({.energy = 12.0});
cluster.addCell(cells.ref(first + 4), 0.75);
cluster.addCell(cells.ref(first + 9));
auto scene = event.finish();
```

Every nonempty column must have the same length. A mismatch fails before
appending any rows. The returned index accounts for any existing rows in
the collection. `ref` checks the index and creates a typed reference on demand.

For element lookup, pass `.readout = "ECAL", .elementId = ids` to `extend`.
Hits can use just this pair. Cells also require energy. Use a separate batch
for each readout within the same collection. Source `channelId` and `cellId`
columns are independent. A connector can reuse the same span for both IDs
when their meaning agrees.

Single-row inputs accept a `CellId` for `cellId` and `channelId`. Negative
integers raise `NH1406`. The scene stores nonnegative integers and canonical
unsigned decimal strings as `std::uint64_t`. NHE stores
[lossless ID deltas](event-record.md#integer-id-columns).
Zero is a valid ID. Omit the field for a missing ID.
Text such as `"0007"` or `"unknown"` retains its original spelling for
inspection and JSON export. The bulk API takes unsigned integers directly.

Use `setStates`, `setHits`, `setTracks` or `setCells` to replace a whole relation
from a span. An empty span records known empty membership. Omitting the
relation leaves it unknown.

### Event readers and JiveXML

Include `<nodehammer/event_io.hpp>` to list built-in readers with
`eventReadFormats()` and decode an in-memory string with `fromEventData()`.
Each entry has a stable format name, display label, extension and
`configurableEnergy` flag. Choose the format explicitly because Phoenix and
EDM4hep both use `.json`. Only Phoenix accepts an energy scale other than 1.
The existing format-specific JSON functions remain available.

```cpp
#include <nodehammer/event_io.hpp>
#include <nodehammer/phoenix_json.hpp>

auto result = nodehammer::fromEventData(xml, "jivexml");
auto json = nodehammer::toPhoenixJson(result.events);
```

The Python package exposes the same readers and Phoenix export.

```python
from pathlib import Path
import nodehammer as nh

print([reader.name for reader in nh.event_read_formats()])
events, diagnostics = nh.from_event_data(Path("event.xml").read_text(encoding="utf-8"), "jivexml")
for diagnostic in diagnostics:
    print(diagnostic.code, diagnostic.message)
print(events[0].key)
Path("event.json").write_text(nh.to_phoenix_json(events), encoding="utf-8")
```

`fromJiveXml(xml)` and `from_jive_xml(xml)` read one UTF-8 ATLAS `Event`.
The key is `runNumber/eventNumber` with `unknown` for missing numbers.
The parser ignores the external DTD. It uses `storeGateKey` for the
collection name, falling back to the XML tag. Lengths convert from cm to mm.
Additional scalar columns are stored as source strings under `jivexml`.

| Collection | Imported data |
| --- | --- |
| `Track` | Sampled trajectories split by `numPolyline`, signed transverse momentum in GeV, impact parameters, fit quality and hit links |
| `S3D` | Space points |
| `STC` | Strip endpoints and channel IDs |
| `TRT` | Barrel and endcap drift circles in separate projected collections |
| `RVx` | Vertex positions and complete track links by collection and row |

TRT omits the coordinate along each wire. Barrel circles use z = 0.
Endcap circles use the signed z from `rhoz` and the Atlantis reference
radius of 810 mm (700 mm for |z| above 2800 mm). Their axes point
radially along `phi`. These projections do not measure the position along
the straw. Saving to an [NHE recording](event-recording.md) preserves both
projected collections and their track associations.

Track `numHits` partitions the flat `hits` list. Identifiers resolve to
unique `id` values across imported hit collections in source order. Zero,
negative, missing and ambiguous IDs are skipped. A zero count gives an
empty list. A row with no resolvable targets has no list. Inconsistent
counts suppress links for the collection to avoid shifting rows.

Inspect diagnostics before converting. Malformed required columns or
invalid numeric values raise `NH1414`. Unsupported collections and projected
TRT hits produce `NH1415`. Covariance matrices are omitted.
Missing or inconsistent track or vertex links produce `NH1403`.
Tracks with fewer than two sampled positions produce `NH1402`. A single
point displays as a marker. Tracks without samples cannot be exported to
Phoenix unless they have Phoenix track parameters.

The C++20 connector, full library and WebAssembly share the same reader
table in [event_io.cpp](../src/event/event_io.cpp). To add a reader, register
its metadata and decoding function there and add its source to
`NH_EVENT_SOURCES`. The native viewer CLI and project menu use that table.
Web publishing accepts only JSON and NHE event files. For JiveXML,
[pack the events](events-cli.md) with `nodehammer events pack -i event.xml -o run.nhe`
and publish the recording.

Conan supplies pugixml in header-only mode. The standalone CMake build can also find or
fetch pugixml privately. Installed consumers need only `nodehammer::connector`.

### Phoenix JSON

For Phoenix export, supply an explicit trajectory for each track and limit
the event to fields the format can represent.

```cpp
#include <nodehammer/event_builder.hpp>
#include <nodehammer/phoenix_json.hpp>

#include <array>

nodehammer::EventBuilder event{"run42/event17"};
auto track = event.tracks("Fitted").add({.charge = 1});
const std::array<nodehammer::Vec3, 2> path{{{1, 2, 3}, {4, 5, 6}}};
track.setTrajectory(path);
event.vertices("Primary").add({.position = {1, 2, 3}}).addTrack(track);

auto json = nodehammer::toPhoenixJson(event.finish());
auto decoded = nodehammer::fromPhoenixJson(json);
```

The [Phoenix codec](../include/nodehammer/phoenix_json.hpp) reads an event map
in file order. The result holds all decoded events and their diagnostics.
Use `toPhoenixJson(decoded.events, decoded.units)` to write the entire map
in the input convention. For a source using centimetres, MeV and ns, pass
`PhoenixUnits{10, 0.001, 1}` to the reader. Defaults are mm, GeV and ns.
Angles are radians. The inverse momentum in `dparams` scales inversely with
the energy unit. The adapter preserves imported `dparams` for re-export.
Phoenix supplies no reference origin with those numbers. The reader never
infers a global reference from them or from the first trajectory point.

Decorations such as labels, cut metadata and style hints retain their source
values. Phoenix reserves typed field names per object kind, even when the
field is absent. For example, supply track `pT` through `TrackInput::pt`.
Use a nested object for raw producer attributes with conflicting names.

The codec handles [Phoenix's documented object kinds](https://github.com/HSF/phoenix/blob/main/guides/developers/event_data_format.md),
including planar and eight-corner calorimeter cells. It preserves nested
decorations, named empty collections, parameter-only tracks and associations.
Point arrays and vertex coordinates are written as objects with `pos`.
Run, event, hit, channel and cell identifiers are written as strings to
preserve large integers in JavaScript. Detector element keys are separate
from channel and cell IDs. Phoenix has no standard field for detector
references, so exporting a hit or cell with an element key raises an error.

Malformed input throws `nodehammer::Error` with code `NH1400`. Invalid or
unrepresentable output raises `NH1401`, including reserved decorations,
global track references, track states and cluster membership. Adding a
trajectory leaves those restrictions in place.
Independent track-to-hit associations round-trip through the Nodehammer
extension `nodehammerHitLinks`, an ordered array of `collection:row` strings.
Other Phoenix clients may ignore this field.
A Phoenix track without a sampled segment produces `NH1402`. A link to an
omitted collection or row produces `NH1403` and survives re-export.

Both JSON readers treat `null` in optional measurements such as `time` or
`chi2` as missing and report `NH1408`. Required numbers, individual vector
components and identifiers still require valid values.

## Reading EDM4hep JSON

Pass the text produced by
[`edm4hep2json`](https://github.com/key4hep/EDM4hep#dumping-to-json)
to [`fromEdm4hepJson`](../include/nodehammer/edm4hep_json.hpp). The connector
and WASM code read the JSON without linking ROOT, podio or EDM4hep.
The reader uses the EDM4hep conventions of mm, GeV, ns and radians. It keeps
the original event key, exact run and event numbers and the raw header timestamp.

```cpp
#include <nodehammer/edm4hep_json.hpp>

auto result = nodehammer::fromEdm4hepJson(jsonText);
nodehammer::EventScene selected;
for (const auto &event : result.events) {
    if (event.key() == "Event 12") {
        selected = event;
        break;
    }
}
// selected.valid() tells you whether the event was found.
```

- Collection types determine the mapping. The reader indexes each event's
  numeric collection IDs before resolving references, so forward links work.
  The scene retains names, types, IDs and schema versions. A subset
  contains ordered source IDs and row indices pointing into owning collections.
- Tracker hits, track states, vertices, calorimeter hits, clusters, simulated
  energy contributions, reconstructed particles and MC particles have typed
  rows. Tracks keep ordered hit links separately from their local helix states.
  A helix reference point is a pivot. The reader keeps curvature and slope
  without assuming a magnetic field or extrapolating a trajectory.
- A cluster's position is its measured centroid. Its intrinsic angles describe
  the shower axis. A cell ID stays independent of the geometry catalog.
  Simulation contributions link a deposit to individual steps and MC particles.
- The reader preserves additional row attributes. Other collection types,
  including experiment-specific associations, retain their original rows with
  diagnostic `NH1405`. References to omitted collections keep their numeric
  IDs. The reader groups missing targets (`NH1403`) by source collection,
  relation and target within an event and reports the first example.
- The podio markers `-1` and `-2` stand for unavailable objects. Subsets keep
  these slots so later row numbers stay stable. Relation lists keep available
  links in order. A list containing only unavailable objects is absent, while
  an explicit `[]` remains a known empty list. Malformed JSON, duplicate
  collection IDs and indices below `-2` raise `Error` with `NH1404`.

The builder keeps general reconstructed particles separate from the named
Phoenix muon, electron and photon collections. A PDG code alone cannot
preserve the source collection kind, vertex links and daughter relations.

EDM4hep support is import-only. Phoenix export rejects source collections
and other data that it cannot represent. The opaque scene has no public row
access for converting an imported event. A producer that also needs Phoenix
output can build a compatible selection directly from its original data.

## Saving and loading geometry

```cpp
#include <nodehammer/dd4hep.hpp>
#include <nodehammer/nhb.hpp>

auto result = nodehammer::fromDD4hep(detector); // dd4hep::Detector&
nodehammer::writeNhb(result.scene, "detector.nhb.zst");
auto restored = nodehammer::readNhb("detector.nhb.zst");
```

The caller retains ownership of the detector. Both imports return a scene
and diagnostics. File and codec failures throw `nodehammer::Error`.

`writeNhb` writes NHS9. Use `.nhb` for raw geometry or `.nhb.zst` for zstd.
The optional third argument sets the compression level (default 3) and has
no effect on raw files. `readNhb` accepts NHS9 and legacy NHS8, preserving
the legacy warning in `restored.diags`. These functions always select NHB
and require no format registry or experiment backend.

DD4hep automatically binds sensitive placements to readout keys. GeoModel
clients can supply an experiment lookup through `identifyElement`. See
[identifying placements](event-catalog.md#identifying-placements-during-import).
Pass the final NHB bytes to `detectorRevision` before building events.
Rebuild clients against the updated SDK headers when upgrading these adapters.

For an in-memory handoff, use the same codec directly.

```cpp
auto bytes = nodehammer::toNhbZstd(result.scene);
auto received = nodehammer::fromNhb(bytes);
```

Both SDK libraries absorb static zstd.
Their public CMake interfaces expose no implementation dependencies. Enabled
experiment backends remain shared runtime dependencies, so a process loading
a plugin must be able to locate those libraries and the connector.

## Building and installing

### Minimal SDK

```sh
cmake -S . -B build-connector -G Ninja \
  -DNODEHAMMER_CONNECTOR_ONLY=ON \
  -DCMAKE_BUILD_TYPE=Release
cmake --build build-connector
cmake --install build-connector --prefix /path/to/install
```

### Full SDK plus executable

```sh
cmake -S . -B build-full -G Ninja \
  -DNODEHAMMER_BUILD_SHARED=ON -DCMAKE_BUILD_TYPE=Release
cmake --build build-full
cmake --install build-full --prefix /path/to/install
```

The full SDK installs both shared libraries, the executable, public headers
and the CMake package. The minimal SDK omits the full library's I/O, config
and render headers. Both SDKs include adapter headers for TGeo, DD4hep and GeoModel.
For disabled backends these headers report a compile error with rebuild
instructions.

Both SDKs need two CMake **install components**. `Development` contains
headers, exports and shared link files. `Runtime` contains the shared
libraries and, for full builds, the executable. An unfiltered
`cmake --install` installs both. Use the separate `find_package` components
above to choose which library a consumer links.

Use a compatible compiler, C++ runtime, and build configuration, especially on
Windows. Backend selection is shared across targets in one build directory.
Different selections require separate builds.

## Compilation and Python packaging

Connector translation units compile as C++20 into an object library. On
macOS/Linux, those objects are reused in the connector shared library, the internal
complete `nodehammer_lib` archive, and `nodehammer_shared`. Remaining library
sources compile as C++23. Windows builds separate static and DLL connector
objects because their export annotations differ. The full build compiles the
GeoModel SQLite reader separately as C++20 and links it only into the full
libraries.

The executable links the full static archive. That archive contains
nodehammer's own objects. CMake supplies third-party dependencies at the
final link. The archive stays in the build tree.

Python links the full shared library. Wheel builds select the Python build
target and install component, packaging the extension and its sibling shared
library without the SDK, standalone executable, or static archives. They do not
build the unused static variant.

## Verification

`bash ci/verify-connector.sh build/connector-ci` builds the standalone SDK,
checks its installation and runs a C++20 consumer using both the installed
package and a FetchContent source override. Set `NH_CONNECTOR_REVISION` to a
commit in the local repository to test a pinned Git checkout instead of the
override. Both paths load a plugin into a host that has no nodehammer link
and round-trip the Open Data Detector through compressed NHB. The full
ROOT-enabled build also compares the connector's NHB output with the full
library's output.
