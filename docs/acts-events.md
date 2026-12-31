# Inspect ACTS reconstruction

The [optional writer](../examples/event_display/acts/writer.hpp) attaches to
one ACTS Examples sequencer. It reads a named track collection and optional
measurements from the event store. It can write an [indexed NHE recording](event-recording.md),
pause at each event in the [live viewer](event-viewer.md#step-through-a-running-job),
or do both with the same record bytes.

## Build and test

This example was tested with ACTS revision `0434a61eae`, C++23, CMake 3.25+
and the default native nodehammer build. Activate the dependencies for that
ACTS checkout, including Python, pybind11 and nlohmann JSON. Start from the
nodehammer repository root. Use your normal ACTS build environment or wrapper
for the ACTS commands. The example uses an out-of-tree build and leaves the
ACTS source unchanged.

```bash
just build
acts="$HOME/dev/acts"
nh="$PWD/build/RelWithDebInfo"
demo="$PWD/examples/event_display/acts"
out="$PWD/build/acts"
cmake -S "$acts" -B "$out" -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DACTS_BUILD_EXAMPLES=ON -DACTS_BUILD_PYTHON_BINDINGS=ON \
  -DACTS_BUILD_PLUGIN_JSON=ON -DACTS_USE_SYSTEM_PYBIND11=ON \
  -DACTS_USE_SYSTEM_NLOHMANN_JSON=ON \
  -DCMAKE_PROJECT_Acts_INCLUDE="$demo/include.cmake" \
  -DNODEHAMMER_BUILD_DIR="$nh" -DNODEHAMMER_ACTS_CLI="$nh/nodehammer"
cmake --build "$out" --target nodehammer_acts_examples
ctest --test-dir "$out" -R '^acts_' --output-on-failure
source "$out/this_acts.sh"
```

[The CMake hook](../examples/event_display/acts/include.cmake) adds targets
after ACTS defines the Examples framework. It keeps ACTS out of the viewer,
connector and regular nodehammer builds. For a C++-only build, leave off
`ACTS_BUILD_PYTHON_BINDINGS` and build the same target. The three-event
fixture and its replay check use real ACTS containers with deterministic
inputs. If a Python interpreter is available, a loopback test also checks
Next, Stop, a rejected event and a lost connection.

With Python bindings and the JSON plugin, the tests also run the
[reconstruction example](../examples/event_display/acts/ckf.py) and read the
file backwards. Setting `NODEHAMMER_ACTS_CLI` includes the matching detector
in that check. Use the same Python interpreter and ACTS build for both
modules. Mixing build trees can break pybind11 type registration.

## Reconstruct and replay

Run a six-muon particle gun with seed 407, Fatras in a 2 T field, digitization,
triplet seeding and the combinatorial Kalman filter (CKF). The default is
three events on the GenericDetector. Output paths are overwritten.

```bash
python3 "$demo/ckf.py" --acts "$acts" --recording "$out/run.nhe" \
  --detector "$out/sensors.nhb" --cli "$nh/nodehammer"
"$nh/nodehammer" viewer -i "$out/sensors.nhb" \
  -c "$demo/../framework/tracker.toml" open --event-file "$out/run.nhe"
```

Use `--stage ambi` to inspect candidates after greedy ambiguity resolution.
The script chooses `ckf_tracks` or `ambi_tracks` explicitly. A later algorithm
can change what the `tracks` alias means. Omit `--detector` and `--cli` for
event-only use. In that case run `viewer open --event-file "$out/run.nhe"`.

For the Open Data Detector, enable `ACTS_BUILD_ODD`, `ACTS_BUILD_PLUGIN_ROOT`,
`ACTS_BUILD_PLUGIN_DD4HEP` and `ACTS_BUILD_EXAMPLES_DD4HEP` in a separate
ACTS build with ROOT and DD4hep. Also build `Components_OpenDataDetector`.
Activate that build's `this_acts.sh` and pass `--geometry odd` to the script.
The example loads the tracker and the ODD material map. It requires the
actual ROOT file from Git LFS. Check that the ODD factory and DD4hep plugin
directories are on the library search path and `DD4HEP_LIBRARY_PATH`. On
macOS both directories must also be on the Python process's
`DYLD_LIBRARY_PATH` for plugin loading.

To reuse the full bundled ODD instead of exporting a separate plane detector,
supply the exact annotated file as input from the nodehammer repository root.

```bash
python3 "$demo/ckf.py" --acts "$acts" --geometry odd \
  --detector-source odd.nhb.zst --recording "$out/odd.nhe"
"$nh/nodehammer" viewer -i odd.nhb.zst -c fixtures/configs/odd.toml open \
  --event-file "$out/odd.nhe"
```

The adapter resolves each sensitive ACTS surface through its backing DD4hep
element once, checks the readout and volume ID against the NHB, then writes
those keys and the file's revision. The ACTS geometry ID remains an attribute.
Use the same detector and alignment for both inputs. Key membership alone
cannot verify alignment. The input option excludes `--detector`, which writes
a new sensor-only geometry.

## Step through a live job

After the first offline run, start a viewer with its detector.

```bash
"$nh/nodehammer" viewer -i "$out/sensors.nhb" \
  -c "$demo/../framework/tracker.toml" open --event-port 8080
```

For the browser replace `open --event-port 8080` with
`serve --live-events --port 8080`. Add
`--web-assets build/emscripten/RelWithDebInfo` for a local WASM build.
In the ACTS terminal, use the same geometry settings as for replay.

```bash
python3 "$demo/ckf.py" --acts "$acts" --port 8080 --recording "$out/live.nhe" \
  --detector "$out/live.nhb" --cli "$nh/nodehammer"
```

1. In **View > Events**, set [**X-ray**](event-viewer.md#see-events-through-the-detector)
   to **Selected** and enable **Sensor outlines**. Expand **ckf** and select
   a candidate to see its track, linked hits and sensor outlines through the detector.
2. Use the arrows or Ctrl-click **State** to go to a zero-based state index.
   **Inspect linked hit** selects the measurement and its individual sensor.
   A strip can have one measured coordinate and no global point.
3. **Next** releases one event after it is presented. **Stop** detaches the
   viewer. ACTS finishes reconstruction and records the remaining events.
   An unavailable viewer or a rejected upload logs a warning and detaches.
   To interrupt a blocked Python job, press **Stop** in the viewer first.
4. After the run, compare the live recording with an offline run using the
   same inputs, or seek directly to the last event. An interrupted job can
   leave complete records without an index. See [recovery](events-cli.md#recover-an-interrupted-run).

## Attach to an existing job

Use a serial sequencer with `numThreads=1`. Register the writer after the
algorithm that produces the tracks and before `run()`. A recording path,
a loopback port or both are required. The C++ equivalent is
[`EventWriter::attach`](../examples/event_display/acts/fixture.cpp).

```python
import nodehammer_acts as nh

with nh.addEventWriter(
    sequence,
    inputTracks="ckf_tracks",
    inputMeasurements="measurements",
    stage="ckf",
    recording="debug.nhe",
    port=8080,
):
    sequence.run()
```

The context manager releases the viewer if reconstruction throws between
events and ACTS skips finalization. In C++, keep the handle returned by
`attach` and call `closeViewer()` on that exception path. If the process
dies, press **Stop** before running the next job.

Use the full `MeasurementContainer` indexed by the track source links.
Omit `inputMeasurements` if it is unavailable. The [converter](../examples/event_display/acts/convert.cpp)
keeps the original source index and exact 64-bit geometry ID. It snapshots
states in track order with measurement, hole, outlier and material flags.
The first finite smoothed, filtered or predicted estimate is transformed
with the event's reconstruction geometry context. Positions are in mm,
momenta in GeV/c and times in ns. Perigee offsets refer to the track's
own perigee surface. The writer stores the original estimates and links.
The [viewer](event-viewer.md#hits-and-tracks) uses fitted states at accepted
measurements for both curves and markers. Choose **Include all track states**
to see passive material crossings, holes, outliers and reference markers.
The inspector keeps every state at its original index.
The fallback magnetic field has no effect on a curve between fitted states.

The [sensor exporter](../examples/event_display/acts/geometry.cpp) uses
nominal sensitive planes with positive thickness and a silicon display
material. It preserves their dimensions, orientation and IDs. It omits
passive material, services and event-dependent alignment. The CLI converts
temporary semantic JSON to NHB once per run. Only geometry passes through
JSON. The writer attaches the [detector revision](event-catalog.md) and
binds sensors by ACTS geometry ID. For other detectors, use event-only
mode until the matching placement map is available.

The [example connector](../examples/event_display/acts/python.cpp) supplies
the [ID layout](event-catalog.md#describing-element-ids) for the ACTS readout
as `extra:8,sensitive:20,approach:8,layer:12,boundary:8,volume:8`.
For instance, selecting sensor `2089670364539128576` in **Geometry** shows
volume 29, layer 2 and sensitive element 1035. Older detectors still show
the raw ID. To add field labels to an existing run, regenerate the detector
and recording together so their revisions match.

## Interpret material disc states

The writer copies `pathLengthMm` from the CKF propagation. Smoothing updates
the estimated positions and preserves that path length. A chord between two
smoothed positions can therefore exceed the difference in path length.
Treat a large excess as a reason to inspect the fit. **Include all track
states** shows where the estimates land, including passive discs.

In a four-event ODD run with ACTS `0434a61eae` (the CKF example with
48 muons per event and seed 407), 400 of 5,119 adjacent pairs on 86 of 201
candidates exceeded the propagation increment by more than 10 mm. Every
pair included a material disc. The same check on ACTS's filtered and
predicted positions found zero such pairs in either set.

We checked all 5,320 positions and path lengths directly against ACTS before
conversion. For the 341 disc states we transformed the local polar coordinates
as `(r cos(phi), r sin(phi), 0)` from the disc frame to global coordinates,
with `phi` in radians.
Every position and path length matched the replay exactly. For example, on
event 0, candidate 0, state 23 (zero-based), the filtered and smoothed
azimuths were −3.119935 and −2.998809 rad at about 899 mm radius. The
109 mm displacement was already present in the ACTS estimates.

In that ACTS revision, `CombinatorialKalmanFilter::Actor::filter` transports
the covariance and Jacobian to a curvilinear frame on material-only surfaces.
The single-stepper path then stores the parameters in the physical surface
frame. Both local curvilinear coordinates are lengths. On a disc,
`GainMatrixSmoother` therefore adds a length correction to an azimuth.

As a diagnostic, we rebuilt the ACTS track finder separately, changing only
material discs to use `transportToBound` instead of `transportToCurvilinear`.
All state and geometry IDs stayed in the same order. The largest chord
excess fell from 1,366 mm to 1.25 mm. Rebuilding with the original code
reproduced the 400 flagged pairs and the same recording bytes. The
nodehammer writer continues to preserve the estimates ACTS supplies.

The [fixture](../examples/event_display/acts/fixture.cpp) supplies distinct
filtered and smoothed azimuths on a translated material disc. Run
`ctest --test-dir "$out" -R '^acts_(record|replay)$' --output-on-failure`
to verify that the [replay check](../examples/event_display/acts/check_recording.cpp)
gets the original smoothed point and propagation length together.
