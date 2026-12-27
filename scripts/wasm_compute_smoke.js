// Headless smoke for the compute-worker wasm module.
//
// Loads nodehammer-compute.js in node and drives nh_compute_build with a real
// semantic .nhb, asserting it returns NHR8 render bytes — i.e. the full C ABI
// path (heap staging, ccall marshalling, malloc'd return, out_len) that the
// browser worker uses, exercised without a browser. Also checks the NHE1
// replay entry point and its request-scoped replies between geometry builds.
//
// Usage: node wasm_compute_smoke.js <nodehammer-compute.js> <scene.nhb>

const path = require('path');
const fs = require('fs');
const assert = require('node:assert/strict');

const modulePath = process.argv[2];
const scenePath = process.argv[3];
if (!modulePath || !scenePath) {
    console.error('usage: node wasm_compute_smoke.js <nodehammer-compute.js> <scene.nhb>');
    process.exit(2);
}

// The module's EM_JS reporters call postMessage when it exists; node's main
// thread has none, so define one to observe progress / capture errors.
let errorMsg = null;
let progressCount = 0;
const eventReplies = [];
globalThis.postMessage = (m) => {
    if (!m) return;
    if (m.nh === 'error') errorMsg = m.message;
    else if (m.nh === 'progress') progressCount++;
    else if (m.nh === 'event' || m.nh === 'event-error') eventReplies.push(m);
};

function checkReplay(mod) {
    assert.equal(typeof mod._nh_compute_event, 'function', 'missing event worker export');
    // A size-prefixed NHF2 Event with only key "event/000000000000000001".
    // Both NHE1 records carry the same payload, raw and as a single zstd frame.
    const raw = Buffer.from(
        '4e484531000200003c000000000000003c00000000000000fd2d2cf9' +
        '38000000100000004e4846320800080000000400080000000400000018000000' +
        '6576656e742f30303030303030303030303030303030303100000000', 'hex');
    const compressed = Buffer.from(
        '4e4845310102000037000000000000003c0000000000000050913aac' +
        '28b52ffd203c750100540238000000100000004e484632080008000000040000' +
        '180000006576656e742f303100000000020038f4272b61', 'hex');
    const checksum = 0x1a47526d; // Index CRC32 over the entire compressed record.
    const payload = raw.subarray(28);
    // Exercise both sides of the signed i32 boundary in the EM_JS replies.
    let request = 0x7ffffffe;
    function replay(record, expected, length = 0, crc = 0) {
        const ptr = mod._malloc(record.length);
        assert.ok(ptr);
        try {
            mod.HEAPU8.set(record, ptr);
            mod._nh_compute_event(++request, ptr, record.length, length, crc);
        } finally {
            mod._free(ptr);
        }
        assert.equal(eventReplies.length, 1, 'expected exactly one event reply');
        const reply = eventReplies.pop();
        assert.equal(reply.request, request);
        assert.equal(reply.nh, expected, reply.message);
        if (expected === 'event') {
            assert.ok(reply.buffer instanceof ArrayBuffer);
            assert.deepEqual(Buffer.from(reply.buffer), payload);
        } else {
            assert.ok(typeof reply.message === 'string' && reply.message.length > 0);
        }
    }

    replay(raw, 'event');
    replay(compressed, 'event', compressed.length, checksum);
    replay(compressed, 'event-error', compressed.length - 1, checksum);
    replay(compressed, 'event-error', compressed.length, checksum ^ 1);
    // Standalone records must still pass the length, payload CRC and zstd size checks.
    replay(raw.subarray(0, raw.length - 1), 'event-error');
    const corrupt = Buffer.from(raw);
    corrupt[corrupt.length - 1] ^= 1;
    replay(corrupt, 'event-error');
    const wrongSize = Buffer.from(compressed);
    wrongSize.writeUInt32LE(payload.length + 1, 16);
    replay(wrongSize, 'event-error');
    replay(raw, 'event', raw.length, 0xc007a555);
    assert.equal(errorMsg, null, 'event failure leaked into geometry messages');
}

const NodehammerCompute = require(path.resolve(modulePath));

NodehammerCompute().then((mod) => {
    if (typeof mod._nh_compute_build !== 'function') {
        console.error('FAIL: _nh_compute_build is not exported');
        process.exit(1);
    }

    const scene = new Uint8Array(fs.readFileSync(scenePath));
    const scenePtr = mod._malloc(scene.length);
    mod.HEAPU8.set(scene, scenePtr);
    const lenPtr = mod._malloc(4);

    const dataPtr = mod.ccall(
        'nh_compute_build',
        'number',
        ['number', 'number', 'number', 'string', 'number', 'number', 'number', 'number', 'number'],
        [1, scenePtr, scene.length, '', 0, 0, 0, 0, lenPtr]
    );
    mod._free(scenePtr);

    if (!dataPtr) {
        console.error('FAIL: nh_compute_build returned null:', errorMsg || '(no message)');
        process.exit(1);
    }

    const len = mod.HEAPU32[lenPtr >> 2];
    mod._free(lenPtr);
    const out = Buffer.from(mod.HEAPU8.subarray(dataPtr, dataPtr + len));
    mod._free(dataPtr);

    // FlatBuffer file identifier sits at bytes [4,8).
    const ident = len >= 8 ? out.slice(4, 8).toString('latin1') : '';
    if (ident !== 'NHR8') {
        console.error(`FAIL: expected NHR8 identifier, got "${ident}" (len=${len})`);
        process.exit(1);
    }

    checkReplay(mod);

    // Re-build at the same epoch WITHOUT resending bytes — exercises the cache.
    const lenPtr2 = mod._malloc(4);
    const dataPtr2 = mod.ccall(
        'nh_compute_build',
        'number',
        ['number', 'number', 'number', 'string', 'number', 'number', 'number', 'number', 'number'],
        [1, 0, 0, null, 0, 0, 0, 0, lenPtr2]
    );
    if (!dataPtr2) {
        console.error('FAIL: cached re-build returned null:', errorMsg || '(no message)');
        process.exit(1);
    }
    const len2 = mod.HEAPU32[lenPtr2 >> 2];
    mod._free(lenPtr2);
    mod._free(dataPtr2);

    console.log(
        `OK: nh_compute_build -> ${len} bytes (NHR8), cache re-build -> ${len2} bytes, ` +
        `${progressCount} progress msgs, NHE1 replay checks passed`
    );
    process.exit(0);
});
