// Exercise the real shell up to nh_viewer_start, without loading a GPU runtime.
const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const { test } = require('node:test');
const vm = require('node:vm');

const html = fs.readFileSync(path.join(__dirname, '../../web/index.html'), 'utf8');
const script = new vm.Script(html.match(/<script>([\s\S]*?)<\/script>/)[1]);

async function viewerOptions(query, defaults = {}, origin = 'https://example.org/app/', framed = false) {
    let options;
    const page = {
        location: new URL(origin + query),
        URL, URLSearchParams, console,
        navigator: {},
        fetch: async () => ({ ok: true, json: async () => ({ defaults }) }),
        document: {
            getElementById: () => ({ style: {} }),
            createElement: () => ({}),
            body: {
                appendChild() {
                    page.Module.ccall = (name, result, types, [json]) => {
                        assert.equal(name, 'nh_viewer_start');
                        options = JSON.parse(json);
                    };
                    page.Module.onRuntimeInitialized();
                },
            },
        },
    };
    page.window = page;
    page.top = framed ? {} : page;
    script.runInNewContext(page);
    // Let the manifest fetch and its chained promises finish.
    await new Promise(resolve => setImmediate(resolve));
    assert.ok(options, 'shell did not start the viewer');
    return options;
}

test('embed passes the committed cut, culling and background settings to Wasm', async () => {
    const options = await viewerOptions('?embed=1&booleanCut=1&cutStart=45&cutEnd=90&cull=force-on&background=white');
    assert.deepEqual(options, {
        embed: true, booleanCut: true, cutStart: 45, cutEnd: 90, cull: 'force-on', background: 'white',
    });
});

test('URL background overrides the publication default, including explicit sky', async () => {
    const defaults = { background: 'white' };
    assert.deepEqual(await viewerOptions('', defaults), defaults);
    assert.deepEqual(await viewerOptions('?background=sky', defaults), { background: 'sky' });
    assert.deepEqual(await viewerOptions('?background=3a7bc8', defaults), { background: '3a7bc8' });
});

test('explicit off beats manifest defaults, omitted options stay unset', async () => {
    const defaults = { booleanCut: true, cull: 'force-off' };
    assert.deepEqual(await viewerOptions('', defaults), defaults);
    assert.deepEqual(await viewerOptions('?booleanCut=off', defaults),
                     { booleanCut: false, cull: 'force-off' });
    assert.deepEqual(await viewerOptions(''), {});
});

test('only an explicit local standalone URL opts into live events', async () => {
    const local = 'http://127.0.0.1:8123/';
    assert.deepEqual(await viewerOptions('?liveEvents=1', {}, local), { liveEvents: true });
    assert.deepEqual(await viewerOptions('?liveEvents=1', {}, 'http://localhost/'),
                     { liveEvents: true });
    assert.deepEqual(await viewerOptions('?liveEvents=1'), {});
    assert.deepEqual(await viewerOptions('?liveEvents=1', {}, local, true), {});
    assert.deepEqual(await viewerOptions('?liveEvents=1&embed=1', {}, local), { embed: true });
    assert.deepEqual(await viewerOptions('', { liveEvents: 1 }, local), {});
});

const tick = () => new Promise(resolve => setImmediate(resolve));
const payload = '{"e":{"event number":18446744073709551615}}';
const sequence = '18446744073709551615';
const pending = () => new Promise(() => {});
function record(id = sequence, bytes = () => Promise.resolve(Buffer.from(payload))) {
    let done = false;
    return {
        status: 200,
        body: { getReader: () => ({ async read() {
            if (done) return { done: true };
            done = true;
            return { done: false, value: await bytes() };
        } }) },
        headers: new Map([
            ['X-NH-Session', 'job'], ['X-NH-Sequence', id], ['X-NH-Format', 'phoenix'],
            ['X-NH-Request', 'request-' + id],
        ]),
    };
}

// Run the shell's actual HTTP client with a fake clock and wasm boundary.
async function liveClient(reply) {
    const requests = [], calls = [], payloads = [], listeners = {}, timers = new Map();
    const module = {
        ccall(name, result, types, args) {
            calls.push([name, ...args]);
            return 1;
        },
        HEAPU8: new Uint8Array(1024),
        _malloc: () => 1,
        _free() {},
        _nh_live_data(ptr, size) {
            payloads.push(Buffer.from(this.HEAPU8.subarray(ptr, ptr + size)).toString());
        },
    };
    const page = {
        location: new URL('http://127.0.0.1:8123/'),
        crypto: { randomUUID: () => 'test-tab' },
        addEventListener(name, fn) { listeners[name] = fn; },
        setInterval(fn) { listeners.heartbeat = fn; return 1; },
        clearInterval() { delete listeners.heartbeat; },
        setTimeout(fn, duration) {
            if (duration < 3000) return setImmediate(fn);
            timers.set(fn, duration);
            return fn;
        },
        clearTimeout(fn) { timers.delete(fn); },
        AbortController,
        fetch: async (url, opts) => {
            if (url === '/nh_manifest.json') return pending();
            requests.push({ url, ...opts });
            return reply(url, opts);
        },
    };
    page.window = page;
    script.runInNewContext(page);
    page.startLiveEvents(module);
    await tick();
    return { module, calls, requests, payloads, listeners, timers, paths: () => requests.map(r => r.url) };
}

