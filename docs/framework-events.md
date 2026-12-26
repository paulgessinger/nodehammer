# Step through a Geant4 run

The [Geant4 example](../examples/event_display/framework/producer.cpp) sends
one simulated event at a time to the [viewer](event-viewer.md#step-through-a-running-job).
It also writes the same event bytes to an indexed recording. You can run
the simulation offline first.

## Build and check the producer

Use a C++20 compiler and Geant4 11 with GDML support and its physics data
installed. Set up the Geant4 environment for your installation. From a
configured native nodehammer tree, run

```bash
cmake --build --preset conan-relwithdebinfo --target nodehammer_connector
cmake -S examples/event_display/framework -B build/geant4-demo -G Ninja \
  -DCMAKE_BUILD_TYPE=RelWithDebInfo \
  -DNODEHAMMER_BUILD_DIR="$PWD/build/RelWithDebInfo"
cmake --build build/geant4-demo
ctest --test-dir build/geant4-demo --output-on-failure
```

With an [installed SDK](connector.md#installed-sdk-components), omit
`NODEHAMMER_BUILD_DIR` and make the `nodehammer`, `httplib` and
`nlohmann_json` CMake packages discoverable. Geant4 stays a dependency of
this example. The nodehammer connector needs no transport toolkit.

The test transports three muons, checks that each crossed four distinct
sensors, writes `build/geant4-demo/smoke.nhe`, then seeks to each event.
It checks the event key, detector revision and re-encoded bytes.
To repeat the run or inspect its index, use

```bash
build/geant4-demo/nodehammer_geant4 run.nhe
nodehammer events list -i run.nhe
nodehammer viewer open --event-file run.nhe --event-index 1
```

The producer truncates the named file at the start of each run.
Use a fresh filename for any recording you want to keep.

## Include the detector

For sensor outlines, pass a GDML-capable nodehammer executable to the
example build. To enable the importer in an existing native build, run
`cmake --preset conan-relwithdebinfo -DNODEHAMMER_WITH_GEANT4=ON`
and `just build-nodehammer`. Then reconfigure the example and rerun its test.

```bash
cmake -S examples/event_display/framework -B build/geant4-demo \
  -DNODEHAMMER_GEANT4_CLI="$PWD/build/RelWithDebInfo/nodehammer"
cmake --build build/geant4-demo
ctest --test-dir build/geant4-demo --output-on-failure
```

Transport and conversion share [tracker.gdml](../examples/event_display/framework/tracker.gdml).
The build converts it to `bare.nhb`, then adds a
[detector catalog](event-catalog.md) to create `tracker.nhb`.
The four silicon planes are direct leaf daughters of the world. Their
Geant4 copy numbers 101 through 104 are IDs in the `Silicon` readout.
Their source ordinals 1 through 4 follow GDML daughter order. The
converted geometry uses cm, or 0.1 world units per mm. The example
records the annotated detector's revision in every event. Rebuild and
regenerate the events together after changing the geometry.

## Inspect a live job

Start the viewer in one terminal. The supplied configuration hides the
vacuum envelope. For event-only use, omit `-i` and `-c`.

```bash
nodehammer viewer -i build/geant4-demo/tracker.nhb \
  -c build/geant4-demo/tracker.toml open --event-port 8080
```

For a browser, replace `open --event-port 8080` with
`serve --live-events --port 8080`. Add
`--web-assets build/emscripten/RelWithDebInfo` when using a local WASM build.
In a second terminal, start the producer with the same port.

```bash
build/geant4-demo/nodehammer_geant4 debug.nhe 8080
```

With the matching detector, **View > Events** automatically selects **cm**.
Select a `Silicon` hit or the `Transport` track to inspect the
linked planes. **Next** releases the event action to simulate one more
event. **Stop** ends the run after the displayed event. The recording
includes that event. If the run is interrupted before the index is
written, see [recording recovery](events-cli.md#recover-an-interrupted-run).

## Adapt the event action

The example uses a serial run manager, seed 407, electromagnetic physics,
a 1.5 T field along z and a 4 mm step limit in the envelope. Successive
events start a positive, negative and positive muon at 250, 350 and
450 MeV kinetic energy. The exact steps can vary across Geant4 releases.

1. `Steps` snapshots the primary's step endpoints before Geant4 reuses
   them. Each silicon step supplies a hit at its midpoint, the deposited
   energy and the physical placement's copy number. Secondary tracks are
   excluded.
2. `Primary::scene` converts positions to mm, momenta to GeV/c, energies to
   GeV and global times to ns. A vertex links to the sampled transport
   track. Its ordered states link to hits, which point back to the MC
   particle. The trajectory represents simulated transport without a fit.
3. `Events::EndOfEventAction` encodes one [NHE record](event-record.md),
   appends it to the recording and optionally calls
   [`showRecordAndWait`](../examples/event_display/event_client.hpp).
   Only the event boundary blocks. In a multithreaded application, hand
   completed scenes to one ordered producer per session.
