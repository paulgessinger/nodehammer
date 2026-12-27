// Exercise the worker script with a fake Emscripten factory and message port.
const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const { test } = require('node:test');
const vm = require('node:vm');

const script = new vm.Script(fs.readFileSync(
    path.join(__dirname, '../../src/web/compute_worker.js'), 'utf8'));

function worker(factory) {
    const messages = [];
    const port = { postMessage: msg => messages.push(msg) };
    script.runInNewContext({
        self: port, importScripts() {}, NodehammerCompute: factory, TextEncoder,
    });
    const build = () => port.onmessage({ data: { nh: 'build', epoch: 1 } });
    return { messages, build };
}

function checkFallback(messages, reason) {
    assert.equal(messages.length, 1);
    assert.equal(messages[0].nh, 'error');
    assert.equal(messages[0].fatal, true);
    assert.match(messages[0].message, reason);
}

test('a failed module load requests fallback once with a build in flight', async () => {
    const { build, messages } = worker(async () => { throw new Error('fetch failed'); });
    await build();
    checkFallback(messages, /fetch failed/);
});

test('an abort reaches the viewer even if the module never resolves', () => {
    const { messages } = worker(({ onAbort }) => {
        onAbort('wasm aborted');
        return new Promise(() => {});
    });
    checkFallback(messages, /wasm aborted/);
});

test('exceptions in the async build listener reach the viewer', async () => {
    const { build, messages } = worker(() => ({
        _malloc: () => 4,
        ccall() { throw new Error('wasm trap'); },
    }));
    await build();
    checkFallback(messages, /wasm trap/);
});

test('a null allocation triggers fallback before writing the heap', async () => {
    const { build, messages } = worker(() => ({ _malloc: () => 0 }));
    await build();
    checkFallback(messages, /out of memory/);
});

test('a content failure is reported by Wasm and leaves the worker usable', async () => {
    const heap = new Uint8Array(16);
    const words = new Uint32Array(heap.buffer);
    let first = true;
    const { build, messages } = worker(() => ({
        _malloc: () => 4, _free() {}, HEAPU8: heap, HEAPU32: words,
        ccall() {
            if (first) {
                first = false;
                messages.push({ nh: 'error', message: 'invalid geometry' });
                return 0;
            }
            words[1] = 2;
            heap.set([9, 8], 12);
            return 12;
        },
    }));
    await build();
    await build();
    assert.equal(messages.length, 2);
    assert.equal(messages[0].fatal, undefined);
    assert.equal(messages[1].nh, 'result');
    assert.deepEqual([...new Uint8Array(messages[1].buffer)], [9, 8]);
});