test('live events preserve bytes and serialize presented before a fast Next', async () => {
    let ack, polls = 0;
    const client = await liveClient(url => {
        if (url === '/wait-event') return ++polls === 1 ? record() : pending();
        if (url === '/presented') return new Promise(resolve => { ack = resolve; });
        return { status: 204 };
    });
    assert.deepEqual(client.calls, [['nh_live_begin', 'job', sequence, 'phoenix']]);
    assert.deepEqual(client.payloads, [payload]);
    assert.deepEqual(client.paths(), ['/wait-event']);
    client.module.liveEventAction('next');
    client.module.liveEventAction('next');
    await tick();
    assert.deepEqual(client.paths(), ['/wait-event', '/presented']);
    ack({ status: 204 });
    await tick();
    assert.deepEqual(client.paths(), ['/wait-event', '/presented', '/advance', '/wait-event']);
    for (const request of client.requests) {
        assert.equal(request.mode, 'same-origin');
        assert.equal(request.redirect, 'error');
        assert.equal(request.headers['X-NH-Viewer'], 'test-tab');
        if (request.method === 'POST') {
            assert.equal(request.headers['X-NH-Session'], 'job');
            assert.equal(request.headers['X-NH-Sequence'], sequence);
            assert.equal(request.headers['X-NH-Request'], 'request-' + sequence);
        }
    }
    assert.equal(client.requests[2].headers['X-NH-Action'], 'next');
});

test('Stop requested during Next waits for its acknowledgement and leaves polling active', async () => {
    let ack, polls = 0;
    const client = await liveClient((url, opts) => {
        if (url === '/wait-event') return ++polls === 1 ? record() : pending();
        if (opts.headers['X-NH-Action'] === 'next') return new Promise(resolve => { ack = resolve; });
        return { status: 204 };
    });
    client.module.liveEventAction('next');
    client.module.liveEventAction('stop-after-next');
    await tick();
    assert.deepEqual(client.paths(), ['/wait-event', '/presented', '/advance']);
    ack({ status: 204 });
    await tick();
    client.module.liveEventAction('stop-after-next');
    await tick();
    assert.deepEqual(client.paths(), ['/wait-event', '/presented', '/advance', '/wait-event', '/advance']);
    assert.deepEqual({ ...client.requests[4].headers },
                     { ...client.requests[2].headers, 'X-NH-Action': 'stop-after-next' });
    assert.equal(client.requests[3].signal.aborted, false);
});

test('a stale Stop between events does not disturb an existing poll or newer step', async () => {
    let nextJob, polls = 0;
    const client = await liveClient((url, opts) => {
        if (url === '/wait-event') {
            if (++polls === 1) return record('1');
            return new Promise(resolve => { nextJob = resolve; });
        }
        if (opts.headers['X-NH-Action'] === 'stop-after-next') {
            return { status: 409, headers: new Map([['X-NH-Stale', '1']]) };
        }
        return { status: 204 };
    });
    client.module.liveEventAction('next');
    await tick();
    client.module.liveEventAction('stop-after-next');
    await tick();
    assert.equal(client.requests.at(-1).headers['X-NH-Action'], 'stop-after-next');
    assert.equal(client.requests.at(-1).headers['X-NH-Sequence'], '1');
    assert.equal(client.requests[3].signal.aborted, false);
    nextJob(record('2'));
    await tick();
    assert.equal(polls, 2);
    assert.deepEqual(client.calls, [
        ['nh_live_begin', 'job', '1', 'phoenix'], ['nh_live_begin', 'job', '2', 'phoenix'],
    ]);
});

const controlled = {
    status: 409, headers: new Map([['X-NH-Controlled', '1']]),
    json: async () => ({ error: 'Another tab controls this session' }),
};

test('an initially busy viewer waits without heartbeats and clears its message on claim', async () => {
    let polls = 0;
    const client = await liveClient(() => ++polls < 3 ? controlled : record());
    for (let i = 0; i < 2; ++i) {
        assert.deepEqual([...client.timers.values()], [4000]);
        assert.equal(client.listeners.heartbeat, undefined);
        assert.equal(client.calls.length, 1);
        const [retry] = client.timers.keys();
        client.timers.delete(retry);
        retry();
        await tick();
    }
    assert.match(client.calls[0][1], /Another tab controls this session/);
    assert.deepEqual(client.calls.slice(1), [
        ['nh_live_control', ''], ['nh_live_begin', 'job', sequence, 'phoenix'],
    ]);
    assert.deepEqual(client.paths(), ['/wait-event', '/wait-event', '/wait-event']);
    assert.equal(typeof client.listeners.heartbeat, 'function');
});

