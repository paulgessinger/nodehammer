# Work with NHE recordings

Use the native `nodehammer events` commands to pack JiveXML or JSON files
into one indexed recording, inspect its contents and extract a single event.
The experimental recording stores independent [NHE records](event-record.md)
followed by an index and footer. Detector geometry stays separate.

## Pack event files

```bash
nodehammer events pack -i events.json -o run.nhe
nodehammer events pack -i first.xml -i second.xml --event-format jivexml -o atlas.nhe
nodehammer events list -i run.nhe
nodehammer viewer open --event-file run.nhe --event-index 0
```

Repeat `-i` to append files in order. With the default `--event-format auto`,
the reader checks each file separately, so a recording can combine input
formats. An explicit format applies to every file. Warnings identify the
input path. If reading or encoding an event fails, the command reports
the affected file and leaves no partial recording.

- **JiveXML** (`jivexml`) expects one `<Event>` per file. The event key is
  `runNumber/eventNumber`, with `unknown` for each missing number. Repeated
  keys are valid. Use `--event-index` to select a particular occurrence.
- **Phoenix** (`phoenix`) and **EDM4hep** (`edm4hep`) expect a JSON object
  keyed by event name. Packing keeps the order of the map entries. Auto
  detection checks collection structure. Choose the format explicitly if
  detection is inconclusive. Conflicting signatures in one map are an error.

Energy units are independent of detection. For Phoenix input in MeV, add
`--event-energy-scale 0.001` to convert energies to GeV. The scale must
be finite and positive. Every input must be Phoenix when specifying a scale,
even if the scale is 1.
Each event is compressed independently with zstd by default. Add `--raw`
for uncompressed records.

Packing reads one whole input at a time and keeps that file's decoded scenes
in memory while writing its records.
For long jobs, write events as they are produced with
[`EventRecordingWriter`](../include/nodehammer/event_recording.hpp).
The [Geant4 example](framework-events.md) also demonstrates live inspection.

## List and extract events

`events list` reads only the footer and index. Its JSON output has
`schema` equal to 1 and an `events` array in recording order. Each row has
the zero-based `index`, the event `key`, optional `runNumber` and
`eventNumber`, and the stored byte `offset` and `length`. Run and event
numbers are strings or `null`, preserving leading zeros and large IDs.
Offsets count from the start of the file. Lengths include the record header.

```bash
nodehammer events extract -i run.nhe --event-index 1 -o step.nhe
```

This validates the second event against its index entry and copies its
stored bytes exactly. The result is a standalone record for
`decodeEventRecord` or `showRecordAndWait`. To add an index and footer to
that record, use `events recover`.

## Recover an interrupted run

```bash
nodehammer events recover -i interrupted.nhe -o recovered.nhe
nodehammer events list -i recovered.nhe
```

Recovery reads complete records from the beginning and builds a fresh
index. It reports the count, stop offset, stop reason and number of
discarded bytes on standard error. An incomplete final header or payload
is discarded. Any old index and footer also count as discarded bytes.
A corrupt complete record or a file without a complete event fails
recovery. If a length field is damaged, the discarded tail may include
intact events. Recovery never searches inside a payload for a new header.

All three writing commands print the new path on standard output. They
require an unused destination and leave the input untouched. They stage
the finished file in the destination directory and publish it with a
hard link. Choose a filesystem that supports hard links across directories.
On exFAT or AFS, write to local storage first, then copy the result.
