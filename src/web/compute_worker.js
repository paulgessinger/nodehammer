// compute_worker.js — Web Worker host for the headless nodehammer compute module.
//
// Runs geometry builds or NHE record decoding off the main thread. The viewer (main
// thread) posts build requests; this worker owns a *separate* wasm instance
// (nodehammer-compute.js, its own heap) and replies with NHR8 render bytes.
// Nothing is shared: scene bytes come in copied, render bytes go back
// transferred. No SharedArrayBuffer → no COOP/COEP headers required.
//
// Must be created as a classic worker (`new Worker('compute_worker.js')`) so
// importScripts is available.
//
// Protocol (main -> worker):
//   { nh:'build', epoch, sceneBytes?:ArrayBuffer, configToml?:string,
//     wedge?:{ startDeg, endDeg, margin } }
//   sceneBytes/configToml may be omitted when `epoch` matches the last scene
//   already shipped to the wasm cache (e.g. re-aiming the wedge).
//   { nh:'event', request, buffer:ArrayBuffer, indexedLength, checksum }
//   indexedLength is zero for a standalone record.
//
// Protocol (worker -> main):
//   { nh:'progress', phase, processed, total }   (emitted from wasm via EM_JS)
//   { nh:'error', message, fatal?:true }          (fatal requests main-thread replay)
//   { nh:'result', epoch, buffer:ArrayBuffer }    (NHR8 render bytes, transferred)
//   { nh:'event', request, buffer:ArrayBuffer }   (verified NHF2, transferred)
//   { nh:'event-error', request, message }        (invalid record)

// An Emscripten abort can also reject the module promise or throw in ccall.
// Report it once, even if a build was already waiting for the module.
let failed = false;
function fatal(message) {
    if (!failed) {
        failed = true;
        self.postMessage({ nh: 'error', message, fatal: true });
    }
}

// Start loading in parallel with the app's scene fetch.
async function loadModule() {
    try {
        importScripts('nodehammer-compute.js');
        return await NodehammerCompute({
            onAbort: reason => fatal('compute: module aborted: ' + reason),
        });
    } catch (err) {
        fatal('compute: module load failed: ' + err);
    }
}
const modulePromise = loadModule();

self.onmessageerror = () => fatal('compute: could not read worker request');

// Epoch whose scene bytes are already resident in the wasm cache. Lets re-aim
// requests skip re-sending (and re-deserializing) the scene.
let loadedEpoch = -1;

self.onmessage = async function (e) {
    const msg = e.data || {};
    if (msg.nh !== 'build' && msg.nh !== 'event') {
        return;
    }

    const mod = await modulePromise;
    if (failed) {
        return;
    }
    // Exceptions in an async listener reject its promise and do not reach
    // Worker.onerror. Without a reply the viewer would keep polling forever.
    try {
        if (msg.nh === 'event') {
            decodeEvent(mod, msg);
        } else {
            build(mod, msg);
        }
    } catch (err) {
        fatal('compute: worker ' + msg.nh + ' failed: ' + err);
    }
};

function allocate(mod, size) {
    const ptr = mod._malloc(size);
    if (!ptr) {
        throw new Error('out of memory staging worker inputs');
    }
    return ptr;
}

function decodeEvent(mod, msg) {
    const record = new Uint8Array(msg.buffer);
    const ptr = allocate(mod, record.length);
    try {
        mod.HEAPU8.set(record, ptr);
        mod._nh_compute_event(msg.request, ptr, record.length, msg.indexedLength, msg.checksum);
    } finally {
        mod._free(ptr);
    }
}

function build(mod, msg) {
    const epoch = msg.epoch >>> 0;
    const wedge = msg.wedge || null;

    // Stage scene bytes into the wasm heap only when this epoch isn't cached.
    let scenePtr = 0;
    let sceneLen = 0;
    const sendBytes = !!msg.sceneBytes && epoch !== loadedEpoch;
    if (sendBytes) {
        const bytes = new Uint8Array(msg.sceneBytes);
        sceneLen = bytes.length;
        scenePtr = allocate(mod, sceneLen);
        mod.HEAPU8.set(bytes, scenePtr);
    }

    const lenPtr = allocate(mod, 4);
    let configPtr = 0;
    let dataPtr = 0;
    try {
        if (sendBytes) {
            // ccall's "string" conversion uses the fixed-size WASM stack.
            // Flattened detector selections can be much larger than that stack;
            // stage UTF-8 on the growable heap, just like the scene bytes.
            const config = new TextEncoder().encode(msg.configToml || '');
            configPtr = allocate(mod, config.length + 1);
            mod.HEAPU8.set(config, configPtr);
            mod.HEAPU8[configPtr + config.length] = 0;
        }
        dataPtr = mod.ccall(
            'nh_compute_build',
            'number',
            ['number', 'number', 'number', 'number', 'number', 'number', 'number', 'number', 'number'],
            [
                epoch,
                scenePtr,
                sceneLen,
                configPtr,
                wedge ? 1 : 0,
                wedge ? wedge.startDeg : 0,
                wedge ? wedge.endDeg : 0,
                wedge ? (wedge.margin != null ? wedge.margin : 2.0) : 0,
                lenPtr,
            ]
        );
    } finally {
        if (configPtr) {
            mod._free(configPtr);
        }
        if (scenePtr) {
            mod._free(scenePtr);
        }
    }

    if (!dataPtr) {
        // The module already posted an { nh:'error' } message via EM_JS.
        mod._free(lenPtr);
        return;
    }

    // Re-read the heap views after the build (growth may have moved them).
    const len = mod.HEAPU32[lenPtr >> 2];
    mod._free(lenPtr);

    // Copy out of the wasm heap into a standalone buffer we can transfer, then
    // free the wasm-side copy.
    const out = new Uint8Array(len);
    out.set(mod.HEAPU8.subarray(dataPtr, dataPtr + len));
    mod._free(dataPtr);

    loadedEpoch = epoch;
    self.postMessage({ nh: 'result', epoch: epoch, buffer: out.buffer }, [out.buffer]);
}
