# Experimental NHE1 event record

One record holds one immutable [EventScene](../include/nodehammer/event_scene.hpp).
It has the same bytes in a live message and in an
[indexed recording](../include/nodehammer/event_recording.hpp). The format is
provisional pending comparison with the earlier NHE work.

## Using the C++20 connector

```cpp
#include <nodehammer/event_builder.hpp>
#include <nodehammer/event_record.hpp>

nodehammer::EventBuilder event("run/42");
event.hits("Pixel").add({.position = nodehammer::Vec3{1, 2, 3}});
auto bytes = nodehammer::encodeEventRecord(event.finish());
auto scene = nodehammer::decodeEventRecord(bytes);
```

Pass `false` as the second encoding argument for an uncompressed payload.
If a hit or state refers to a detector element, use
`event.setDetectorRevision(nodehammer::detectorRevision(nhbBytes))` before
finishing the event. The [NHB API](../include/nodehammer/nhb.hpp) computes
that ID from the detector. The detector stays separate from every event.

## Framing

Integers are little-endian. Read `eventRecordHeaderSize` bytes and call
`eventRecordSize(header)` for the total length including the header. Check
that the result fits the available input before fetching the payload.
Pass exactly that span to `decodeEventRecord`.

| Byte offset | Type | Field |
| ---: | --- | --- |
| 0 | 4 bytes | ASCII `NHE1` |
| 4 | u8 | 0 for raw bytes, 1 for a single zstd frame with a declared content size |
| 5 | 3 bytes | Reserved, all zero |
| 8 | u64 | Stored payload length |
| 16 | u64 | Decoded payload length |
| 24 | u32 | IEEE CRC-32 of the stored payload |
| 28 | bytes | Payload |

Both lengths must be positive and at most 128 MiB. The codec budgets
256 MiB per expanded scene and allows up to 128 nested metadata values.
A range reader also charges each retained scene against the range budget.
Charges use fixed conservative sizes on native and WASM, including 1024
bytes per root and 352 bytes per calorimeter cell. Actual memory use also
includes temporary transfer and decompression buffers, allocator overhead
and render data. The CRC detects accidental damage. Reject
invalid data (`NH1411`) and unsupported encodings (`NH1412`) before
installing a replacement event.

## Payload

Coordinates are in world mm, energy in GeV, momentum in GeV/c, times in
ns and angles in radians. A source header timestamp remains an opaque u64.
The [codec](../src/event/event_record.cpp) uses one field order for both
directions. The [tests](../tests/event/test_event_record.cpp) include a fixed
byte fixture shared by native and WASM builds.

- The header contains the nonempty event key, optional run and event strings,
  optional timestamp and detector revision, header attributes and event
  attributes. The key, run and event strings use UTF-8 and exclude NUL.
  Source collections precede the typed collections in the order
  defined by `Payload::event`.
- Strings have u32 byte lengths. Variable arrays have u32 element counts.
  Fixed arrays use their schema length. Measurements are IEEE binary64.
  Booleans and optional flags use one byte, 0 or 1. Variants start with a
  fixed u8 tag. The table below lists their meanings.
- A named collection stores its name followed by rows in source order.
  A typed reference stores the target collection name, u64 row and optional
  unresolved source collection ID (u32). A row index beyond the reader's
  addressable range fails decoding. Missing and known-empty relations
  have separate representations. A readout name and u64 element ID identify
  a sensor independently of an electronics channel ID.
- Calorimeter cell rows use one dense energy column followed by optional
  columns for eta, phi, theta, radius, z, side, length, cell ID, position,
  time, element, attributes and contributions. Each optional column starts
  with a u8 mode. Mode 0 omits it, mode 1 stores all values and mode 2
  stores one bitmap per eight rows followed by the present values for that
  block, low bit first. Unused bits in the last bitmap must be zero.

| Field | Tags in order, starting at zero |
| --- | --- |
| Metadata | Null, boolean, i64, u64, binary64, string, array, ordered object |
| Hit shape | Element only, point, segment, axis-aligned box |
| Track reference | Absent, global parameters, Phoenix parameters |
| Track state parameters | Absent, global parameters, EDM4hep helix |
| State location | Unspecified, perigee, interaction point, first hit, last hit, calorimeter, vertex |

An event containing just the [AllCalo study](event-data-and-outlines.md#calorimeter-storage-experiment)
triples uses 24 bytes per cell plus fixed framing, names and column modes
before compression. Decoding currently materializes the typed event rows.