test('a viewer that loses control after connecting never attempts takeover', async () => {
    let polls = 0;
    const client = await liveClient(url => {
        if (url === '/wait-event') return ++polls === 1 ? record() : controlled;
        return { status: 204 };
    });
    client.module.liveEventAction('next');
    await tick();
    assert.equal(client.paths().at(-1), '/disconnect');
    assert.equal(client.calls.at(-1)[0], 'nh_live_detach');
    assert.match(client.calls.at(-1)[1], /Another tab controls this session/);
    assert.equal(client.timers.size, 0);
});

test('Stop during download releases one step and ignores late bytes', async () => {
    let deliver, polls = 0;
    const client = await liveClient(url => {
        if (url !== '/wait-event') return { status: 204 };
        if (++polls === 1) return record('1', () => new Promise(resolve => { deliver = resolve; }));
        const other = record('1');
        other.headers.set('X-NH-Session', 'new-job');
        return other;
    });
    client.module.liveEventAction('stop');
    await tick();
    deliver(Buffer.from(payload));
    await tick();
    assert.deepEqual(client.paths(), ['/wait-event', '/advance', '/wait-event']);
    assert.equal(client.requests[1].headers['X-NH-Action'], 'stop');
    assert.equal(client.requests[0].signal.aborted, true);
    assert.deepEqual(client.calls.at(-1), ['nh_live_begin', 'new-job', '1', 'phoenix']);
    assert.deepEqual(client.payloads, [payload]);
});

test('a stalled body retries with a fresh progress deadline and the same pending step', async () => {
    let firstChunk, polls = 0;
    const client = await liveClient((url, opts) => {
        const event = record('1');
        if (++polls === 1) {
            let first = true;
            event.body.getReader = () => ({
                read() {
                    if (first) {
                        first = false;
                        return new Promise(resolve => { firstChunk = resolve; });
                    }
                    return new Promise((resolve, reject) => {
                        opts.signal.addEventListener('abort', () => reject(new Error('stalled')));
                    });
                },
            });
        }
        return event;
    });
    assert.deepEqual([...client.timers.values()], [30000]);
    const initial = [...client.timers.keys()][0];
    firstChunk({ done: false, value: Buffer.from('partial bytes') });
    await tick();
    assert.deepEqual([...client.timers.values()], [30000]);
    const rearmed = [...client.timers.keys()][0];
    assert.notEqual(initial, rearmed);
    rearmed();
    await tick();
    await tick();
    assert.deepEqual(client.paths(), ['/wait-event', '/wait-event']);
    assert.deepEqual(client.calls, [['nh_live_begin', 'job', '1', 'phoenix']]);
    assert.deepEqual(client.payloads, [payload]);
    assert.equal(client.timers.size, 0);
});

test('Stop remains active during a re-poll after an interrupted download', async () => {
    let polls = 0;
    const client = await liveClient(url => {
        if (url !== '/wait-event') return { status: 204 };
        if (++polls === 1) return record('1', async () => { throw new Error('transfer failed'); });
        return pending();
    });
    await tick();
    assert.deepEqual(client.paths(), ['/wait-event', '/wait-event']);
    assert.deepEqual([...client.timers.values()], [15000]);
    client.module.liveEventAction('stop');
    await tick();
    assert.equal(client.requests[1].signal.aborted, true);
    assert.equal(client.requests[2].headers['X-NH-Action'], 'stop');
    assert.deepEqual(client.paths(), ['/wait-event', '/wait-event', '/advance', '/wait-event']);
    assert.deepEqual(client.payloads, []);
});

test('persistent body truncation releases the producer after bounded retries', async () => {
    const client = await liveClient(url => {
        if (url === '/disconnect') return { status: 204 };
        const event = record();
        event.headers.set('Content-Length', '1024');
        return event;
    });
    await tick();
    await tick();
    assert.deepEqual(client.paths(), ['/wait-event', '/wait-event', '/wait-event', '/disconnect']);
    assert.deepEqual(client.payloads, []);
    assert.equal(client.calls.length, 2);
    assert.equal(client.calls.at(-1)[0], 'nh_live_detach');
    assert.match(client.calls.at(-1)[1], /Incomplete event download/);
});

