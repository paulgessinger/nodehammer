# Live event probe

This C++20 Connector SDK client generates three synthetic collisions by default.
Look for keys `42/1`, `42/2` and `42/3`. The two jets rotate each step. Each
event also has a primary vertex, 32 curved tracks, 256 linked tracker hits
with times and 98 calorimeter cells.

A native `just build` with tests builds `build/RelWithDebInfo/nodehammer_live_probe`.
When Python 3 is available, `just test` runs the protocol check below.
For a separate C++20 consumer build from the repository root, run

```sh
cmake -S examples/event_display/live_probe -B build/live-probe -G Ninja \
  -DCMAKE_BUILD_TYPE=RelWithDebInfo \
  -DNODEHAMMER_BUILD_DIR="$PWD/build/RelWithDebInfo"
cmake --build build/live-probe
```

For an installed SDK, omit `NODEHAMMER_BUILD_DIR` and make the `nodehammer`,
`httplib` and `nlohmann_json` packages discoverable by CMake.
On Windows, put the directory containing the Connector DLL on `PATH`
when running the standalone executable.

## Run interactively

Start one receiver. The web option needs a local wasm viewer build.

```sh
build/RelWithDebInfo/nodehammer viewer open --event-port 8080
# Or
build/RelWithDebInfo/nodehammer viewer serve --live-events --port 8080 \
  --web-assets build/emscripten/RelWithDebInfo
```

In another terminal, run the probe. Choose **Next** to release each event
or **Stop** to end early. Each step has a 120-second timeout.

```sh
build/live-probe/nodehammer_live_probe --port 8080 --record build/sample.nhe
```

The optional recording uses the exact NHE records sent, including the step
where you chose Stop. Pick a new filename. Omit `--port` to record offline.
Reopen with `nodehammer viewer open --event-file build/sample.nhe`.

To send an existing indexed recording, use the same receiver and replace the
synthetic source with `--input`. The client sends each stored record unchanged,
one at a time, using its ordinal even if event keys repeat.

```sh
build/live-probe/nodehammer_live_probe --port 8080 --input build/sample.nhe
```

To monitor instead, publish every 250 ms or use `--monitor-ms 0` for a burst.

```sh
build/live-probe/nodehammer_live_probe --port 8080 --events 30 --monitor-ms 250
```

The probe flushes one JSON line per status. `sequence` is one-based and
`elapsed_ms` is cumulative wall time including inspection. Each `sending` is
followed by `next`, `stop`, `accepted` or `error`. In monitoring mode `accepted`
means queued. The viewer can skip intermediate samples. The producer can
finish while the viewer drains the queue. After ten seconds even the last
sample can expire. Offline mode reports `recorded`. Success ends with
`finished` and failure exits nonzero.

## Check the live protocol

```sh
python3 examples/event_display/live_probe/check.py \
  build/live-probe/nodehammer_live_probe build/RelWithDebInfo/nodehammer \
  --web-assets build/emscripten/RelWithDebInfo
```

The check starts the actual loopback server on an ephemeral port. A Python
client takes the browser's place, so this tests delivery and control without
rendering. It checks blocking Next and Stop, replay, rejection, cancellation and a
burst that skips from sample 1 to 12. It compares received records
byte-for-byte with their entries in the indexed recording. It also checks
that a corrupt second record releases the monitoring session.
