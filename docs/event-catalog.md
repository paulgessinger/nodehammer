# Binding events to detector elements

The [C++20 connector](connector.md) can attach a sensor catalog to an NHB
scene. Supply the placement and identifier from the experiment while its
geometry and alignment are available. A measurement can then point to the
sensor by readout and ID, even when the viewer merges its mesh with other
geometry. One sensor can serve many channels.

## Annotating a source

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
               .elements = {{"demo.pixel", 42, 5255}}});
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

## Matching a detector

`detectorRevision` validates an annotated raw or zstd-compressed NHB.
The identifier is `nhb-fnv1a64:<hash>:<length>`, using the 16 lowercase
hex digits of FNV-1a 64 and the decimal byte count of the complete
uncompressed file. This identifies matching content for display and
provides no authentication. Recompression preserves it. A changed
alignment label, placement order, transform or binding requires a new
revision. Compute it from the exact published bytes once per geometry.

The viewer adopts the scale from an exact revision match unless you choose
a scale explicitly. It checks both the revision and the scale. A mismatch
suppresses outlines and explains why in the Events panel. Independently
positioned measurements can still draw. Explicit links from tracks to hits
and clusters to cells highlight their visible sensors. No spatial search
or experiment-specific channel decoding runs in the viewer.

The [NHS9 extension](nhs9-current.txt) stores only the bindings and
reuses the source solid and transform. Shape overrides and virtual cells
with independent transforms remain [design proposals](event-data-and-outlines.md#shape-fidelity).

The viewer resolves against the original source through filtering and
hull approximation. A converted detector whose topology changes loses
the original catalog with warning `NH0206`. Bind the new placements before
publishing events for the reduced geometry.
