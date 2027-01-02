# Event display design

**Debugging one event at a time comes first.** A reconstruction job hands
an event to a running viewer. The physicist can inspect a track, change the
detector cut and follow a link to a hit. The job waits until the user chooses
**Next** or **Stop**. Saving that event should let a colleague inspect the
same data offline or in a published web display.

Use one event session for files, hosted datasets and live input. Keep the
detector loaded across event changes. The [same NHE record](#4-nhe-records-and-indexed-files)
can travel on its own or occupy a byte range in a recording.

## Current implementation

The [viewer guide](event-viewer.md) covers local files, published datasets,
blocking debugging and optional monitoring. Native and locally served WASM
viewers share the [same producer protocol](#6-native-web-and-embedded-control).
The [Geant4](framework-events.md) and [ACTS](acts-events.md) examples use real framework producers.
Native and WASM readers share the [NHE1 record](event-record.md) codec.
Its NHF2 FlatBuffers payload stores integer ID deltas in source order.

### Supported event formats

| Input | Read | Write | Where it works |
| --- | --- | --- | --- |
| Phoenix JSON | Yes | [Representable fields](connector.md#phoenix-json) | Connector, native library and WASM |
| EDM4hep JSON from `edm4hep2json` | Yes | No | Connector, native library and WASM |
| [ATLAS JiveXML](connector.md#event-readers-and-jivexml) | One event per XML file | No | Connector, native library and WASM |
| [NHE1 record](event-record.md) or [indexed recording](event-recording.md) | Yes | C++ connector and [recording CLI](events-cli.md) | Connector, native library and WASM |
| In-memory [EventScene](../include/nodehammer/event_scene.hpp) | Yes | [EventBuilder](connector.md#events-in-memory) | C++ producers and the viewer |

The native viewer accepts `--event-file` with `open`, `shot` and `bench`.
The default is `--event-format auto`. With the full UI on either platform,
open a local file or right-click a project event file. Events work without a
detector. The ODD sensor demo uses the bundled DD4hep catalog.
External events can bind to a [detector catalog](event-catalog.md) stored
in the annotated NHB.

The [JSON parser](../src/event/event_json.cpp) builds one intermediate event
at a time, with bounded lookahead during format detection.
[EventSource](../src/viewer/event_source.hpp) retains all decoded events
for JSON. Indexed sources keep the index and decode on demand. Only the
selected event has GPU batches. See the [storage study](event-data-and-outlines.md#calorimeter-storage-experiment)
for measurements and the original format experiments.

## 1. Opening events

**View > Events > Open events…** reads a transient overlay, including
on a locked detector. The file stays local and out of the saved project
and shared URL. **Unload** detaches it. Project entries use the existing
context menu and `ProjectFs`. Generic file drops keep their usual behavior.
Layout, recent files and a richer source browser can wait.

For [JiveXML](event-viewer.md#load-jivexml), the viewer recognizes an opening
`<` after an optional UTF-8 BOM and whitespace. Use `--event-format jivexml`
to select the reader explicitly. Publishing accepts JSON and NHE files.
Phoenix JSON preserves drift circles with a nodehammer extension.
[NHE1](event-record.md) stores their centers, radii and wire axes and marks
the feature as required so older readers report an unsupported record.

### Detect the JSON format from structure

Use the same probe in the CLI, native UI and WASM. Both JSON readers expect
an object keyed by event name. Look **inside** each event, independent of the
spelling of that key or the order of its members. Check for an EDM4hep
envelope before interpreting its name as a Phoenix group.

| Evidence inside an event | Interpretation |
| --- | --- |
| A collection object with integer `collID`, nonempty string `collType` and array `collection` | EDM4hep, even if the collection is called `Tracks` or is empty |
| A recognized Phoenix group such as `Tracks`, `Hits` or `CaloCells` containing named row arrays | Phoenix, including named empty arrays |
| `PlanarCaloCells` containing named objects with `plane` and `cells` arrays | Phoenix planar cells |
| Only metadata, an empty event or an unrecognized object | Insufficient evidence. Continue to the next event if available |

Reuse the [EDM4hep envelope rules](../src/event/edm4hep_json.cpp) and
[Phoenix group definitions](../src/event/phoenix_json.cpp). Version fields
can help, but producers can omit them. Trying the Phoenix reader first can
silently turn EDM4hep collections into arbitrary event attributes.

- An explicit format from the caller selects the decoder. Both
  `--event-format phoenix` and `--event-format edm4hep` override `auto`.
- Inspect the event tree before the decoder consumes it. Reuse the existing
  parse. Buffer up to 32 inconclusive events with a 1 MiB budget for
  nodes, keys and strings. Validate the selected
  format throughout the file. Report conflicting signatures with the event
  key. Never retry malformed data through a more permissive reader.
- For inconclusive input opened as events, offer the existing format choices
  or a CLI diagnostic naming the overrides. Reject a mixed-format file.
- Treat units separately. EDM4hep JSON uses mm, GeV and ns. Phoenix defaults
  to those units here, but MeV input needs an explicit conversion. A value
  of 1000 alone cannot tell us which unit the producer meant. Detector world
  scale is a separate conversion, e.g. 0.1 world units per mm for ODD.

## 2. One event session

| Lifetime | Owner | State |
| --- | --- | --- |
| Detector revision | Existing project and build pipeline | Geometry, configuration, placement lookup and resident meshes |
| Attached source | Event session | Capabilities, current and pending event, navigation, diagnostics and bounded cache |
| One event | Immutable `EventScene` | Source rows, units, identifiers, associations and optional detector references |
| User's view | Viewer | Camera, cuts, collection styles, selection and GPU resources |

[EventSession](../src/viewer/event_session.hpp) adapts JSON maps, indexed
recordings and one outstanding [live step](../src/viewer/event_step.hpp).
A file's **Previous** seeks in source order. A debugger's **Next** releases
a producer. Indexed sources support bounded ranges.
Replaying a cached event must never advance or rewind that producer.

Keep the displayed event until its replacement has decoded, validated and
uploaded successfully. Request IDs invalidate late file reads after a seek
or detach. Live commands retain the exact step handle. Native HTTP workers
decode and prepare events before the viewer thread installs GPU resources.
For large NHE file and HTTP reads, a [browser worker](#5-static-hosting-and-wasm)
checks and decompresses the record before the viewer builds the event scene.
On failure, identify the requested event and keep the previous one usable.

Preserve the camera, detector cut and styles keyed by collection kind and
name. Frame the first event if it is the only content. Make later reframing
explicit. Clear row selections and old outline contributors on replacement,
refresh the depth bounds and restart progressive AA. Changing events must
leave detector tessellation untouched. Resolve element keys only against a
[matching geometry and alignment](event-data-and-outlines.md#resolving-identifiers).
World-space objects can still draw when their frame is compatible.

### How geometry and event work run together

The viewer runs geometry builds and event reads independently. For example,
while a detector is being cut, a user can jump from event 10 to 11 to 20.
If 10 is still decoding, 20 replaces 11 in the queue. The viewer discards
the result for 10 and keeps showing the previous event until 20 is ready.
The geometry build keeps its progress and its copy of the uncut detector.

The [event loader](../src/viewer/event_load_job.hpp) resolves the source and
selected event the same way on both platforms. The
[browser implementation](../src/viewer/event_load_job_web.cpp) reads local
bytes during the picker callback. A project recording retains the archive
member for later seeks. A result can arrive before graphics initialization,
in which case the viewer delays the GPU upload until the device is ready.

On native platforms, [SceneBuildJob](../src/viewer/scene_build_job_native.cpp)
and [EventLoadJob](../src/viewer/event_load_job_native.cpp) each own a
[NativeJob](../src/viewer/native_job.hpp). Each active job has a thread
and a future. The geometry thread drives the existing build pipeline and
publishes progress counters. The event thread reads a path, owned project
bytes or an indexed recording and prepares the display instances. The
viewer polls both jobs each frame. At startup, it waits for an explicit
`--event-file` before opening the window so invalid selections produce a
CLI diagnostic and a nonzero exit code.

If a detector revision, projection or unit setting changes while a native
event is loading, the viewer checks the effective settings against the
decoded event. It can prepare the same rows again on the worker without
reading the file twice. The viewer thread applies the latest collection
styles, uploads the buffers and then replaces the displayed event.

In the browser, [the viewer shell](../web/index.html) creates independent
workers from the same script and WASM module. The geometry worker retains
the pristine scene for later cuts. The [event worker](#5-static-hosting-and-wasm)
starts on demand. If one worker fails, the other can keep running.
Compact devices default to a single WASM heap to conserve memory.
Use `?compute=worker` to opt in there or `?compute=main` to exercise
both fallbacks on any device. Geometry then advances within
a per-frame time budget and event records decode in the viewer.

## 3. Stepping through a running job

A producer can use an HTTP client directly or the
[C++ example helper](../examples/event_display/event_client.hpp) with
the connector. Call this loop on the producer thread.

```cpp
for (const auto &input : events) {
    auto scene = makeEventScene(input);
    if (display.showAndWait(scene) == nodehammer::example::Action::Stop) {
        break;
    }
}
display.finish();
```

A session has one controlling viewer and at most one outstanding step.
Identify a step by session and sequence number. The same run and event
may appear several times as reconstruction progresses.

1. The producer submits one complete event. The server validates the
   envelope, accepts the step and holds the response open. A second,
   different submission gets a busy response. A retry of the same step
   must not display it twice or consume a second action.
2. The viewer receives the record, prepares it and reports **presented**
   after the first frame showing that step. This works without a detector
   and does not wait for all progressive AA samples. An inspection-only
   event can be ready once its rows are available in the inspector.
3. Enable **Next** for the presented step. Selection, camera movement,
   filtering and redrawing leave the producer blocked. **Next** completes
   exactly that request. Ignore stale or duplicate actions. Show a waiting
   state until the producer supplies another event or ends the session.
4. **Stop** works even during loading. Closing the controlling viewer or
   cancelling the session releases the wait. Bound connection loss with a
   timeout so a lost tab cannot strand a job. Report decode, display and
   transport errors to the producer distinctly from a user choosing Next.

The viewer thread never waits for the producer. Keep capacity on the server
for the viewer's requests while a producer request is held. When a producer
can run on the viewer thread, expose asynchronous completion instead of
blocking that thread.

**Monitoring is opt-in.** The [monitor endpoint](#monitoring-protocol) uses
a separate acceptance policy. Pausing pins the displayed event. It never
converts or supersedes an outstanding blocking step.

## 4. NHE records and indexed files

Optimize for three operations together. Send one event, seek directly to
one event in a recording, or read a contiguous run of events. A publisher
should be able to serve a recording as a single file. No JSON splitting
or external event index is required.

The experimental [record](event-record.md) and [recording](event-recording.md)
references give the byte layout, limits and recovery rules.

```text
Live message       [record B]

Recorded file      [record A][record B][record C] ... [index][fixed footer]
                             ^         ^
                             offset    offset + stored size

Record             [framing and lengths][one raw or zstd-compressed event]
```

- **Record.** The NHE1 header identifies compression and payload format
  separately and gives the stored and decoded sizes. Each
  [event FlatBuffer](../schemas/event.fbs) stands alone, including its key
  and optional detector revision. The schema preserves exact IDs, source
  row order, missing values, track states and links. Calorimeter cells use
  dense or sparse columns.
  A producer can send this record unchanged or append it to a recording.
- **Compression.** Give each compressed event its own [zstd frame](https://www.rfc-editor.org/rfc/rfc8878.html#section-3).
  Avoid dependencies on earlier events or an outer compression pass over
  the recording. Keep offsets in stored bytes. The detector and its catalog
  remain separate resources.
- **Index.** Record source ordinal, event key, optional run and event
  numbers, 64-bit byte offset and stored record length. Ordinal preserves
  order and distinguishes repeated keys. A key lookup with multiple matches
  needs an ordinal. Keep large numeric IDs exact across the JS boundary.
- **Finalization.** Append an index and a fixed-size footer locating it
  when closing a recording. A streaming reader can consume complete
  length-delimited records immediately. A recovery tool can scan an
  interrupted recording, report an incomplete tail and rebuild its index.
- **Bounds.** Check versions, offsets, lengths, overflow, decoded size
  limits and payload structure before publishing an event. A corrupt
  record must not replace the current event. Bound memory for transfers
  and caching, including prefetched neighbors.

For example, to read records 40 through 49 inclusive, request the half-open
span `[offset[40], offset[49] + length[49])`. Fetch that span once if it
fits the byte budget, then decode records as needed. For a live debugging
step, send the same record bytes directly, with no footer or index lookup.

## 5. Static hosting and WASM

The [web startup manifest](../web/index.html) can name an event source.
A publication with detector geometry can use the following defaults.

```json
{
  "archive": "detector.nhproj",
  "lock": true,
  "events": {
    "source": "run-330000.nhe",
    "initialEvent": "8504001/330000"
  }
}
```

Keep a large recording beside the archive so it can be fetched independently.
Allow the source to name a small Phoenix or EDM4hep JSON file directly too.
A separate `events/index.json` catalog of individual files remains a proposal.
Those files could keep their original format. Prefer the internal NHE index for new
recordings. A shared `?event=8504001%2F330000` link can override the default
within the published source without changing the detector or camera.
For repeated keys, use `initialIndex` in place of `initialEvent` and
`?eventIndex=N` in the URL. Indices start at zero. Optional `format` and
`energyScale` apply to JSON. `worldScale` overrides detector units.
Publication checks the selected key or ordinal before writing the manifest.

Use the same offset-based reader for local file seeks, slices of a browser
file and [HTTP byte ranges](https://www.rfc-editor.org/rfc/rfc9110.html#section-14).
For an indexed recording, fetch the fixed footer with a suffix range, read
the index, then request the selected record with an inclusive last byte of
`offset + length - 1`. Cache the index for that dataset revision. Use an
immutable URL or a strong validator to prevent mixing revisions. Serve the
stored representation without additional HTTP compression.

Verify `206` and `Content-Range` before using a slice. If the host ignores
the range and responds with `200`, allow a bounded full download for small
files up to 64 MiB. Larger recordings require ranges. The browser
accepts offsets exactly representable in JavaScript, up to 2⁵³ − 1.
By default it fetches one event. An [optional read window](event-viewer.md#open-or-publish-a-recording)
combines consecutive requests and bounds retained stored bytes. Measure
index size and startup time before adding paged indexes. Static browsing needs no running experiment or session server.

For local, published and live NHE records, the browser starts a separate instance of
[the compute worker](../src/web/compute_worker.js) when the selected record
or its declared payload is at least 1 MiB. Only the selected record crosses
the boundary. The worker checks the index length and checksum when present,
checks the record header and payload checksum, decompresses zstd and verifies
the NHF2 FlatBuffer. It transfers the resulting bytes back to the viewer.
No shared memory or special isolation headers are needed.

The viewer expands the rows in its own WASM heap, enforces allocation and
semantic checks and checks indexed events against the pending entry before
upload. File navigation and live delivery share one event worker, independent
of geometry builds. Each can queue one request behind the active decode.
A new seek cancels the previous seek. A late live result is discarded if
the viewer has stopped, disconnected or switched to a different delivery,
including a retry of the same sequence.

A live session keeps the worker warm after its first large record. Outside
that session, 30 seconds of inactivity releases the worker heap. If a
worker is unavailable or fails, the viewer decodes the retained record
locally. A corrupt record fails the step and leaves the displayed event
intact. Small records, text files and archive members still decode on the
viewer thread.

## 6. Native, web and embedded control

The viewer drains the [typed mailbox](../src/viewer/viewer_connection.hpp)
before its idle checks. Camera messages and event commands share this
mailbox. Raw event bytes stay outside the camera JSON protocol.

| Mode | Transfer and control |
| --- | --- |
| Interactive application | Local files and project entries feed the session. Use `ProjectFs` for project entries. |
| Published WASM | Manifest selection, on-demand requests and local overlays share the session. |
| Native debugger | An opt-in local listener submits immutable handles to the running viewer through the mailbox. |
| WASM debugger | `viewer serve --live-events` enables the session endpoints. The browser renders locally. A remote job can use loopback and SSH forwarding. |
| Embedded surface | The [embed bridge](viewer-embed.md) controls the camera. Event control would need a channel bound to the intended parent and origin. |

### Blocking producer protocol

The [native listener](../src/web/event_server.cpp) and
[local web server](../src/web/static_server.cpp) expose the same
[producer routes](../src/web/event_routes.cpp) on loopback when enabled.
Both accept local processes. Browser requests to the producer routes are
rejected. Start with the [standard-library Python producer](../examples/event_display/producer.py).

Send `POST /event` with `Content-Type: application/json` and a single
event map such as `{"run/42":{"Hits":{"Tracker":[[1,2,3]]}}}`.
Alternatively send one [record](event-record.md) with
`Content-Type: application/x-nhe` and `X-NH-Format: nhe`. The 32 MiB
submission limit includes any record framing. Use mm, GeV and ns.

| Header | Value |
| --- | --- |
| `X-NH-Session` | Fresh job ID of 1–64 ASCII letters, digits, underscores or hyphens |
| `X-NH-Sequence` | Strictly increasing positive unsigned 64-bit decimal step number |
| `X-NH-Format` | `phoenix`, `edm4hep` or `nhe` |

The request blocks until the viewer returns HTTP 200 with
`{"action":"next"}` or `{"action":"stop"}`. After the final Next,
send `POST /end` with the session and last sequence to release the viewer
for another job. This returns 204. Stop already releases the session.
If the viewer stops a job between requests, the last Next reply stays
unchanged. A later sequence from that producer receives Stop immediately.

Only one job can be active. A retry of the latest completed step can
recover its reply. A pending duplicate, stale sequence or competing job
receives 409. Correct a rejected payload (422) and resubmit the same
sequence. Cancellation returns 503. A transport failure leaves the outcome
unknown, so never interpret it as Next.

### Monitoring protocol

`POST /publish` uses the same headers and per-event size limit. A 202
response acknowledges admission. It makes no promise of presentation.
One worker processes a single event and retains at most one newer sample.
An arriving sample replaces the queued one. Retrying the latest sequence
does not enqueue it twice. A decode error leaves the previous frame visible
and allows the next sample to proceed. Use a new session to change modes.

The controlling viewer acknowledges each frame and automatically advances
unless paused. After **Stop**, a subsequent publication receives HTTP 200
with `{"action":"stop"}`. Send `POST /end` with the last sequence when
finished. It returns 204 once released or 202 during a final drain. The
drain lasts at most ten seconds and a fresh job can take over immediately.
After three minutes without new samples another job may reclaim an idle
monitor. These timeouts never advance a blocking request.

### Browser control

The standalone local tab uses a unique `X-NH-Viewer` ID. Each step
response includes the producer headers and an opaque `X-NH-Request`
attempt ID. Echo all three identifiers (session, sequence and attempt)
on step actions so a delayed acknowledgement cannot release a replacement.
Keep decimal numbers as strings in JavaScript.

| Request | Purpose |
| --- | --- |
| `GET /wait-event` | Long poll for up to five seconds. Return pending bytes directly or 204 when idle. `X-NH-Monitor: 1` indicates monitoring. `X-NH-Ended` identifies a finished job. |
| `POST /presented` | Acknowledge the displayed step, or report a failure with `X-NH-Action: failed`. |
| `POST /advance` | Send `X-NH-Action` with `next`, `stop` or `cancelled`. Between events, send `stop-after-next` for the last acknowledged step. |
| `POST /heartbeat` | Renew the three-minute lease after the first tab attaches. |
| `POST /disconnect` | Release the controller and cancel a pending step. |

Losing the controller for three minutes cancels a pending submission. A
second tab receives 409 with `X-NH-Controlled: 1` and retries until control
is free. The server keeps retired job and tab IDs for the lifetime of the
listener to prevent delayed requests from reclaiming a session.

Native delivery uses the mailbox directly. Both viewers acknowledge
event presentation independently of detector upload. The existing
`ScenePresented` notification requires a detector and would block an
event-only display.

## 7. Experiment integration and earlier design

The [Geant4 producer](framework-events.md) transports muons through four
silicon planes, writes hit-to-particle and track-to-hit links, and uses
the same encoded record for blocking delivery and replay.

The [original study](https://github.com/paulgessinger/nodehammer/blob/640e0e87f7c21cad125537ab8ae25f9ab0088bff/docs/event-display-design.md)
motivated the blocking handoff and deployment on a headless host. Its
section 7 explored single-header conversion. The current [C++20 connector](connector.md)
provides the typed construction path. Keep framework-dependent conversion
where the experiment's libraries, plugins and alignment conditions are
available. Send or publish the resulting NHB once per geometry revision.
Reuse the existing [selection rules](predicate-expressions.md) and build
pipeline for the detector.

A compatible in-process producer can pass an immutable handle. Across
processes, use serialized data. Phoenix is useful for interoperability,
but cannot express all detector keys, track states or associations. Use the
native record for lossless replay of supported shapes. Direct EDM4hep ROOT
input, TrackML CSV and CMS archives remain deferred.

## Implementation and acceptance checks

1. **Session and opening.** Adapt the current event vector and share format
   detection. Cover empty first events, an EDM4hep collection named
   `Tracks`, planar cells, mixed formats, malformed records, explicit
   overrides and MeV conversion. Exercise event-only loading, late results
   and a transient overlay on a locked detector.
2. **Debug loop.** Use a mock producer and both viewers. Start with an
   existing JSON fixture. Present a step, inspect it, advance exactly once,
   then stop during the next load. Exercise disconnect, retry, stale actions
   and repeated event keys. No monitoring UI is needed for this milestone.
3. **Record and replay.** Prototype the NHE record alongside the debug loop.
   Compare a pushed event with a seek to its recorded bytes, including IDs
   above 2⁵³, links, signed energies and sensor references. Check truncated
   files, corrupt indexes and offsets beyond 4 GiB.
4. **Publish and seek.** Test first, middle, last and consecutive events
   through the static server and in WASM. Verify bytes transferred, bounded
   memory, no stale selections and no detector rebuilds. Measure the
   [AllCalo case](event-data-and-outlines.md#rendering-stress-test-with-atlas-allcalo)
   before fixing the on-disk layout or adding a monitoring mode.
