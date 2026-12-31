# Binding events to detector elements

The [C++20 connector](connector.md) can attach a sensor catalog to an NHB
scene. Supply the placement and identifier from the experiment while its
geometry and alignment are available. A measurement can then point to the
sensor by readout and ID, even when the viewer merges its mesh with other
geometry. One sensor can serve many channels.

## Identifying placements during import

DD4hep XML import and `fromDD4hep(detector)` collect the physical volume IDs
along each sensitive placement path. The readout descriptor encodes them as
a 64-bit volume ID. Pixel or strip channel coordinates belong on the event.
The inspector can decode the contiguous unsigned prefix of the descriptor.
A missing readout, absent IDs or unknown field leaves the placement unbound
and produces NH0109 unless the callback handles it. If multiple placements
share a native key, the importer warns and omits all occurrences of that
key while keeping unique bindings in the same readout.

The bundled ODD already contains 92,344 bindings across 12 readouts. For
example, the first barrel sensor in the demo is `{"PixelBarrelReadout", 6}`.
Use the revision of the published NHB and the same readout and ID in events.

Both native adapters accept a synchronous callback. Return `ctx.useDefault()`
to keep the backend choice, `ctx.skip()` to omit the placement or
`ctx.bind(readout, id)` to supply its single key. Duplicate explicit keys fail validation.
Throw an exception to fail the import. Native objects and path spans are
borrowed only for the callback. Paths contain zero-based daughter indices
from the root. The importer assigns source ordinals.

```cpp
auto geometry = nodehammer::fromDD4hep(detector, {
    .identifyElement = [&](const auto& ctx) {
        if (ctx.element) {
            if (auto id = experimentId(*ctx.element)) {
                return ctx.bind("Tracker", *id);
            }
        }
        return ctx.useDefault();
    }});
```

DD4hep calls the resolver for sensitive occurrences. It exposes the native
`placement`, an optional exact `element` pointer and an optional `defaultKey`.
GeoModel calls it for every occurrence, including the root. Its placement
ID is local metadata, so the default leaves the occurrence unbound. Capture
the experiment's own lookup, using `ctx.parent`, `ctx.placementId` or
`ctx.path` as needed to distinguish repeated volumes.

```cpp
auto geometry = nodehammer::fromGeoModel(world, {
    .identifyElement = [&](const auto& ctx) {
        auto it = index.find(&ctx.volume);
        if (it == index.end()) {
            return ctx.skip();
        }
        return ctx.bind("ATLAS", it->second->identify().get_compact());
    }});
```

## Annotating a source

`withDetectorCatalog` replaces the complete catalog on a copy. Use it when
the experiment already has a mapping for an existing scene.

The following example uses a **synthetic** ID for a real placement in
the bundled ODD tracker. The [placement study](event-data-and-outlines.md#first-test-on-the-open-data-detector)
identifies source ordinal 5255 as a silicon barrel sensor. ODD uses cm.

```cpp
#include <nodehammer/event_builder.hpp>
#include <nodehammer/event_record.hpp>
#include <nodehammer/nhb.hpp>

auto geometry = nodehammer::readNhb("odd.nhb.zst").scene;
auto tagged = nodehammer::withDetectorCatalog(
    geometry, {.worldUnitsPerMillimeter = 0.1,
               .alignment = "example-1",
               .elements = {{"demo.pixel", 42, 5255}},
               .idSpecs = {{"demo.pixel", "sensor:4,layer:4"}}});
auto bytes = nodehammer::toNhbZstd(tagged);
auto revision = nodehammer::detectorRevision(bytes);

nodehammer::EventBuilder event{"run/42"};
event.setDetectorRevision(revision);
auto hit = event.hits("Pixels").add({
    .position = nodehammer::Vec3{32.51222, -2.69750, -482.25},
    .element = nodehammer::DetectorElementKey{"demo.pixel", 42},
    .channelId = "9007199254740993"});
event.tracks("Fitted").add().addHit(hit);
auto record = nodehammer::encodeEventRecord(event.finish());
```

Send or save the annotated detector bytes once. Use that revision for every
record made with the same geometry. In the [viewer](event-viewer.md), load
the annotated detector and select the hit or
its linked track. A hit can also omit its position and supply just the key.

Count physical placements in depth-first preorder, with the root at zero
and daughters in their stored order. Repeated logical volumes count once
per placement. Use the actual source graph before filtering and merging.
A readout name must be nonempty and each 64-bit ID must be unique within
that readout. Zero and multiple keys on one placement are valid. Use
`detectorCatalog(scene)` to read back the entries, sorted by readout and
ID. Pass `{}` to `withDetectorCatalog` to remove them from a copy.

## Describing element IDs

The optional `DetectorCatalog::idSpecs` map gives each readout its own
display layout. In the example above, ID 42 is hexadecimal `0x2a`. The
low four bits give sensor 10 and the next four give layer 2. **Geometry**
shows `demo.pixel[42]` and `layer 2, sensor 10`. Omit the map entry to
show just the raw key. This also works for older files without a layout.

Write a comma-separated list of `name:width` fields, starting at bit zero.
Each field follows the preceding one with no gap. Widths are positive
decimal integers totalling at most 64 bits. Values are unsigned. Names
are case-sensitive, unique within a readout and cannot contain commas,
colons or control characters. Spaces and tabs around names and widths
are ignored. The connector checks the layout and readout name when you
attach the catalog and when you load it.

The inspector lists the most significant described field first and includes
zero values. Matching always uses the readout name and the full 64-bit ID,
including any high bits left out of the layout. The layout lives in the
NHB file, so an event only needs the original key.

Rebuild C++ clients that use `DetectorCatalog` when upgrading the connector.
The new map changes the size of that public type.

## Matching a detector

`detectorRevision` validates an annotated raw or zstd-compressed NHB.
The identifier is `nhb-fnv1a64:<hash>:<length>`, using the 16 lowercase
hex digits of FNV-1a 64 and the decimal byte count of the complete
uncompressed file. This identifies matching content for display and
provides no authentication. Recompression preserves it. A changed
alignment label, placement order, transform, binding or ID layout requires a new
revision. Compute it from the exact published bytes once per geometry.

The viewer adopts the scale from an exact revision match unless you choose
a scale explicitly. It checks both the revision and the scale. A mismatch
suppresses outlines and explains why in the Events panel. Independently
positioned measurements can still draw. Explicit links from tracks to hits
and clusters to cells highlight their visible sensors. No spatial search
or experiment-specific channel decoding runs in the viewer.

The [NHS9 extension](nhs9-current.txt) stores the bindings and optional ID
layouts and reuses the source solid and transform. Shape overrides and virtual cells
with independent transforms remain [design proposals](event-data-and-outlines.md#shape-fidelity).

The viewer resolves against the original source through filtering and
hull approximation. A converted detector whose topology changes loses
the original catalog with warning `NH0206`. Bind the new placements before
publishing events for the reduced geometry.

Use `.nhb` or `.nhb.zst` to preserve the catalog. Semantic JSON (`.json`
or `.json.zst`) omits the bindings, ID layouts, alignment and scale even
when the placement order stays the same. `convert` warns with `NH0206`
and `--strict` rejects the conversion before writing any output. The C++
`write` function has no warning channel, so choose NHB explicitly for
detectors that will be paired with events.
