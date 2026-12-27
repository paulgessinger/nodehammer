# Experimental NHE1 event record

One record holds one immutable [EventScene](../include/nodehammer/event_scene.hpp).
It has the same bytes in a live message and in an
[indexed recording](event-recording.md). Each record contains a size-prefixed
[`NHF2` FlatBuffer](../schemas/event.fbs).

When upgrading from the earlier experimental payload, rebuild producers
against the new connector and regenerate recordings from their source data.
The `NHE1` tag alone does not identify a compatible payload. Rebuild the
WASM viewer too and republish static sites with their updated recordings.
The CLI checks the web runtime schema to catch mismatched bundles.

## Using the C++20 connector

The hit and cell builders now use `CellId` for `channelId` and `cellId`.
Pass an unsigned integer or a string directly. For an absent ID, omit the
field or use `CellId{}`. If you previously passed an optional string,
use `id ? nodehammer::CellId{*id} : nodehammer::CellId{}`. This keeps
zero and strings with leading zeroes distinct from a missing ID.

```cpp
#include <nodehammer/event_builder.hpp>
#include <nodehammer/event_record.hpp>

nodehammer::EventBuilder event("run/42");
event.hits("Pixel").add({.position = nodehammer::Vec3{1, 2, 3}});
auto bytes = nodehammer::encodeEventRecord(event.finish());
auto scene = nodehammer::decodeEventRecord(bytes);
```

By default the encoder compresses each event independently with zstd level 3.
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
| 5 | u8 | Payload format, always 2 for a size-prefixed `NHF2` FlatBuffer |
| 6 | 2 bytes | Reserved, both zero |
| 8 | u64 | Stored payload length |
| 16 | u64 | Decoded payload length |
| 24 | u32 | IEEE CRC-32 of the stored payload |
| 28 | bytes | Payload |

Both lengths must be positive and at most 128 MiB. The codec budgets
256 MiB per expanded scene and allows up to 128 nested metadata values.
A range reader also charges each retained scene against the range budget.
Native and WASM readers charge the same fixed sizes. Charges include
1024 bytes per event, 96 bytes per contribution collection, 352 bytes per
calorimeter cell, hit or track state, and 192 bytes per calorimeter contribution.
Strings, metadata and relation vectors are charged separately. For
example, a million contributions alone use 192,000,000 bytes of the
268,435,456-byte scene budget. Actual memory use also includes temporary
transfer and decompression buffers, allocator overhead and render data.
The CRC detects accidental damage. Reject
invalid data (`NH1411`) and unsupported encodings (`NH1412`) before
installing a replacement event.

## FlatBuffers payload

The decoded payload contains one [`Event`](../schemas/event.fbs) with file
identifier `NHF2`. Its u32 size prefix counts the bytes after the prefix.
The NHE1 decoded length includes the prefix. The 28-byte record header does
not guarantee eight-byte alignment. Readers must ensure alignment and verify
the buffer before accessing event rows.

For schema extensions, append fields to tables. If ignoring a field would
change the event, assign a bit in `Event.required_features`. Readers reject
unknown bits with `NH1412` and inconsistent feature declarations with `NH1411`.

Bit 0 (mask `0x1`) is set exactly when at least one hit has a `drift_circle`.
This also applies to hits with a detector element. Older NHF2 readers reject
such records before they can lose the circle and report an element-only hit.
Records without drift circles keep the original zero mask.

Coordinates are in world mm, energy in GeV, momentum in GeV/c, times in
ns and angles in radians. A source header timestamp remains an opaque u64.
Measurements use IEEE binary64, including signed energies.

- The root contains the nonempty event key, optional run and event strings,
  optional timestamp and detector revision, header attributes and event
  attributes. The key, run and event strings use UTF-8 and exclude NUL.
- A metadata `Value` has one field set, or none for null. Signed and unsigned
  64-bit integers are distinct. Object members retain their order.
- Named collections preserve source row order.
  A typed reference stores the target collection name, u64 row and optional
  unresolved source collection ID (u32). A row index beyond the reader's
  addressable range fails decoding. Missing and known-empty relations
  have separate representations. A readout name and u64 element ID identify
  a sensor independently of an electronics channel ID.
- A hit has at most one shape among `position`, `segment`, `box` and
  `drift_circle`. A shapeless hit requires a detector element. The `circular`
  flag applies only to a point position.
- `DriftCircle` stores a center and nonnegative radius in mm, followed by
  the wire axis. All seven components must be finite. The axis is nonzero
  and retains its original length. A radius of zero represents a wire hit.
- In `CaloCells`, the dense energy vector sets the row count. The writer
  omits absent columns. Dense columns store one value per cell. Sparse
  columns pair each value with a strictly increasing u32 row index.
  `cell_id_delta` stores u64 differences. The separate `cell_id`
  column keeps exceptional source strings such as `"0007"` using one u32
  length per string and concatenated bytes. A row can use at most one column.
  `CellExtra` holds attributes and contribution links by row.
- Clusters, planar cells, irregular cells and hits use optional u64 deltas
  for numeric IDs. An ID may instead have a source string. Supplying both
  representations for the same ID is invalid.

An event containing just the [AllCalo study](event-data-and-outlines.md#calorimeter-storage-experiment)
triples uses 24 bytes per cell for dense energy, eta and phi values before
compression, plus fixed framing, names and FlatBuffers overhead.

## Integer ID columns

Each integer ID field has its own running value within its containing vector.
Start at zero, preserve source order and write `current - previous` for each
present number. Reconstruct by adding each delta to the previous value.
Both operations wrap at the field's unsigned width. For example, the u64
IDs `[9, 9, 8]` produce `[9, 0, 18446744073709551615]`. Missing entries and
text labels leave the running value unchanged. An ID of zero is present.

- Use u64 for cell, channel and detector element IDs, reference rows and
  vertex track group rows. Check a reference row against the platform's
  addressable range after reconstruction.
- Use u32 for source collection IDs, unresolved collection IDs and both
  components of a subset object ID. Interpret a reconstructed subset index
  as signed int32 to recover the source markers `-1` and `-2`.
- Reset at every collection and nested vector, including each track's states
  and each relation list. A row's independent fields, such as start and
  decay vertex references, never share a running value.

Sparse row positions, lengths, measurement values and metadata stay absolute.
The same encoding applies to raw and zstd-compressed events.
