# The nodehammer connector

Link `nodehammer::connector` to convert geometry and exchange event data in a
native C++20 application. The connector reads and writes raw or zstd-compressed
[NHB geometry](#saving-and-loading-geometry) in files and memory. It can use
the application's existing ROOT, DD4hep and GeoModel installations.
For events it supports [Phoenix JSON import and export](#events-in-memory)
and [EDM4hep JSON import](#reading-edm4hep-json).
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
need a compatible host compiler for the schemas. Generated schema headers
stay in the build tree.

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

An [`EventScene`](../include/nodehammer/event_scene.hpp) owns one event.
Populate its typed collection vectors directly or use `append` to get a
reference for another object. Collection names are unique within an object
kind. References contain the collection name and zero-based row index, so
they survive vector growth. Preserve row order and collection names when
editing a linked event.

```cpp
#include <nodehammer/phoenix_json.hpp>

nodehammer::EventScene event;
event.key = "run42/event17";

nodehammer::EventCollection<nodehammer::EventTrack> tracks{"Fitted", {}};
nodehammer::EventTrack track;
track.samples = {{1, 2, 3}, {4, 5, 6}};
track.attributes.emplace_back("color", nodehammer::EventValue{"red"});
nodehammer::EventVertex vertex;
vertex.position = {1, 2, 3};
vertex.addTrack(tracks.append(track));
event.tracks.push_back(std::move(tracks));
event.vertices.push_back({"Primary", {vertex}});

auto json = nodehammer::toPhoenixJson(event);
auto decoded = nodehammer::fromPhoenixJson(json);
```

The [Phoenix codec](../include/nodehammer/phoenix_json.hpp) reads an event map
in file order. The result holds all decoded events and their diagnostics.
Use `toPhoenixJson(decoded.events, decoded.units)` to write the entire map
in the input convention. For a source using centimetres, MeV and ns, pass
`PhoenixUnits{10, 0.001, 1}` to the reader. Defaults are mm, GeV and ns.
Angles are radians. The inverse momentum in `dparams` scales inversely with
the energy unit. Decorations such as labels, cut metadata and style hints
retain their source values.

The codec handles [Phoenix's documented object kinds](https://github.com/HSF/phoenix/blob/main/guides/developers/event_data_format.md),
including planar and eight-corner calorimeter cells. It preserves nested
decorations, named empty collections, parameter-only tracks and associations.
Point arrays and vertex coordinates are written as objects with `pos`.
Run, event, hit, channel and cell identifiers are written as strings to
preserve large integers in JavaScript. Detector element keys are separate
from channel IDs. Phoenix has no standard field for detector references,
so exporting a hit with an element key raises an error.

Malformed input throws `nodehammer::Error` with code `NH1400`. Invalid or
unrepresentable output raises `NH1401`. A track without a sampled segment
produces `NH1402`. A link to an omitted collection or row produces `NH1403`
and survives re-export. Use `nodehammer::resolve(event.tracks, ref)` to
look up a track. It returns a borrowed pointer or `nullptr`.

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
for (const auto &event : result.events) {
    for (const auto &collection : event.caloClusters) {
        for (const auto &cluster : collection.rows) {
            if (!cluster.hits) {
                continue; // This source did not supply membership.
            }
            for (const auto &ref : *cluster.hits) {
                if (const auto *cell = nodehammer::resolve(event.caloCells, ref)) {
                    // cell->energy is one deposit. cluster.energy remains calibrated.
                }
            }
        }
    }
}
```

- Collection types determine the mapping. The reader indexes each event's
  numeric collection IDs before resolving references, so forward links work.
  `sourceCollections` retains names, types, IDs and schema versions. A subset
  contains ordered source IDs and row indices pointing into owning collections.
- Tracker hits, track states, vertices, calorimeter hits, clusters, simulated
  energy contributions, reconstructed particles and MC particles have typed
  rows. Track samples follow the linked hit order when every position resolves.
  A helix reference point is a pivot. The reader keeps curvature and slope
  without assuming a magnetic field or extrapolating a trajectory.
- A cluster's position is its measured centroid. Its intrinsic angles describe
  the shower axis. A cell ID stays independent of the geometry catalog.
  Simulation contributions link a deposit to individual steps and MC particles.
- Additional row fields remain in `attributes`. Other collection types, including
  experiment-specific associations, retain their rows in `untypedRows` with
  diagnostic `NH1405`. Missing link targets produce `NH1403`. References to omitted
  collections keep the numeric ID in `unresolvedCollectionId`. Malformed JSON,
  duplicate collection IDs and invalid indices raise `Error` with `NH1404`.

EDM4hep support is import-only. Phoenix export rejects events containing
source collections or other data that it cannot represent. Build a separate
Phoenix-compatible event to make an explicit selection for export.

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
