# Experimental NHE v1 recording

A recording concatenates zero or more independent [NHE1 records](event-record.md),
one index and a 32-byte footer. There is no file header or padding. All
integers are little-endian. The zero-based position in the index identifies
an event even when keys repeat. See the [CLI guide](events-cli.md) for
packing, listing, extraction and recovery.

For example, `nodehammer events pack -i first.xml -i second.xml -o run.nhe`
stores two JiveXML events at ordinals 0 and 1. Each XML file supplies one
`Event`. The index preserves run and event numbers as strings, including
leading zeros. A JSON map contributes one record per entry in source order.

## Seek from the end

Read the final 32 bytes first. Offsets count bytes from the start of the file.

| Footer byte | Type | Field |
| ---: | --- | --- |
| 0 | 4 bytes | ASCII `NHT1` |
| 4 | u32 | Flags, must be zero |
| 8 | u64 | Index offset |
| 16 | u64 | Index length including its tag, at most 64 MiB |
| 24 | u32 | Entry count, at most 1,000,000 |
| 28 | u32 | IEEE CRC-32 of the entire index |

The index begins with ASCII `NHI1`, followed by one entry per record.
Each entry stores the record offset (u64), stored length (u64), IEEE CRC-32
(u32), then the key, run number and event number. Length and checksum cover
the entire stored record including its 28-byte header. Each stored or decoded
payload is limited to 128 MiB. Records must cover the bytes before the index
exactly, in order, and the index must end at the footer.

Strings use a u32 byte count followed by UTF-8 bytes without NUL. The key
must be nonempty. For either number, `0xffffffff` means missing and zero
means a present empty string.

## Read and write

The [C++ API](../include/nodehammer/event_recording.hpp) opens a path or an
immutable source via `EventRecording(size, readAt)`. Each callback must return
exactly the requested bytes or throw. Opening reads only the footer and index.
`record(i)` checks framing, length and checksum and returns the stored bytes.
`read(i)` also decodes the scene and checks its identity against the index.
`readRange(first, count, budget)` makes one contiguous read for a nonempty
range. The default 128 MiB budget applies separately to total transfer,
decoded payloads and retained scene charges. Asynchronous clients can use
`decodeEventIndex(indexAndFooter, fileSize)` then `decodeIndexedEvent(entry, bytes)`.

`EventRecordingWriter(path)` truncates the destination. `append(scene)` writes
one FlatBuffer per event, compressed independently with zstd level 3. Pass
`false` to the constructor for raw records. `appendRecord(bytes)` validates
and preserves an existing NHF2 record without recompression.
Each append flushes the stream. Call `finish()` to write the index and footer.

## Recovery

`recoverEventRecording(input, output)` copies complete records into a new
file and rebuilds the index. It reports the count, stop offset, discarded
bytes and reason (end of file, old index, partial header or partial payload).
A surviving footer must agree with the index boundary. Without one, any
available index prefix must match the rebuilt index. A corrupt complete
record or no complete records aborts recovery. When a payload extends
past EOF, recovery stops at that record. A damaged length can hide later
intact events in the discarded tail. Keep the original file for diagnosis.
Publishing the result requires hard links and an unused destination.
Recording errors use `NH1413`.