test('the end of a job is reported once while the tab waits for another producer', async () => {
    let polls = 0;
    const client = await liveClient(url => {
        if (url !== '/wait-event') return { status: 204 };
        switch (++polls) {
        case 1: return record('1');
        case 2:
        case 3: return { status: 204, headers: new Map([['X-NH-Ended', 'job']]) };
        case 4: {
            const event = record('1');
            event.headers.set('X-NH-Session', 'job2');
            return event;
        }
        default: return pending();
        }
    });
    client.module.liveEventAction('next');
    await tick();
    await tick();
    await tick();
    assert.deepEqual(client.calls, [
        ['nh_live_begin', 'job', '1', 'phoenix'],
        ['nh_live_end', 'job'],
        ['nh_live_begin', 'job2', '1', 'phoenix'],
    ]);
    client.module.liveEventAction('cancelled');
    await tick();
    assert.equal(client.requests.at(-2).headers['X-NH-Action'], 'cancelled');
    assert.equal(client.paths().at(-1), '/wait-event');
    assert.equal(client.paths().includes('/disconnect'), false);
});

test('fatal viewer and server errors preserve the HTTP reason in the disconnect message', async () => {
    for (const [status, error] of [[409, 'Another tab controls this session'], [503, 'Server closed']]) {
        const client = await liveClient(url => url === '/disconnect' ? { status: 204 } : {
            status, headers: new Map(), json: async () => ({ error }),
        });
        assert.deepEqual(client.paths(), ['/wait-event', '/disconnect']);
        assert.equal(client.calls.length, 1);
        assert.equal(client.calls[0][0], 'nh_live_detach');
        assert.ok(client.calls[0][1].includes(String(status)));
        assert.ok(client.calls[0][1].includes(error));
    }
});

test('a stale producer heartbeat detaches the old step and discards its late body', async () => {
    let deliver, polls = 0;
    const client = await liveClient(url => {
        if (url === '/heartbeat') return { status: 409, headers: new Map([['X-NH-Stale', '1']]) };
        if (++polls === 1) return record('1', () => new Promise(resolve => { deliver = resolve; }));
        return record('2');
    });
    await client.listeners.heartbeat();
    deliver(Buffer.from('stale'));
    await tick();
    assert.deepEqual(client.paths(), ['/wait-event', '/heartbeat', '/wait-event']);
    assert.equal(client.requests[1].headers['X-NH-Sequence'], '1');
    assert.equal(client.requests[1].headers['X-NH-Request'], 'request-1');
    assert.deepEqual(client.calls, [
        ['nh_live_begin', 'job', '1', 'phoenix'], ['nh_live_detach', ''],
        ['nh_live_begin', 'job', '2', 'phoenix'],
    ]);
    assert.deepEqual(client.payloads, [payload]);
});

test('decode failure reaches the producer, and pagehide ends polling', async () => {
    let polls = 0;
    const client = await liveClient(url => {
        if (url === '/wait-event') return ++polls === 1 ? record() : pending();
        return { status: 204 };
    });
    client.module.liveEventAction('failed', 'bad event');
    await tick();
    client.listeners.pagehide();
    assert.deepEqual(client.paths(), ['/wait-event', '/presented', '/wait-event', '/disconnect']);
    assert.equal(client.requests[1].headers['X-NH-Action'], 'failed');
    assert.equal(client.requests[1].body, 'bad event');
    assert.equal(client.requests.at(-1).keepalive, true);
    assert.equal(client.listeners.heartbeat, undefined);
});

test('a corrected submission can reuse a sequence after a lost rejection reply', async () => {
    let attempts = 0, polls = 0;
    const client = await liveClient(url => {
        if (url === '/wait-event') {
            const event = record('9');
            event.headers.set('X-NH-Request', 'generation-' + (++polls));
            return event;
        }
        if (url === '/presented' && ++attempts === 1) throw new Error('reply lost');
        return { status: 204 };
    });
    client.module.liveEventAction('failed', 'bad event');
    await tick();
    await tick();
    client.module.liveEventAction('presented');
    await tick();
    const reports = client.requests.filter(r => r.url === '/presented');
    assert.deepEqual(reports.map(r => [r.headers['X-NH-Request'], r.headers['X-NH-Action']]), [
        ['generation-1', 'failed'], ['generation-1', 'failed'], ['generation-2', undefined],
    ]);
});

test('a runtime abort releases the controller without calling back into wasm', async () => {
    const client = await liveClient(() => pending());
    client.module.onAbort();
    client.listeners.pagehide();
    assert.deepEqual(client.paths(), ['/wait-event', '/disconnect']);
    assert.deepEqual(client.calls, []);
});

test('connection failures retry a bounded number of times', async () => {
    const client = await liveClient(() => { throw new Error('offline'); });
    await tick();
    await tick();
    assert.deepEqual(client.paths(), ['/wait-event', '/wait-event', '/wait-event', '/disconnect']);
    assert.equal(client.calls.length, 1);
    assert.equal(client.calls[0][0], 'nh_live_detach');
    assert.match(client.calls[0][1], /offline/);
});
