// Exercise the real shell up to nh_viewer_start, without loading a GPU runtime.
const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const { test } = require('node:test');
const vm = require('node:vm');

const html = fs.readFileSync(path.join(__dirname, '../../web/index.html'), 'utf8');
const script = new vm.Script(html.match(/<script>([\s\S]*?)<\/script>/)[1]);

async function shell(query, { defaults = {}, origin = 'https://example.org/app/', framed = false,
                              archive, lock, title, events, compact = false, gpu, storage, start, setup,
                              optionsOnly = false } = {}) {
    let options, loader;
    const elements = {}, listeners = {};
    const page = {
        location: new URL(origin + query),
        URL, URLSearchParams, console: { log() {}, warn() {}, error() {} },
        navigator: { gpu }, sessionStorage: storage,
        matchMedia: () => ({ matches: compact }),
        addEventListener(name, fn) { listeners[name] = fn; },
        removeEventListener(name, fn) { if (listeners[name] === fn) delete listeners[name]; },
        setInterval() { return 1; }, clearInterval() {},
        fetch: async () => ({ ok: true, json: async () => ({ defaults, events, archive, lock, title }) }),
        Response, TransformStream, WebAssembly,
        document: {
            getElementById(id) {
                return elements[id] ??= {
                    hidden: true,
                    setAttribute(key, value) { this[key] = value; },
                    removeAttribute(key) { delete this[key]; },
                    addEventListener(name, fn) { listeners[name] = fn; },
                    removeEventListener: page.removeEventListener,
                };
            },
            createElement: () => ({}),
            body: {
                appendChild(tag) {
                    loader = tag;
                    if (start) return start(page.Module);
                    page.Module.ccall = (name, result, types, [json]) => {
                        assert.equal(name, 'nh_viewer_start');
                        options = JSON.parse(json);
                        // Stop at the Wasm boundary for the option parser tests.
                        // Live and published event clients have their own tests.
                        return optionsOnly ? 1 : 0;
                    };
                    page.Module.onRuntimeInitialized();
                },
            },
        },
    };
    page.window = page;
    page.top = framed ? {} : page;
    setup?.(page);
    script.runInNewContext(page);
    await new Promise(resolve => setImmediate(resolve));
    return { page, options, loader, elements, listeners };
}

async function viewerOptions(query, defaults, origin, framed, events) {
    const { options } = await shell(query, { defaults, origin, framed, events, optionsOnly: true });
    assert.ok(options, 'shell did not start the viewer');
    return options;
}

test('edge-to-edge viewer shares CSS-pixel insets with ImGui across rotation and toolbar changes', async () => {
    assert.match(html, /<meta name="viewport"[^>]*viewport-fit=cover/);
    const css = { '--safe-left': '0px', '--safe-top': '59px', '--safe-right': '0px', '--safe-bottom': '34px' };
    let toolbarResize;
    const { page, listeners } = await shell('?compact=1', { setup(page) {
        page.devicePixelRatio = 3;
        page.CSS = { supports: () => true };
        page.getComputedStyle = () => ({ getPropertyValue: name => css[name] });
        page.visualViewport = { addEventListener(name, cb) { if (name === 'resize') toolbarResize = cb; } };
    } });
    const insets = page.Module.safeAreaInsets;
    assert.deepEqual([...insets], [0, 59, 0, 34]);
    page.Module.onViewerStatus('');
    Object.assign(css, { '--safe-left': '59px', '--safe-top': '0px', '--safe-right': '21px', '--safe-bottom': '21px' });
    listeners.resize();
    assert.deepEqual([...insets], [59, 0, 21, 21]);
    css['--safe-bottom'] = '0px';
    toolbarResize();
    assert.deepEqual([...insets], [59, 0, 21, 0]);
    assert.deepEqual([...(await shell('')).page.Module.safeAreaInsets], [0, 0, 0, 0]);
});

test('iPhone Safari can have bars on both sides of 100dvh with zero CSS insets', async () => {
    const setup = page => {
        page.navigator.userAgent = 'Mozilla/5.0 (iPhone) Version/27.2 Mobile Safari/605.1.15';
        Object.assign(page, { innerWidth: 440, innerHeight: 796, outerHeight: 956, scrollY: 0 });
        page.CSS = { supports: () => true };
        page.visualViewport = { scale: 1, addEventListener() {} };
        page.document.documentElement = { style: { setProperty(k, v) { this[k] = v; } } };
        page.getComputedStyle = () => ({ getPropertyValue: () => '0px' });
        page.scrollTo = (x, y) => { page.scrollY = y; };
    };
    const { page, listeners } = await shell('?compact=1', { setup });
    const insets = page.Module.safeAreaInsets;
    const css = page.document.documentElement.style;
    assert.equal(parseFloat(css['--over-top']), page.scrollY);
    assert.equal(page.scrollY, insets[1]);
    assert.equal(parseFloat(css['--over-bottom']), insets[3]);
    assert.ok(insets[1] >= 62 && insets[3] >= 98, 'cover clock and floating bar');
    assert.equal(insets[1], insets[3], 'keep the camera centered on the unobscured area');
    page.scrollY = 0;
    listeners.scroll();
    assert.equal(page.scrollY, insets[1]);
    Object.assign(page, { innerWidth: 956, innerHeight: 380, outerHeight: 440 });
    listeners.resize();
    assert.deepEqual([...insets], [0, 0, 0, 60]);
    assert.equal(page.scrollY, 0);
    for (const opts of [{ framed: true }, { defaults: { embed: true } }, { standalone: true }]) {
        const result = await shell('', { ...opts, setup(p) {
            setup(p);
            p.navigator.standalone = opts.standalone;
        } });
        assert.deepEqual([...result.page.Module.safeAreaInsets], [0, 0, 0, 0]);
        assert.equal(result.listeners.scroll, undefined);
    }
});

test('phone builds avoid a second Wasm heap and compute overrides still win', async () => {
    assert.equal((await shell('', { compact: true })).page.Module.useWorker, false);
    assert.equal((await shell('?compute=worker', { compact: true })).page.Module.useWorker, true);
    assert.equal((await shell('')).page.Module.useWorker, true);
    assert.equal((await shell('?compute=main')).page.Module.useWorker, false);
});

test('WebGPU auto-selection requires a usable adapter and the depth format sokol requests', async () => {
    for (const requestAdapter of [async () => null, async () => { throw Error('unavailable'); },
                                  async () => ({ features: new Set() })]) {
        const { loader } = await shell('', { gpu: { requestAdapter } });
        assert.equal(loader.src, 'nodehammer-gles3.js');
    }
    const gpu = { requestAdapter: async () => ({ features: new Set(['depth32float-stencil8']) }) };
    assert.equal((await shell('', { gpu })).loader.src, 'nodehammer-wgpu.js');
    assert.equal((await shell('?backend=webgl2', { gpu })).loader.src, 'nodehammer-gles3.js');
    const forced = await shell('?backend=wgpu&compact=1');
    assert.equal(forced.loader, undefined);
    assert.match(forced.elements.stage.textContent, /WebGPU unavailable/);
    assert.match(forced.elements.retry.href, /backend=webgl2&compact=1/);
});

test('startup hands off to the first frame and remembers only debug milestones', async () => {
    const values = new Map();
    const storage = { getItem: key => values.get(key), setItem: (key, value) => values.set(key, value) };
    const { page, elements } = await shell('?debug=1', { storage });
    assert.equal(elements.status.hidden, false);
    page.Module.onViewerStatus('Preparing lighting');
    page.Module.printErr('ordinary diagnostic');
    assert.match(elements.stage.textContent, /Preparing lighting/);
    assert.match(elements.log.textContent, /ordinary diagnostic/);
    const reload = await shell('?debug=1', { storage });
    assert.match(reload.elements.backend.textContent, /Preparing lighting/);
    page.Module.onViewerStatus('');
    assert.equal(elements.status.hidden, true);
    page.Module.onViewerStatus('Building scene');
    assert.equal(elements.status.hidden, true);
    assert.deepEqual([...values.values()], ['Building scene']);
    const prior = [...values];
    const embed = await shell('?debug=1&embed=1', { storage });
    embed.page.Module.onAbort('failed');
    assert.equal(embed.elements.status.hidden, true);
    assert.deepEqual([...values], prior);
});

// Keep the Wasm download pending and inspect the independent loading canvas.
async function chamberShell(query, site, { still = false, worker = true, offscreen = true, context = true } = {}) {
    const workers = [], canvases = new Set(), urls = new Map(), timers = new Set();
    const drawing = {
        dots: 0, fills: 0,
        scale() {}, beginPath() {}, moveTo() {},
        clearRect() { this.dots = this.fills = 0; },
        fill() { this.fills++; },
        arc() { this.dots++; },
    };
    const motion = { matches: still };
    const state = await shell(query, { ...site, start() {}, setup(page) {
        const { addEventListener, removeEventListener, document } = page;
        Object.assign(page, {
            Blob, innerWidth: 900, innerHeight: 600, devicePixelRatio: 3,
            performance: { now: () => 0 },
            setTimeout(fn) { timers.add(fn); return fn; },
            clearTimeout(fn) { timers.delete(fn); },
            URL: class extends URL {
                static createObjectURL(blob) { urls.set('blob:loader', blob); return 'blob:loader'; }
                static revokeObjectURL(url) { urls.delete(url); }
            },
            Worker: worker ? class {
                constructor(url) { this.source = urls.get(url); this.messages = []; workers.push(this); }
                postMessage(data, transfer) { this.messages.push({data, transfer}); }
                terminate() { this.stopped = true; }
            } : undefined,
            matchMedia: q => q.includes('prefers-reduced-motion') ? motion : { matches: false },
        });
        Object.assign(motion, { addEventListener, removeEventListener });
        Object.assign(document, { addEventListener, removeEventListener, hidden: false });
        document.getElementById('status').prepend = canvas => canvases.add(canvas);
        document.createElement = tag => tag !== 'canvas' ? {} : {
            setAttribute(key, value) { this[key] = value; },
            getContext(kind) { return context && kind === '2d' ? drawing : null; },
            transferControlToOffscreen: offscreen ? function () { return { getContext: this.getContext }; } : undefined,
            remove() { canvases.delete(this); },
        };
    } });
    function nextFrame() {
        const [fn] = timers;
        assert.equal(typeof fn, 'function', 'expected a scheduled frame');
        timers.delete(fn);
        fn();
    }
    function click() {
        state.listeners.click?.({pageX: 120, pageY: 75, target: state.elements.status});
    }
    function checkStopped() {
        assert.ok(workers.every(w => w.stopped));
        assert.equal(canvases.size, 0);
        assert.equal(urls.size, 0);
        assert.equal(timers.size, 0);
        for (const name of ['click', 'resize', 'change', 'visibilitychange']) {
            assert.equal(state.listeners[name], undefined, name);
        }
    }
    return { ...state, workers, canvases, drawing, motion, nextFrame, click, checkStopped };
}

test('only Present publications get the loading backdrop, regardless of lock or layout', async () => {
    const archive = 'atlas.nhproj';
    for (const [query, site, present] of [
        ['', { archive }, true],
        ['?archive=other.nhproj&lock=0', {}, true],
        ['?compact=1', { events: { source: 'events.nhe' } }, true],
        ['', { events: { worldScale: 1 } }, false],
        ['', {}, false],
        ['?embed=1', { archive }, false],
        ['', { archive, defaults: { embed: true } }, false],
        ['?liveEvents=1', { archive, origin: 'http://localhost/' }, false],
    ]) {
        // Inspect the shell while the Wasm script is still loading.
        const { page, elements, workers, checkStopped } = await chamberShell(query, site);
        const status = elements.status;
        assert.equal(workers.length, Number(present));
        assert.equal('data-present' in status, present, JSON.stringify([query, site]));
        page.Module.onViewerStatus('Building scene');
        assert.equal('data-present' in status, present);
        page.Module.onViewerStatus('');
        page.Module.onViewerStatus('Uploading scene');
        assert.equal('data-present' in status, false);
        assert.equal(status.hidden, true);
        checkStopped();
    }
});

test('a startup failure stops the Present backdrop and preserves the error', async () => {
    const { page, elements, checkStopped } = await chamberShell('', { archive: 'atlas.nhproj' });
    assert.ok('data-present' in elements.status);
    page.Module.onAbort('out of memory');
    page.Module.onViewerStatus('Building scene');
    assert.equal('data-present' in elements.status, false);
    assert.equal(elements.status.hidden, false);
    assert.match(elements.stage.textContent, /out of memory/);
    checkStopped();
    const forced = await chamberShell('?backend=wgpu', { archive: 'atlas.nhproj' });
    assert.equal(forced.elements.retry.hidden, false);
    forced.checkStopped();
});

test('the real cloud chamber worker draws, accepts clicks and respects reduced motion', async () => {
    for (const still of [false, true]) {
        const s = await chamberShell('', { archive: 'atlas.nhproj' }, { still });
        const [canvas] = s.canvases, [worker] = s.workers;
        assert.equal(canvas['aria-hidden'], 'true');
        const [{ data, transfer }] = worker.messages;
        assert.equal(data.canvas, transfer[0]);
        assert.equal(data.width, 900);
        assert.equal(data.height, 600);
        assert.ok(data.dpr > 0 && data.dpr <= 2);
        assert.equal(data.still, still);
        let frame, now = 0;
        const thread = { performance: { now: () => now }, setTimeout(fn) { frame = fn; } };
        thread.self = thread;
        vm.runInNewContext(await worker.source.text(), thread);
        thread.onmessage({data});
        assert.ok(s.drawing.dots > 0);
        s.listeners.click({target: { closest: () => s.elements.retry }});
        assert.equal(worker.messages.length, 1, 'ignore clicks on links or buttons');
        s.click();
        assert.equal(worker.messages.length, still ? 1 : 2);
        if (still) {
            assert.equal(frame, undefined);
        } else {
            const point = worker.messages[1].data;
            assert.deepEqual({...point}, {x: 120, y: 75});
            for (let i = 0; i < 60; i++) thread.onmessage({data: point});
            for (let i = 0; i < 10; i++) {
                now += 100;
                frame();
                assert.ok(s.drawing.dots > 0 && s.drawing.dots <= 11000);
                assert.ok(s.drawing.fills > 0 && s.drawing.fills <= 42);
            }
        }
        s.page.Module.onViewerStatus('');
        s.checkStopped();
    }
});

test('hiding, motion changes and pending resizes never leave duplicate chamber workers', async () => {
    const s = await chamberShell('', { archive: 'atlas.nhproj' });
    s.page.document.hidden = true;
    s.listeners.visibilitychange();
    assert.ok(s.workers[0].stopped);
    assert.equal(s.canvases.size, 0);
    s.page.document.hidden = false;
    s.page.innerWidth = 4096;
    s.page.innerHeight = 2160;
    s.listeners.visibilitychange();
    const {width, height, dpr} = s.workers[1].messages[0].data;
    assert.ok(Math.floor(width * dpr) * Math.floor(height * dpr) <= 4_000_000);
    s.motion.matches = true;
    s.listeners.change();
    assert.ok(s.workers[1].stopped);
    assert.ok(s.workers[2].messages[0].data.still);
    assert.equal(s.canvases.size, 1);
    s.listeners.resize();
    s.page.Module.onViewerStatus('');
    s.checkStopped();
});

test('the chamber uses the full canvas and document coordinates under Safari bars', async () => {
    const s = await chamberShell('', { archive: 'atlas.nhproj' });
    Object.assign(s.elements.canvas, { clientWidth: 440, clientHeight: 1010 });
    s.listeners.resize();
    s.nextFrame();
    const { messages } = s.workers.at(-1);
    assert.equal(messages[0].data.height, 1010);
    assert.equal(messages[0].data.width, 440);
    s.listeners.click({ target: s.elements.status, clientX: 30, clientY: 20, pageX: 30, pageY: 127 });
    assert.deepEqual({ ...messages[1].data }, { x: 30, y: 127 });
    s.page.Module.onViewerStatus('');
    s.checkStopped();
});

test('unavailable workers or drawing contexts never block the viewer', async () => {
    for (const support of [{}, {offscreen: false}, {worker: false}, {worker: false, context: false}]) {
        const s = await chamberShell('', { archive: 'atlas.nhproj' }, support);
        if (s.workers.length) {
            s.workers[0].onerror({preventDefault() {}});
            assert.ok(s.workers[0].stopped);
        }
        s.nextFrame();
        assert.equal(s.drawing.dots > 0, support.context !== false);
        assert.equal(s.loader.src, 'nodehammer-gles3.js');
        s.page.Module.onViewerStatus('');
        assert.equal(s.elements.status.hidden, true);
        s.checkStopped();
    }
});

test('project startup keeps a single title, clears byte counts, and stays hidden on rebuild', async () => {
    const { page, elements } = await shell('', { title: 'ATLAS Phase 1', archive: 'atlas.nhproj' });
    assert.equal(elements.projectTitle.textContent, 'ATLAS Phase 1');
    const loading = page.startup('WebGPU', false, false);
    loading.step('Downloading viewer');
    loading.download(524288, 0);
    assert.equal(elements.progressTrack.hidden, false);
    assert.equal(elements.progress.value, undefined);
    assert.equal(elements.detail.textContent, '0.5 MiB');
    loading.download(1048576, 4194304);
    assert.equal(elements.detail.textContent, '1.0 / 4.0 MiB');
    assert.equal(elements.progress.value / elements.progress.max, .25);
    for (const stage of ['Compiling viewer', 'Opening project', 'Building scene', 'Uploading scene']) {
        loading.step(stage);
        assert.equal(elements.status.hidden, false);
        assert.equal(elements.progressTrack.hidden, false);
        assert.equal(elements.stage.textContent, stage + '…');
        assert.equal(elements.detail.textContent, '');
        assert.equal(elements.progress.value, undefined);
    }
    loading.step('');
    loading.step('Building scene');
    loading.download(12, 50);
    assert.equal(elements.status.hidden, true);
    assert.equal(elements.detail.textContent, '');
});

test('drops on the startup and error overlay cannot navigate away or replace the project', async () => {
    const handlers = {};
    let finishProbe;
    const { page, elements } = await shell('', {
        archive: 'atlas.nhproj',
        gpu: { requestAdapter: () => new Promise(resolve => { finishProbe = resolve; }) },
        setup({document}) {
            document.getElementById('status').addEventListener = (name, fn) => { handlers[name] = fn; };
        },
    });
    function tryDrop() {
        assert.equal(elements.status.hidden, false);
        for (const type of ['dragover', 'drop']) {
            const dataTransfer = { files: [{ name: 'events.nhe' }], dropEffect: 'copy' };
            let cancelled = false;
            handlers[type]({ dataTransfer, preventDefault() { cancelled = true; } });
            assert.ok(cancelled);
            assert.equal(dataTransfer.dropEffect, 'none');
        }
    }
    tryDrop();
    assert.equal(elements.stage.textContent, 'Checking graphics support…');
    finishProbe(null);
    await new Promise(resolve => setImmediate(resolve));
    page.Module.onViewerStatus('Building scene');
    tryDrop();
    assert.equal(elements.stage.textContent, 'Building scene…');
    page.Module.onAbort('out of memory');
    tryDrop();
    assert.match(elements.stage.textContent, /out of memory/);
});

test('script, Wasm and graphics failures stay readable after late callbacks', async () => {
    const invalid = await shell('?archive=http://[');
    assert.match(invalid.elements.stage.textContent, /Invalid project archive URL/);
    for (const [fail, reason] of [
        [s => s.loader.onerror(), /nodehammer-gles3.js/],
        [s => s.page.Module.onAbort('out of memory'), /out of memory/],
        [s => s.listeners.webglcontextlost(), /lost its graphics context/],
        [s => s.listeners.unhandledrejection({ reason: new WebAssembly.RuntimeError('trap') }), /trap/],
    ]) {
        const state = await shell('');
        fail(state);
        state.page.Module.onViewerStatus('');
        assert.equal(state.elements.status.hidden, false);
        assert.equal(state.elements.progressTrack.hidden, true);
        assert.match(state.elements.stage.textContent, reason);
    }
    const { elements } = await shell('', { start(module) {
        module.ccall = () => { module.printErr('invalid event scale'); return 1; };
        module.onRuntimeInitialized();
    } });
    assert.match(elements.stage.textContent, /invalid event scale/);
});

test('Wasm traps and uncaught exceptions are visible after the first frame without debug mode', async () => {
    for (const [event, data, expected] of [
        ['error', { error: new WebAssembly.RuntimeError('memory access out of bounds') }, /out of bounds/],
        ['unhandledrejection', {
            reason: new WebAssembly.Exception(new WebAssembly.Tag({ parameters: [] }), []),
        }, /WebAssembly exception/],
    ]) {
        const { page, elements, listeners } = await shell('');
        page.Module.onViewerStatus('');
        page.Module.onViewerStatus('Building scene');
        listeners[event](data);
        page.Module.onViewerStatus('Uploading scene');
        assert.equal(elements.status.hidden, false);
        assert.equal(elements.progressTrack.hidden, true);
        assert.match(elements.stage.textContent, expected);
    }
});

test('unrelated errors do not keep the panel over a working scene or mask a later failure', async () => {
    const { page, elements, listeners } = await shell('');
    listeners.unhandledrejection({ reason: Error('unrelated rejection') });
    assert.match(elements.stage.textContent, /unrelated rejection/);
    assert.equal(elements.progressTrack.hidden, true);
    page.Module.onViewerStatus('Preparing graphics');
    assert.equal(elements.progressTrack.hidden, false);
    page.Module.onViewerStatus('');
    listeners.error({ error: Error('unrelated page error') });
    assert.equal(elements.status.hidden, true);
    page.Module.onAbort('out of memory');
    assert.equal(elements.status.hidden, false);
    assert.match(elements.stage.textContent, /out of memory/);
});

test('WebGPU loss offers a WebGL2 retry for the same project and ignores device destruction', async () => {
    const gpu = { requestAdapter: async () => ({ features: new Set(['depth32float-stencil8']) }) };
    const query = '?backend=webgpu&archive=odd.nhproj&compact=1';
    for (const [params, reason, visible] of [
        [query, 'unknown', true], [query, 'destroyed', false], [query + '&embed=1', 'unknown', false],
    ]) {
        const { page, elements } = await shell(params, { gpu });
        const lost = Promise.resolve({ reason, message: 'Device reset' });
        page.Module.onWebGPUDevice({ lost });
        page.Module.onViewerStatus('');
        await lost;
        assert.equal(elements.status.hidden, !visible);
        assert.equal(elements.retry.hidden, !visible);
        if (visible) {
            assert.match(elements.stage.textContent, /WebGPU device lost.*Device reset/);
            assert.equal(elements.retry.href, 'https://example.org/app/?backend=webgl2&archive=odd.nhproj&compact=1');
        }
    }
});

test('streamed Wasm reports real byte counts and HTTP failures', async () => {
    const { page } = await shell('');
    const updates = [];
    const progress = { step() {}, download: (...values) => updates.push(values) };
    const emptyModule = new Uint8Array([0, 97, 115, 109, 1, 0, 0, 0]);
    page.fetch = async () => new Response(emptyModule, { headers: { 'Content-Length': '8' } });
    await page.loadViewer('test.wasm', {}, progress);
    assert.deepEqual(updates, [[8, 8]]);
    page.fetch = async () => new Response(null, { status: 404 });
    await assert.rejects(page.loadViewer('test.wasm', {}, progress), /test.wasm returned HTTP 404/);
});

test('embed passes the committed cut, culling and background settings to Wasm', async () => {
    const options = await viewerOptions('?embed=1&booleanCut=1&cutStart=45&cutEnd=90&cull=force-on&background=white');
    assert.deepEqual(options, {
        embed: true, booleanCut: true, cutStart: 45, cutEnd: 90, cull: 'force-on', background: 'white',
    });
});

test('motion tube LOD passes the URL switch through to the viewer', async () => {
    assert.deepEqual(await viewerOptions('?motionTubeLod=1'), { motionTubeLod: true });
    assert.deepEqual(await viewerOptions('?motionTubeLod=0'), { motionTubeLod: false });
});

test('tube occlusion follows scene rules unless explicitly overridden', async () => {
    assert.deepEqual(await viewerOptions('?tubeOcclusion=1'), { tubeOcclusion: true });
    assert.deepEqual(await viewerOptions('?tubeOcclusion=0'), { tubeOcclusion: false });
    assert.deepEqual(await viewerOptions(''), {});
});

test('camera motion AO cap is opt-in and numeric', async () => {
    assert.deepEqual(await viewerOptions('?motionAoScale=0.5'), { motionAoScale: 0.5 });
    assert.deepEqual(await viewerOptions('?motionAoScale=bad'), {});
});

test('URL background overrides the publication default, including explicit sky', async () => {
    const defaults = { background: 'white' };
    assert.deepEqual(await viewerOptions('', defaults), defaults);
    assert.deepEqual(await viewerOptions('?background=sky', defaults), { background: 'sky' });
    assert.deepEqual(await viewerOptions('?background=3a7bc8', defaults), { background: '3a7bc8' });
});

test('compact layout follows the device unless a publication or URL overrides it', async () => {
    assert.deepEqual(await viewerOptions(''), {});
    assert.deepEqual(await viewerOptions('', { compact: true }), { compact: true });
    assert.deepEqual(await viewerOptions('?compact=0', { compact: true }), { compact: false });
    assert.deepEqual(await viewerOptions('?compact=1'), { compact: true });
});

test('explicit off beats manifest defaults, omitted options stay unset', async () => {
    const defaults = { booleanCut: true, cull: 'force-off' };
    assert.deepEqual(await viewerOptions('', defaults), defaults);
    assert.deepEqual(await viewerOptions('?booleanCut=off', defaults),
                     { booleanCut: false, cull: 'force-off' });
    assert.deepEqual(await viewerOptions(''), {});
});

test('eventCut applies to bundled events and allows an explicit zero threshold', async () => {
    assert.deepEqual(await viewerOptions('?eventCut=1'), { eventCut: 1 });
    assert.deepEqual(await viewerOptions('?eventCut=0', { eventCut: 1 }), { eventCut: 0 });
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

// Run the actual EM_JS bodies against small browser and Wasm stand-ins.
const platform = fs.readFileSync(path.join(__dirname, '../../src/viewer/platform_web.cpp'), 'utf8');
const publish = new vm.Script(platform.match(
    /EM_JS\(void, nh_viewer_publish_fetch_runtime,[^{]+\{([\s\S]*?)\n\}\);/)[1]);
const runtime = {
    'nh_runtime.json': '{"schema":4,"version":"test"}',
    'index.html': '<!doctype html>',
    'compute_worker.js': 'self.onmessage = () => {};',
};
for (const variant of ['gles3', 'wgpu', 'compute']) {
    runtime['nodehammer-' + variant + '.js'] = '/* ' + variant + ' */';
    runtime['nodehammer-' + variant + '.wasm'] = Buffer.from('0061736d01000000', 'hex');
}

async function publishRuntime(overrides = {}, timers = { setTimeout, clearTimeout }, recording = {}) {
    const staged = {};
    const finishes = [];
    const heap = new Uint8Array(128);
    await publish.runInNewContext({
        window: { location: new URL('https://example.org/viewer/index.html?embed=1') },
        files: JSON.stringify(Object.keys(runtime)), UTF8ToString: value => value,
        schema: 4, URL, TextDecoder, AbortController, Response, TransformStream, ...timers,
        include_recording: recording.include, reuse_published: recording.reuse,
        fetch: async (url, options) => {
            assert.equal(options.cache, 'no-store');
            if (url instanceof URL) { url = url.pathname; }
            assert.ok(url.startsWith('/viewer/'));
            const name = url.slice('/viewer/'.length);
            if (overrides[name] instanceof Error) { throw overrides[name]; }
            if (typeof overrides[name] === 'function') { return overrides[name](options.signal); }
            return overrides[name] || { status: 200, arrayBuffer: async () => Buffer.from(runtime[name]) };
        },
        Module: {
            __nhPublishFile: recording.file, publicationEvents: recording.events,
            HEAPU8: heap, _malloc: () => 1, _free: () => heap.fill(0),
            ccall(name, result, types, [key, ptr, length]) {
                if (name === 'nh_viewer_publish_finalize') {
                    finishes.push(key);
                    return;
                }
                assert.equal(name, 'nh_viewer_publish_add_file');
                staged[key] = Buffer.from(heap.slice(ptr, ptr + length));
            },
            _nh_viewer_publish_finalize: error => finishes.push(error),
        },
    });
    return { staged, finishes };
}

test('Publish package passes every runtime file intact before finishing successfully', async () => {
    const { staged, finishes } = await publishRuntime({
        'compute_worker.js': new Response(runtime['compute_worker.js']),
    });
    assert.deepEqual(finishes, [0]);
    assert.deepEqual(Object.keys(staged), Object.keys(runtime));
    for (const [name, content] of Object.entries(runtime)) {
        assert.deepEqual(staged[name], Buffer.from(content), name);
    }
});

test('Publish chooses a file or the original sidecar without following deep links', async () => {
    const events = { source: 'run.nhe', initialIndex: 3, worldScale: 0.1 };
    const { page } = await shell('?eventIndex=42', { events, optionsOnly: true });
    assert.equal(page.Module.publicationEvents.initialIndex, 3);
    const other = await shell('?archive=different.nhproj', { events, optionsOnly: true });
    assert.equal(other.page.Module.publicationEvents, undefined);

    const file = new Blob(['chosen']);
    const recording = { include: true, events, file };
    const remote = { 'run.nhe': new Response('deployed') };
    const local = await publishRuntime(remote, undefined, recording);
    assert.deepEqual(local.finishes, [0]);
    assert.equal(local.staged[''].toString(), 'chosen');
    const site = await publishRuntime(remote, undefined, { ...recording, reuse: true });
    assert.deepEqual(site.finishes, [0]);
    assert.equal(site.staged[''].toString(), 'deployed');
    const omitted = await publishRuntime(remote, undefined, { ...recording, include: false });
    assert.deepEqual(omitted.finishes, [0]);
    assert.equal(omitted.staged[''], undefined);
});

test('Closing or cancelling a publish picker cannot replace another draft or read a file', () => {
    const choose = new vm.Script(platform.match(
        /EM_JS\(void, nh_viewer_choose_publish_file,[^{]+\{([\s\S]*?)\n\}\);/)[1]);
    const previous = new Blob(['previous']);
    const Module = {
        __nhPublishFile: previous,
        ccall(name, type, args, [request]) {
            assert.equal(name, 'nh_viewer_publish_file');
            return request === 3;
        },
    };
    const input = { files: [{ name: 'run.nhe', size: 1 }], click() {}, remove() {},
                    addEventListener(name, cb) { this[name] = cb; } };
    const document = { createElement: () => input, body: { appendChild() {} } };
    choose.runInNewContext({ Module, document, request: 1 });
    input.cancel();
    assert.equal(Module.__nhPublishFile, previous);
    choose.runInNewContext({ Module, document, request: 2 });
    input.change();
    assert.equal(Module.__nhPublishFile, previous);
    choose.runInNewContext({ Module, document, request: 3 });
    input.change();
    assert.equal(Module.__nhPublishFile, input.files[0]);
});

test('Publish bounds external recording reads and never silently omits a failed source', async () => {
    const large = 64 * 1024 * 1024 + 1;
    const events = { source: 'run.nhe' };
    const file = { size: large, arrayBuffer() { throw Error('unexpected read'); } };
    for (const [recording, response, message] of [
        [{ file }, null, /64 MiB/],
        [{ reuse: true, events }, new Response('body', { headers: { 'Content-Length': large } }), /64 MiB/],
        [{ reuse: true, events }, new Response(null, { status: 404 }), /HTTP 404/],
        [{ reuse: true, events: { source: 'https:\/\/other.test/run.nhe' } }, null, /local copy/],
    ]) {
        const { staged, finishes } = await publishRuntime({ 'run.nhe': response }, undefined,
                                                          { ...recording, include: true });
        assert.deepEqual(staged, {});
        assert.equal(finishes.length, 1);
        assert.match(finishes[0], message);
    }
});

test('Publish package keeps queued files alive while another file makes progress', async () => {
    const timers = new Set();
    let stream, release;
    const result = publishRuntime({
        'nodehammer-wgpu.wasm': new Response(new ReadableStream({
            start(controller) { stream = controller; },
        })),
        'compute_worker.js': signal => new Promise((resolve, reject) => {
            release = () => resolve(new Response(runtime['compute_worker.js']));
            signal.addEventListener('abort', () => reject(new Error('aborted')));
        }),
    }, {
        setTimeout(fn, delay) {
            assert.equal(delay, 60000);
            timers.add(fn);
            return fn;
        },
        clearTimeout: fn => timers.delete(fn),
    });
    await tick();
    const [initial] = timers;
    assert.equal(timers.size, 1);
    stream.enqueue(runtime['nodehammer-wgpu.wasm']);
    await tick();
    assert.equal(timers.size, 1);
    assert.ok(!timers.has(initial));
    stream.close();
    release();
    const { staged, finishes } = await result;
    assert.deepEqual(finishes, [0]);
    assert.deepEqual(staged['nodehammer-wgpu.wasm'], runtime['nodehammer-wgpu.wasm']);
    assert.equal(timers.size, 0);
});

test('Publish package reports a batch stall without blaming a queued file', async () => {
    const timers = new Set();
    const pending = signal => new Promise((resolve, reject) => {
        signal.addEventListener('abort', () => reject(new Error('aborted')));
    });
    const result = publishRuntime({
        'compute_worker.js': pending,
        'nodehammer-wgpu.wasm': pending,
    }, {
        setTimeout: fn => timers.add(fn) && fn,
        clearTimeout: fn => timers.delete(fn),
    });
    await new Promise(resolve => setImmediate(resolve));
    assert.equal(timers.size, 1);
    for (const timeout of timers) { timeout(); }
    const { staged, finishes } = await result;
    assert.deepEqual(staged, {});
    assert.deepEqual(finishes, ['package download stalled']);
    assert.equal(timers.size, 0);
});

test('A browser download failure is returned to the viewer and releases the URL', () => {
    const body = platform.match(/EM_JS\(int, nh_viewer_download_bytes,[^{]+\{([\s\S]*?)\n\}\);/)[1];
    const download = new vm.Script('(function() {' + body + '})()');
    let removed = false;
    let revoked = false;
    const result = download.runInNewContext({
        filename: 'project.zip', mime: 'application/zip', HEAPU8: new Uint8Array(4),
        data: 0, size: 4, UTF8ToString: value => value, Blob,
        URL: { createObjectURL: () => 'blob:test', revokeObjectURL: () => { revoked = true; } },
        setTimeout: fn => fn(), console: { error() {} },
        document: {
            createElement: () => ({
                style: {}, remove() { removed = true; }, click() { throw new Error('blocked'); },
            }),
            body: { appendChild() {} },
        },
    });
    assert.equal(result, 0);
    assert.ok(removed && revoked);
});

test('Publish package reports the failed file and never stages a partial runtime', async () => {
    const body = value => ({ status: 200, arrayBuffer: async () => Buffer.from(value) });
    for (const [name, response, reason] of [
        ['compute_worker.js', { status: 404 }, 'HTTP 404'],
        ['index.html', new Error('network error'), 'network error'],
        ['nh_runtime.json', { status: 404 }, 'HTTP 404'],
        ['nh_runtime.json', body('{"schema":3,"version":"old"}'), 'incompatible runtime stamp'],
        ['compute_worker.js', body('<!doctype html>'), 'received HTML'],
        ['nodehammer-wgpu.wasm', body('<!doctype html>'), 'invalid WebAssembly'],
        ['nodehammer-gles3.js', body(''), 'empty file'],
        ['nodehammer-compute.wasm', { status: 200, arrayBuffer() { throw new Error('offline'); } }, 'offline'],
    ]) {
        const { staged, finishes } = await publishRuntime({ [name]: response });
        assert.deepEqual(staged, {});
        assert.equal(finishes.length, 1);
        assert.ok(finishes[0].startsWith(name + ': '), finishes[0]);
        assert.ok(finishes[0].includes(reason), finishes[0]);
    }
});

const tick = () => new Promise(resolve => setImmediate(resolve));
const payload = '{"e":{"event number":18446744073709551615}}';
const sequence = '18446744073709551615';
const pending = () => new Promise(() => {});
// Run the actual EM_JS bodies against small browser and Wasm stand-ins.
const idbPlatform = fs.readFileSync(path.join(__dirname, '../../src/viewer/platform_web.cpp'), 'utf8');
const idbOpen = new vm.Script('(function() {' + idbPlatform.match(
    /EM_JS\(void, nh_viewer_idb_open_helper,[^{]+\{([\s\S]*?)\n\}\);/)[1] + '})()');
const idbWrite = new vm.Script(idbPlatform.match(
    /EM_JS\(void, nh_viewer_idb_write,[^{]+\{([\s\S]*?)\n\}\);/)[1]);
const idbRead = new vm.Script(idbPlatform.match(
    /EM_JS\(void, nh_viewer_idb_get,[^{]+\{([\s\S]*?)\n\}\);/)[1]);

test('IndexedDB reconnects after a dropped connection or a failed open', async () => {
    const Module = {};
    const requests = [];
    const indexedDB = { open() {
        const request = { result: {} };
        requests.push(request);
        return request;
    } };
    const open = () => {
        idbOpen.runInNewContext({ Module, indexedDB });
        return Module.__nhIdbOpen;
    };
    const first = open();
    assert.equal(open(), first);
    requests[0].onsuccess();
    const db = await first;
    db.onclose();
    const failed = open();
    requests[1].error = new Error('unavailable');
    requests[1].onerror();
    await assert.rejects(failed, /unavailable/);
    const retry = open();
    requests[2].onsuccess();
    assert.equal(await retry, requests[2].result);
});

test('IndexedDB writes copy the heap and report commit, abort and delete outcomes', async () => {
    const completed = [];
    const heap = new Uint8Array([0, 1, 2]);
    let bytes;
    const store = {
        put(data, key) { assert.equal(key, 'project/default'); bytes = data; },
        delete(key) { assert.equal(key, 'project/default'); bytes = null; },
    };
    const tx = { objectStore: () => store };
    const context = {
        key: 'project/default', UTF8ToString: value => value, HEAPU8: heap, data: 1,
        nh_viewer_idb_open_helper() {}, console: { warn() {} },
        Module: {
            __nhIdbOpen: Promise.resolve({ transaction: () => tx }),
            _nh_viewer_project_blob_saved: (...args) => completed.push(args),
        },
    };
    idbWrite.runInNewContext({ ...context, size: 2, request: 1 });
    heap.fill(0);
    await tick();
    assert.deepEqual([...bytes], [1, 2]);
    assert.deepEqual(completed, []);
    tx.onabort();
    idbWrite.runInNewContext({ ...context, size: 0, request: 2 });
    await tick();
    assert.equal(bytes, null);
    tx.oncomplete();
    assert.deepEqual(completed, [[1, 0], [2, 1]]);
});

test('IndexedDB restore distinguishes an empty slot from unreadable data', async () => {
    for (const [result, fail, success] of [[undefined, false, 1], [undefined, true, 0],
                                          [new Uint8Array(), false, 0]]) {
        const tx = { objectStore: () => ({ get: () => ({ result }) }) };
        const calls = [];
        idbRead.runInNewContext({
            key: 'project/default', UTF8ToString: value => value,
            nh_viewer_idb_open_helper() {}, console: { warn() {} },
            Module: {
                __nhIdbOpen: Promise.resolve({ transaction: () => tx }),
                _nh_viewer_project_blob_loaded: (...args) => calls.push(args),
            },
        });
        await tick();
        if (fail) { tx.onabort(); } else { tx.oncomplete(); }
        await tick();
        assert.deepEqual(calls, [[0, 0, success]]);
    }
});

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

function eventWorker(jobs) {
    return class {
        constructor(url) { assert.equal(url, 'compute_worker.js?events=1'); }
        postMessage(message, transfer) {
            jobs.push({worker: this, message: structuredClone(message, {transfer})});
        }
        terminate() { this.stopped = true; }
    };
}

// Run the shell's actual HTTP client with a fake clock and wasm boundary.
async function liveClient(reply, jobs) {
    const requests = [], calls = [], payloads = [], decoded = [], listeners = {}, timers = new Map();
    const module = {
        ccall(name, result, types, args) {
            calls.push([name, ...args]);
            return 1;
        },
        HEAPU8: new Uint8Array(1024),
        _malloc(size) {
            if (size >= this.HEAPU8.length) this.HEAPU8 = new Uint8Array(size + 1);
            return 1;
        },
        _free() {},
        _nh_live_data(ptr, size) {
            payloads.push(Buffer.from(this.HEAPU8.subarray(ptr, ptr + size)).toString());
        },
        _nh_live_decoded(ptr, size, error) {
            assert.equal(error, 0);
            decoded.push(this.HEAPU8.slice(ptr, ptr + size));
        },
    };
    let generation = 0;
    const page = {
        location: new URL('http://127.0.0.1:8123/'),
        crypto: { randomUUID: () => generation++ ? 'restored-tab' : 'test-tab' },
        addEventListener(name, fn) { listeners[name] = fn; },
        setInterval(fn) { listeners.heartbeat = fn; return 1; },
        clearInterval() { delete listeners.heartbeat; },
        setTimeout(fn, duration) {
            if (duration < 3000) return setImmediate(fn);
            timers.set(fn, duration);
            return fn;
        },
        clearTimeout(fn) { timers.delete(fn); },
        AbortController, ArrayBuffer, URL, Worker: jobs && eventWorker(jobs),
        fetch: async (url, opts) => {
            if (url === '/nh_manifest.json') return pending();
            requests.push({ url, ...opts });
            return reply(url, opts);
        },
    };
    page.window = page;
    script.runInNewContext(page);
    if (jobs) module.createComputeJob = page.createComputeJob;
    page.installEventFiles(module);
    page.startLiveEvents(module);
    await tick();
    return { module, calls, requests, payloads, decoded, listeners, timers, paths: () => requests.map(r => r.url) };
}

test('published event options reach the viewer in embed mode', async () => {
    const events = { source: 'hits.json', worldScale: 0.1, format: 'phoenix', energyScale: 0.001 };
    assert.deepEqual(await viewerOptions('?embed=1', {}, undefined, true, events), {
        embed: true, publishedEvents: true, eventWorldScale: 0.1,
        eventFormat: 'phoenix', eventEnergyScale: 0.001,
    });
});

test('recording, detector scale and republishing follow the chosen archive', async () => {
    const events = { source: 'events.nhe', initialIndex: 2, worldScale: 0.1 };
    const manifest = { archive: 'odd.nhproj', events, optionsOnly: true };
    const same = await shell('?archive=https://example.org/app/odd.nhproj', manifest);
    assert.equal(same.options.publishedEvents, true);
    assert.equal(same.options.eventWorldScale, 0.1);
    assert.equal(same.page.Module.publicationEvents, events);
    const other = await shell('?archive=other.nhproj&eventIndex=2', manifest);
    assert.equal(other.options.archive, 'https://example.org/app/other.nhproj');
    assert.equal(other.options.publishedEvents, undefined);
    assert.equal(other.options.eventWorldScale, undefined);
    assert.equal(other.page.Module.publicationEvents, undefined);
    const scaleOnly = await shell('?archive=other.nhproj', {
        ...manifest, events: { worldScale: 0.1 },
    });
    assert.equal(scaleOnly.options.eventWorldScale, undefined);
});

test('a rejected monitor sample retains a usable Stop while waiting for the next sample', async () => {
    let polls = 0;
    const client = await liveClient(url => {
        if (url !== '/wait-event') return { status: 204 };
        if (++polls > 1) return pending();
        const sample = record('9');
        sample.headers.set('X-NH-Monitor', '1');
        return sample;
    });
    client.module.liveEventAction('failed', 'bad sample');
    await tick();
    client.module.liveEventAction('stop-after-failure');
    await tick();
    assert.deepEqual(client.paths(), ['/wait-event', '/presented', '/wait-event', '/advance']);
    assert.equal(client.requests[3].headers['X-NH-Action'], 'stop');
    assert.equal(client.requests[3].headers['X-NH-Request'], 'request-9');
    assert.equal(client.requests[2].signal.aborted, false);
});

test('Stop after a blocking rejection waits for the failed acknowledgement', async () => {
    let polls = 0, acknowledge;
    const client = await liveClient((url, options) => {
        if (url === '/wait-event') return ++polls <= 2 ? record(String(polls)) : pending();
        if (options.headers['X-NH-Action'] === 'failed') {
            return new Promise(resolve => { acknowledge = resolve; });
        }
        return { status: 204 };
    });
    client.module.liveEventAction('next');
    await tick();
    client.module.liveEventAction('failed', 'bad event');
    client.module.liveEventAction('stop-after-failure');
    await tick();
    assert.equal(client.requests.at(-1).headers['X-NH-Action'], 'failed');
    acknowledge({ status: 204 });
    await tick();
    assert.equal(client.requests.at(-1).url, '/advance');
    assert.equal(client.requests.at(-1).headers['X-NH-Action'], 'stop');
    assert.equal(client.requests.at(-1).headers['X-NH-Request'], 'request-2');
});

test('a monitor acknowledges presentation before automatic advance', async () => {
    let polls = 0, ack;
    const client = await liveClient(url => {
        if (url === '/wait-event') {
            if (++polls > 1) return pending();
            const event = record('8');
            event.headers.set('X-NH-Monitor', '1');
            event.headers.set('X-NH-Format', 'nhe');
            return event;
        }
        if (url === '/presented') return new Promise(resolve => { ack = resolve; });
        return { status: 204 };
    });
    assert.deepEqual(client.calls, [['nh_live_begin', 'job', '8', 'nhe', 1]]);
    client.module.liveEventAction('presented');
    client.module.liveEventAction('next');
    await tick();
    assert.deepEqual(client.paths(), ['/wait-event', '/presented']);
    ack({ status: 204 });
    await tick();
    assert.deepEqual(client.paths(), ['/wait-event', '/presented', '/advance', '/wait-event']);
    assert.equal(client.requests[2].headers['X-NH-Action'], 'next');
});

test('live events preserve bytes and serialize presented before a fast Next', async () => {
    let ack, polls = 0;
    const client = await liveClient(url => {
        if (url === '/wait-event') return ++polls === 1 ? record() : pending();
        if (url === '/presented') return new Promise(resolve => { ack = resolve; });
        return { status: 204 };
    });
    assert.deepEqual(client.calls, [['nh_live_begin', 'job', sequence, 'phoenix', 0]]);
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
        ['nh_live_begin', 'job', '1', 'phoenix', 0], ['nh_live_begin', 'job', '2', 'phoenix', 0],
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
        ['nh_live_control', ''], ['nh_live_begin', 'job', sequence, 'phoenix', 0],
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
    assert.deepEqual(client.calls.at(-1), ['nh_live_begin', 'new-job', '1', 'phoenix', 0]);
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
    assert.deepEqual(client.calls, [['nh_live_begin', 'job', '1', 'phoenix', 0]]);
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
        ['nh_live_begin', 'job', '1', 'phoenix', 0],
        ['nh_live_end', 'job'],
        ['nh_live_begin', 'job2', '1', 'phoenix', 0],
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
        ['nh_live_begin', 'job', '1', 'phoenix', 0], ['nh_live_detach', ''],
        ['nh_live_begin', 'job', '2', 'phoenix', 0],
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

test('a restored live page releases old controls and resumes polling with a fresh ID', async () => {
    const client = await liveClient(() => pending());
    client.listeners.pagehide({ persisted: true });
    client.listeners.pageshow({ persisted: true });
    await tick();
    assert.deepEqual(client.paths(), ['/wait-event', '/disconnect', '/wait-event']);
    assert.deepEqual(client.calls, [['nh_live_detach', ''], ['nh_live_control', '']]);
    assert.equal(client.requests[1].headers['X-NH-Viewer'], 'test-tab');
    assert.equal(client.requests[2].headers['X-NH-Viewer'], 'restored-tab');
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

function eventReader(fetch, browser = {}) {
    const received = [], errors = [], ranges = [];
    const module = {
        HEAPU8: new Uint8Array(4096),
        _malloc(size) {
            if (size >= this.HEAPU8.length) this.HEAPU8 = new Uint8Array(size + 1);
            return 1;
        },
        _free() {},
        ccall(name, type, types, args) {
            if (name === 'nh_events_error') { errors.push(args[1]); return; }
            assert.equal(name, 'nh_events_receive');
            const [request, token, size, key, ordinal, ptr, length, , published, decoded] = args;
            received.push({request, token, size, key, ordinal, published, decoded,
                bytes: Buffer.from(this.HEAPU8.subarray(ptr, ptr+length))});
        },
    };
    const page = { location: new URL('http://localhost/'), URL, AbortController, ArrayBuffer, ...browser,
        fetch: (url, opts) => {
            if (url === '/nh_manifest.json') return pending();
            ranges.push(opts.headers?.Range);
            return fetch(url,opts);
        } };
    page.window = page;
    script.runInNewContext(page);
    module.createComputeJob = page.createComputeJob;
    page.installEventFiles(module);
    return { module, received, errors, ranges };
}

function recordingTail(offset) {
    const tail = Buffer.alloc(36);
    tail.write('NHI1NHT1');
    tail.writeBigUInt64LE(BigInt(offset),12);
    tail.writeBigUInt64LE(4n,20);
    return tail;
}

const recordingUrl = new URL('https://example.org/run.nhe');

// Compressible events can have tiny stored records and large decoded payloads.
function largeEvent(id) {
    const record = Buffer.alloc(40, id);
    record.write('NHE1');
    record.writeBigUInt64LE(1048576n, 16);
    return record;
}

function liveRecord(bytes = largeEvent(1), token = 'attempt') {
    const event = record();
    event.headers.set('X-NH-Format', 'nhe');
    event.headers.set('X-NH-Request', token);
    event.headers.set('X-NH-Monitor', '1');
    // Both the magic and the decoded length straddle network chunks.
    const chunks = [bytes.subarray(0, 2), bytes.subarray(2, 20), bytes.subarray(20)];
    event.body.getReader = () => ({ async read() {
        return chunks.length ? {value: chunks.shift()} : {done: true};
    } });
    return event;
}

function replyEvent({worker, message}, data = {buffer: new ArrayBuffer(1048576)}) {
    worker.onmessage({data: {nh: 'event', request: message.request, ...data}});
}

// Both the job watchdog and idle eviction use 30 seconds. A pending
// /wait-event has its own 15 second deadline.
const workerTimers = client => [...client.timers].filter(([, ms]) => ms === 30000).map(([fn]) => fn);

test('live NHE waits for presentation and keeps producer identity separate from worker IDs', async () => {
    const jobs = [];
    let polls = 0;
    const client = await liveClient(url => {
        if (url === '/wait-event') return ++polls === 1 ? liveRecord() : pending();
        return { status: 204 };
    }, jobs);
    assert.deepEqual(client.calls, [['nh_live_begin', 'job', sequence, 'nhe', 1]]);
    assert.equal(jobs.length, 1);
    assert.equal(workerTimers(client).length, 1);
    assert.deepEqual(Buffer.from(jobs[0].message.buffer), largeEvent(1));
    assert.equal(jobs[0].message.indexedLength, 0);
    assert.deepEqual(client.payloads, []);
    assert.deepEqual(client.decoded, []);
    replyEvent(jobs[0]);
    await tick();
    assert.equal(client.decoded[0].length, 1048576);
    assert.deepEqual(workerTimers(client), []);
    assert.deepEqual(client.paths(), ['/wait-event']);
    client.module.liveEventAction('next');
    await tick();
    assert.deepEqual(client.paths(), ['/wait-event', '/presented', '/advance', '/wait-event']);
    assert.deepEqual(workerTimers(client), []);
    for (const {headers} of client.requests.slice(1, 3)) {
        assert.equal(headers['X-NH-Session'], 'job');
        assert.equal(headers['X-NH-Sequence'], sequence);
        assert.equal(headers['X-NH-Request'], 'attempt');
    }
});

test('a live event worker returns to normal idle eviction when its session detaches', async () => {
    for (const exit of ['stop', 'cancelled', 'stop-after-next', 'end', 'replacement',
                        'failed', 'stale', 'disconnect', 'pagehide', 'abort']) {
        const jobs = [];
        let polls = 0;
        const client = await liveClient(url => {
            if (url === '/heartbeat') return exit === 'stale'
                ? {status: 409, headers: new Map([['X-NH-Stale', '1']])} : {status: 503};
            if (url !== '/wait-event') return {status: 204};
            if (++polls === 1) {
                const event = liveRecord();
                event.headers.delete('X-NH-Monitor');
                return event;
            }
            if (polls === 2 && exit === 'end') {
                return {status: 204, headers: new Map([['X-NH-Ended', 'job']])};
            }
            if (polls === 2 && exit === 'replacement') {
                const next = record();
                next.headers.set('X-NH-Session', 'other');
                return next;
            }
            return pending();
        }, jobs);
        replyEvent(jobs[0]);
        await tick();
        assert.deepEqual(workerTimers(client), [], exit);
        if (exit === 'pagehide') client.listeners.pagehide();
        else if (exit === 'abort') client.module.onAbort();
        else if (exit === 'stale' || exit === 'disconnect') await client.listeners.heartbeat();
        else if (exit === 'end' || exit === 'replacement' || exit === 'stop-after-next') {
            client.module.liveEventAction('next');
            await tick();
            if (exit === 'stop-after-next') client.module.liveEventAction(exit);
        } else client.module.liveEventAction(exit);
        await tick();
        const timers = workerTimers(client);
        assert.equal(timers.length, 1, exit);
        timers[0]();
        assert.ok(jobs[0].worker.stopped, exit);
    }
});

test('waiting for the first live delivery never retains a file worker', async () => {
    const jobs = [];
    const client = await liveClient(() => pending(), jobs);
    assert.deepEqual(jobs, []);
    const file = client.module.openEventFile(new Blob([largeEvent(1)]), 5);
    await tick();
    replyEvent(jobs[0]);
    await file;
    const [evict] = workerTimers(client);
    evict();
    assert.ok(jobs[0].worker.stopped);
});

test('failed decoded allocation rejects only the live step and keeps a monitor attached', async () => {
    const jobs = [];
    let polls = 0;
    const client = await liveClient(url => {
        if (url !== '/wait-event') return {status: 204};
        return ++polls <= 2 ? liveRecord(largeEvent(polls), 'attempt-' + polls) : pending();
    }, jobs);
    const allocate = client.module._malloc;
    client.module._malloc = () => 0;
    replyEvent(jobs[0]);
    await tick();
    const message = 'Cannot allocate decoded event buffer';
    assert.deepEqual(client.calls.at(-1), ['nh_live_decoded', 0, 0, message]);
    assert.deepEqual(client.payloads, []);
    assert.deepEqual(client.decoded, []);
    client.module._malloc = allocate;
    client.module.liveEventAction('failed', message);
    await tick();
    assert.deepEqual(client.paths(), ['/wait-event', '/presented', '/wait-event']);
    assert.equal(client.requests[1].headers['X-NH-Action'], 'failed');
    assert.equal(client.requests[1].headers['X-NH-Request'], 'attempt-1');
    assert.equal(client.requests[1].body, message);
    assert.equal(jobs[1].worker, jobs[0].worker);
    assert.equal(workerTimers(client).length, 1);
    replyEvent(jobs[1]);
    await tick();
    assert.equal(client.decoded.length, 1);
    assert.deepEqual(workerTimers(client), []);
});

test('a live delivery shares the event worker without displacing a pending file read', async () => {
    const jobs = [];
    let deliver;
    const client = await liveClient(() => new Promise(resolve => { deliver = resolve; }), jobs);
    const open = id => client.module.openEventFile(new Blob([largeEvent(id)]), id);
    const superseded = open(1);
    await tick();
    const latest = open(2);
    await tick();
    deliver(liveRecord(largeEvent(3)));
    await tick();
    assert.equal(jobs.length, 1);
    replyEvent(jobs[0]);
    assert.deepEqual(Buffer.from(jobs[1].message.buffer), largeEvent(2));
    replyEvent(jobs[1]);
    assert.deepEqual(Buffer.from(jobs[2].message.buffer), largeEvent(3));
    assert.equal(jobs[2].worker, jobs[0].worker);
    assert.notEqual(jobs[2].message.request, jobs[1].message.request);
    replyEvent(jobs[2]);
    await Promise.all([superseded, latest]);
    await tick();
    const files = client.calls.filter(([name]) => name === 'nh_events_receive');
    assert.deepEqual(files.map(call => call[1]), [2]);
    assert.equal(client.decoded.length, 1);
});

test('Stop during live decode ignores late payloads and errors', async () => {
    for (const reply of [undefined, {nh: 'event-error', message: 'stale'}]) {
        let polls = 0;
        const jobs = [];
        const client = await liveClient(url => {
            if (url === '/wait-event') return ++polls === 1 ? liveRecord() : pending();
            return { status: 204 };
        }, jobs);
        client.module.liveEventAction('stop');
        await tick();
        replyEvent(jobs[0], reply);
        await tick();
        assert.deepEqual(client.paths(), ['/wait-event', '/advance', '/wait-event']);
        assert.equal(client.requests[1].headers['X-NH-Action'], 'stop');
        assert.deepEqual(client.payloads, []);
        assert.deepEqual(client.decoded, []);
        assert.equal(client.calls.length, 1);
    }
});

test('a stale live decode cannot install into a retry of the same sequence', async () => {
    const jobs = [];
    let polls = 0;
    const client = await liveClient(url => {
        if (url === '/heartbeat') return { status: 409, headers: new Map([['X-NH-Stale', '1']]) };
        return liveRecord(largeEvent(++polls), 'attempt-' + polls);
    }, jobs);
    await client.listeners.heartbeat();
    await tick();
    assert.equal(polls, 2);
    assert.equal(jobs.length, 1);
    replyEvent(jobs[0]);
    assert.deepEqual(Buffer.from(jobs[1].message.buffer), largeEvent(2));
    replyEvent(jobs[0], {nh: 'event-error', message: 'stale'});
    await tick();
    assert.deepEqual(client.decoded, []);
    assert.deepEqual(client.payloads, []);
    replyEvent(jobs[1], {nh: 'event-error', message: 'Bad checksum'});
    await tick();
    assert.deepEqual(client.calls.at(-1), ['nh_live_decoded', 0, 0, 'Bad checksum']);
    assert.deepEqual(client.payloads, []);
    assert.deepEqual(client.paths(), ['/wait-event', '/heartbeat', '/wait-event']);
});

test('live NHE preserves the original chunks for fallback and skips small records', async () => {
    for (const path of ['disabled', 'crash', 'small', 'text']) {
        const bytes = largeEvent(1);
        if (path === 'small') bytes.writeBigUInt64LE(128n, 16);
        const jobs = [];
        const event = liveRecord(bytes);
        if (path === 'text') event.headers.set('X-NH-Format', 'phoenix');
        const client = await liveClient(() => event, path === 'disabled' ? undefined : jobs);
        if (path === 'crash') {
            jobs[0].worker.onerror();
            await tick();
        } else {
            assert.equal(jobs.length, 0);
        }
        assert.deepEqual(client.decoded, []);
        assert.deepEqual(client.payloads, [bytes.toString()]);
    }
});

function workerReader() {
    const jobs = [], timers = new Set();
    const file = Buffer.concat([largeEvent(1), largeEvent(2), recordingTail(80)]);
    const client = eventReader(async () => new Response(file), {
        Worker: eventWorker(jobs),
        setTimeout(fn) { timers.add(fn); return fn; },
        clearTimeout(fn) { timers.delete(fn); },
    });
    return {...client, jobs, timers};
}

test('NHE worker receives one indexed record and leaves the read window reusable', async () => {
    const {module, jobs, received, errors, ranges, timers} = workerReader();
    await module.openEventFile(recordingUrl, 1);
    const {token} = received[0];
    for (const id of [1, 2]) {
        const request = id === 1 ? 2 : -1;
        const seek = module.seekEvent(token, request, (id-1)*40, 40, id === 1 ? 80 : 40, -1);
        await tick();
        const {worker, message} = jobs.at(-1);
        assert.equal(message.indexedLength, 40);
        assert.equal(message.checksum >>> 0, 0xffffffff);
        assert.deepEqual(Buffer.from(message.buffer), largeEvent(id));
        worker.onmessage({data: {nh: 'event-error', request: 99, message: 'stale'}});
        worker.onmessage({data: {nh: 'event', request: message.request, buffer: new ArrayBuffer(1048576)}});
        await seek;
        assert.equal(received.at(-1).request, request);
        assert.equal(received.at(-1).decoded, 1);
        assert.equal(received.at(-1).published, 1);
        assert.equal(received.at(-1).bytes.length, 1048576);
    }
    assert.equal(jobs[0].worker, jobs[1].worker);
    assert.equal(timers.size, 1);
    [...timers][0]();
    assert.ok(jobs[1].worker.stopped);
    assert.deepEqual(ranges, ['bytes=-32']);
    assert.deepEqual(errors, []);
});

test('rapid seeks keep only the latest waiter and corruption never retries inline', async () => {
    const {module, jobs, received, errors} = workerReader();
    await module.openEventFile(recordingUrl, 1);
    const {token} = received[0];
    const seek = request => module.seekEvent(token, request, 0, 40, 40, 123);
    const first = seek(2);
    await tick();
    const second = seek(3);
    await tick();
    const third = seek(4);
    await tick();
    assert.equal(jobs.length, 1);
    replyEvent(jobs[0], {nh: 'event-error', message: 'Superseded'});
    assert.equal(jobs.length, 2);
    assert.notEqual(jobs[1].message.request, jobs[0].message.request);
    assert.equal(jobs[0].worker, jobs[1].worker);
    replyEvent(jobs[1], {nh: 'event-error', message: 'Bad checksum'});
    await Promise.all([first, second, third]);
    const last = seek(5);
    await tick();
    module.releaseEvents(token);
    await last;
    replyEvent(jobs[2]);
    await tick();
    assert.deepEqual(received.map(r => r.request), [1]);
    assert.deepEqual(errors, ['Bad checksum']);
});

test('worker boot failure or timeout falls back once and preserves the standalone record', async () => {
    for (const failure of ['error', 'timeout', 'fatal']) {
        const {module, jobs, timers, received, errors} = workerReader();
        const file = new Blob([largeEvent(1)]);
        const load = module.openEventFile(file, 1, 'key', '0');
        await tick();
        assert.equal(jobs[0].message.indexedLength, 0);
        if (failure === 'error') jobs[0].worker.onerror();
        if (failure === 'timeout') [...timers][0]();
        if (failure === 'fatal') jobs[0].worker.onmessage({data: {nh: 'error', fatal: true}});
        await load;
        await module.openEventFile(file, 2);
        assert.deepEqual(errors, []);
        assert.equal(jobs.length, 1);
        assert.equal(received[0].key, 'key');
        assert.equal(received[0].published, 0);
        assert.deepEqual(received.map(r => r.decoded), [0, 0]);
        assert.deepEqual(received[0].bytes, largeEvent(1));
    }
});

test('a failed worker falls back only for the latest queued seek', async () => {
    const {module, jobs, received, errors} = workerReader();
    await module.openEventFile(recordingUrl, 1);
    const {token} = received[0];
    const old = module.seekEvent(token, 2, 0, 40, 80, 123);
    await tick();
    const latest = module.seekEvent(token, 3, 40, 40, 40, 456);
    await tick();
    jobs[0].worker.onerror();
    await Promise.all([old, latest]);
    assert.deepEqual(errors, []);
    assert.equal(jobs.length, 1);
    assert.deepEqual(received.map(r => r.request), [1, 3]);
    assert.equal(received[1].decoded, 0);
    assert.deepEqual(received[1].bytes, largeEvent(2));
});

test('small records bypass the event worker', async () => {
    const {module, jobs, received} = workerReader();
    const record = largeEvent(1);
    record.writeBigUInt64LE(32n, 16);
    await module.openEventFile(new Blob([record]), 2);
    assert.equal(jobs.length, 0);
    assert.equal(received[0].decoded, 0);
    assert.deepEqual(received[0].bytes, record);
});

test('NHE fetches only footer, index and requested range above 4 GiB', async () => {
    const offset = 2 ** 32 + 3;
    const tail = recordingTail(offset);
    const slices = [[offset+4,tail.subarray(4)], [offset,tail.subarray(0,4)], [offset-3,Buffer.from('abc')]];
    const {module, received, errors, ranges} = eventReader(async (url,opts) => {
        const [start, bytes] = slices.shift();
        if (start <= offset) assert.equal(opts.headers['If-Range'],'"version-1"');
        return new Response(bytes,{status:206,headers:{ETag:'"version-1"',
            'Content-Range':'bytes '+start+'-'+(start+bytes.length-1)+'/'+(offset+36)}});
    });
    await module.openEventFile(recordingUrl,1,'r/e','');
    assert.deepEqual(errors,[]);
    assert.deepEqual(received[0].bytes,tail);
    assert.equal(received[0].key,'r/e');
    await module.seekEvent(received[0].token,2,offset-3,3);
    assert.deepEqual(ranges,['bytes=-32','bytes=4294967299-4294967302','bytes=4294967296-4294967298']);
    assert.equal(received[1].bytes.toString(),'abc');
    assert.equal(received[1].published, 1);
    module.releaseEvents(received[0].token);
    await module.seekEvent(received[0].token,3,offset-3,3);
    assert.equal(ranges.length,3);
});

test('a contiguous range serves adjacent seeks without another file read', async () => {
    const file = new Blob([Buffer.from('abcdefghi'), recordingTail(9)]);
    const slices = [];
    const source = { size: file.size, slice(start, end) {
        slices.push([start, end]);
        return file.slice(start, end);
    } };
    const {module, received, errors} = eventReader(() => pending());
    await module.openEventFile(source, 1);
    const {token} = received[0];
    await module.seekEvent(token, 2, 0, 3, 9);
    await module.seekEvent(token, 3, 3, 3, 6);
    await module.seekEvent(token, 4, 6, 3);
    assert.deepEqual(errors, []);
    assert.deepEqual(slices, [[13,45],[9,13],[0,9]]);
    assert.deepEqual(received.slice(1).map(item => item.bytes.toString()), ['abc','def','ghi']);
});

test('NHE reads local File slices and a bounded full response from small static hosts', async () => {
    const file = Buffer.concat([Buffer.from('abc'),recordingTail(3)]);
    for (const local of [false,true]) {
        const {module,received,errors,ranges} = eventReader(async () => new Response(file));
        await module.openEventFile(local ? new Blob([file]) : recordingUrl,3,'','1');
        assert.deepEqual(errors,[]);
        assert.equal(received[0].ordinal,'1');
        await module.seekEvent(received[0].token,4,0,3);
        assert.equal(received[1].bytes.toString(),'abc');
        assert.equal(received[1].published, local ? 0 : 1);
        assert.equal(ranges.length,local ? 0 : 1);
    }
});

test('only published JSON and raw records can supply a shared event index', async () => {
    const raw = Buffer.alloc(40);
    raw.write('NHE1');
    const {module, received, errors} = eventReader(async url =>
        new Response(url.pathname.endsWith('.json') ? '{"e":{}}' : raw));
    await module.openEventFile(new URL('https://example.org/run.json'), 1);
    await module.openEventFile(recordingUrl, 2);
    await module.openEventFile(new Blob([raw]), 3);
    assert.deepEqual(errors, []);
    assert.deepEqual(received.map(r => r.published), [1, 1, 0]);
});

test('NHE refuses changed ranges, truncated data, excessive fallback and bad bounds', async () => {
    const tail = recordingTail(3);
    for (const bad of [
        new Response(tail.subarray(4),{status:206,headers:{'Content-Range':'bytes 0-31/39'}}),
        new Response(tail.subarray(5),{status:206,headers:{'Content-Range':'bytes 7-38/39'}}),
        new Response(tail,{headers:{'Content-Length':1e9}}),
        new Response(recordingTail(2**54)),
    ]) {
        const {module,received,errors} = eventReader(async () => bad);
        await module.openEventFile(recordingUrl,4);
        assert.equal(received.length,0);
        assert.equal(errors.length,1);
    }
});

test('a later event request invalidates an out-of-order local read', async () => {
    const {module,received} = eventReader(async () => new Response('{"new":{}}'));
    let release;
    const slow = {size:36, slice:() => ({arrayBuffer:() => new Promise(resolve => { release = resolve; })})};
    const old = module.openEventFile(slow,6);
    await module.openEventFile(new URL('https://example.org/run.json'),7);
    release(new Uint8Array(32).buffer);
    await tick();
    if (release) release(new Uint8Array(36).buffer);
    await old;
    assert.deepEqual(received.map(r=>r.request),[7]);
});

// Run the geometry EM_JS bridge with the real shell. The fake workers only
// supply the browser transport, including detaching transferred buffers.
const sceneBridge = fs.readFileSync(
    path.join(__dirname, '../../src/viewer/scene_build_job_web_worker.cpp'), 'utf8');
function workerFunction(name, args = '') {
    const body = sceneBridge.match(new RegExp(
        'EM_JS\\(\\w+, nh_worker_' + name + ',[^{]+\\{([\\s\\S]*?)\\n\\}\\);'))[1];
    return new vm.Script('(function(' + args + ') {' + body + '})');
}
const createGeometry = workerFunction('create');
const postGeometry = workerFunction('post',
    'epoch,scene_ptr,scene_len,config_toml,has_wedge,start_deg,end_deg,margin');
const resetGeometry = workerFunction('reset');

function computePage(query = '', { blockWorker, compact = false, malloc = () => 32 } = {}) {
    const workers = [], events = [];
    class Worker {
        constructor(url) {
            if (blockWorker) throw new Error('Worker blocked by policy');
            this.url = url;
            this.messages = [];
            workers.push(this);
        }
        postMessage(message, transfer) {
            this.messages.push(structuredClone(message, {transfer}));
        }
        reply(data) { this.onmessage({data}); }
        terminate() { this.stopped = true; }
    }
    const heap = new Uint8Array(1048576 + 64);
    const page = vm.createContext({
        Worker, location: new URL('http://localhost/' + query), URL, URLSearchParams,
        AbortController, ArrayBuffer, navigator: {}, console: { log() {}, error() {} }, fetch: pending,
        setTimeout() {}, clearTimeout() {}, setInterval() {}, clearInterval() {},
        addEventListener() {}, matchMedia: () => ({ matches: compact }),
        document: {
            getElementById: () => ({style: {}, addEventListener() {}, removeAttribute() {}}),
            createElement: () => ({}),
            body: {appendChild() {}},
        },
        HEAPU8: heap, _malloc: malloc, UTF8ToString: value => value,
    });
    page.window = page.top = page;
    script.runInContext(page);
    page.boot({});
    const module = page.Module;
    Object.assign(module, {
        HEAPU8: heap, _malloc: page._malloc, _free() {},
        ccall(name, type, types, args) {
            if (name === 'nh_viewer_start') return 0;
            assert.equal(name, 'nh_events_receive');
            events.push({request: args[0], decoded: args[9]});
        },
    });
    module.onRuntimeInitialized();
    return {module, heap, workers, events, create: createGeometry.runInContext(page),
        post: postGeometry.runInContext(page), reset: resetGeometry.runInContext(page)};
}

test('geometry progress, result and cached wedge rebuild survive concurrent NHE decoding', async () => {
    const {module, heap, workers, events, create, post, reset} = computePage();
    assert.equal(typeof module.createComputeJob, 'function');
    assert.equal(create(), 1);
    heap.set([7, 8, 9], 4);
    post(11, 4, 3, 'config', 0, 0, 0, 0);
    const load = module.openEventFile(new Blob([largeEvent(1)]), 11);
    await tick();
    assert.deepEqual(workers.map(w => w.url), ['compute_worker.js', 'compute_worker.js?events=1']);
    const [geometry, replay] = workers;
    const build = geometry.messages[0];
    assert.equal(build.nh, 'build');
    assert.equal(build.epoch, 11);
    assert.equal(build.configToml, 'config');
    assert.deepEqual([...new Uint8Array(build.sceneBytes)], [7, 8, 9]);
    assert.deepEqual([...heap.slice(4, 7)], [7, 8, 9]);
    assert.equal(replay.messages[0].nh, 'event');

    geometry.reply({nh: 'progress', phase: 3, processed: 4, total: 15});
    replay.reply({nh: 'event', request: replay.messages[0].request, buffer: new ArrayBuffer(1048576)});
    await load;
    assert.deepEqual(events, [{request: 11, decoded: 1}]);
    const state = module.__nhWorker;
    geometry.reply({nh: 'result', epoch: 10, buffer: Uint8Array.of(9).buffer});
    assert.deepEqual([state.status, state.phase, state.processed, state.total], [1, 3, 4, 15]);
    geometry.reply({nh: 'result', epoch: 11, buffer: Uint8Array.of(1, 2).buffer});
    assert.deepEqual([state.status, state.resultPtr, state.resultLen], [2, 32, 2]);
    assert.deepEqual([...heap.slice(32, 34)], [1, 2]);
    reset();
    assert.deepEqual([state.status, state.resultPtr, state.resultLen], [0, 0, 0]);

    post(11, 0, 0, 0, 1, 30, 75, 2);
    assert.deepEqual(geometry.messages[1], {
        nh: 'build', epoch: 11, wedge: {startDeg: 30, endDeg: 75, margin: 2},
    });
    assert.deepEqual([state.processed, state.total], [0, 0]);
    assert.equal(replay.messages.length, 1);
    geometry.reply({nh: 'result', epoch: 11, buffer: Uint8Array.of(3).buffer});
    assert.equal(state.status, 2);
    assert.equal(heap[state.resultPtr], 3);
});

test('geometry content errors stay recoverable, worker failure requests fallback', () => {
    for (const failure of ['boot', 'crash']) {
        const {module, workers, create, post, reset} = computePage();
        assert.equal(create(), 1);
        const geometry = workers[0], state = module.__nhWorker;
        if (failure === 'boot') {
            geometry.reply({nh: 'error', fatal: true, message: 'Load failed'});
        } else {
            post(1, 4, 3, 'invalid', 0, 0, 0, 0);
            geometry.reply({nh: 'error', message: 'Invalid configuration'});
            assert.equal(state.status, 3);
            assert.equal(state.error, 'Invalid configuration');
            assert.ok(!state.fatal);
            reset();
            post(2, 4, 3, 'corrected', 0, 0, 0, 0);
            assert.equal(state.status, 1);
            assert.equal(geometry.messages.length, 2);
            geometry.onerror({message: 'Worker crashed'});
        }
        assert.ok(state.fatal);
        assert.equal(state.status, 3);
        assert.ok(geometry.stopped);
    }
});

test('geometry and NHE share device policy, overrides and fallback for blocked workers', async () => {
    for (const [query, options] of [
        ['?compute=main', {}], ['?compute=Cooperative', {}], ['', { compact: true }],
        ['', { blockWorker: true }],
    ]) {
        const {module, workers, events, create} = computePage(query, options);
        assert.equal(create(), 0);
        await module.openEventFile(new Blob([largeEvent(1)]), 5);
        assert.deepEqual(events, [{request: 5, decoded: 0}]);
        assert.deepEqual(workers, []);
    }
    const {create, workers} = computePage('?compute=worker', { compact: true });
    assert.equal(create(), 1);
    assert.equal(workers.length, 1);
});

test('geometry worker releases its heap before falling back on result allocation failure', () => {
    const {module, workers, create, post} = computePage('', { malloc: () => 0 });
    assert.equal(create(), 1);
    post(1, 4, 3, 'config', 0, 0, 0, 0);
    workers[0].reply({nh: 'result', epoch: 1, buffer: Uint8Array.of(1, 2).buffer});
    assert.ok(workers[0].stopped);
    assert.ok(module.__nhWorker.fatal);
    assert.match(module.__nhWorker.error, /out of memory/);
});

test('picker and drop decisions defer reading event files and keep private NHE indexed', async () => {
    const calls = [];
    const heap = new Uint8Array(64);
    const listeners = {};
    const Module = {
        HEAPU8: heap, _malloc: () => 8, _free() {},
        ccall(name, type, types, args) {
            calls.push([name, ...args]);
            if (name === 'nh_viewer_offer_event_file') return args[0].endsWith('.nhe');
            if (name === 'nh_events_begin') return 42;
        },
        openEventFile(file, request) { calls.push(['indexed', file.name, request]); },
    };
    const context = { Module, Uint8Array, setTimeout,
        window: { addEventListener(type, callback) { listeners[type] = callback; } } };
    const bridge = (name, params = '') => {
        const body = platform.match(new RegExp(
            'EM_JS\\(\\w+, nh_viewer_' + name + ',[^{]+\\{([\\s\\S]*?)\\n\\}\\);'))[1];
        return vm.runInNewContext('(function(' + params + '){' + body + '})', context);
    };
    bridge('install_event_files')();
    const drop = bridge('offer_drop', 'index');
    const read = bridge('read_choice', 'token,project');
    const release = bridge('release_choice', 'token');
    const file = { name: 'private.nhe', size: 3, async arrayBuffer() {
        calls.push(['full read']);
        return new Uint8Array([1, 2, 3]).buffer;
    } };
    listeners.drop({ dataTransfer: { files: [file, { name: 'geometry.nhb' }] } });
    assert.equal(drop(0), 1);
    assert.equal(drop(1), 0);
    assert.equal(Module.__nhPendingFiles.size, 1);
    const token = calls[0][2];
    assert.deepEqual(calls, [
        ['nh_viewer_offer_event_file', 'private.nhe', token],
        ['nh_viewer_offer_event_file', 'geometry.nhb', token + 1],
    ]);
    calls.length = 0;
    read(token, 0);
    release(token);
    assert.deepEqual(calls, [['nh_events_begin', 0], ['indexed', 'private.nhe', 42]]);
    assert.equal(Module.__nhPendingFiles.size, 0);
    calls.length = 0;
    assert.ok(Module.__nhOfferEventFile(file));
    const approved = calls.pop()[2];
    read(approved, 7);
    release(approved);
    await new Promise(resolve => setImmediate(resolve));
    assert.deepEqual(calls, [['full read'], ['nh_viewer_add_event_file', 7, 'private.nhe', 8, 3]]);
    assert.deepEqual([...heap.slice(8, 11)], [1, 2, 3]);
    assert.equal(Module.__nhPendingFiles.size, 0);
});

test('Republish preserves only original presentation settings and excludes session state', async () => {
    const site = {
        archive: 'detector.nhproj', lock: false, title: 'Detector display',
        defaults: { cameraYaw: 12, pbr: true, cull: 'force-on', background: 'abcdef',
                    eventIndex: 1, liveEvents: true, event: 'private-key', session: 'secret',
                    cameraPitch: '/local/file', cameraProjection: 'https://host/secret' },
        optionsOnly: true,
    };
    const { page } = await shell('?lock=1&cameraYaw=99&background=sky', site);
    const view = JSON.parse(JSON.stringify(page.Module.publicationView));
    assert.deepEqual(view, {
        lock: false, title: 'Detector display', omitted: true,
        defaults: { cameraYaw: 12, pbr: true, cull: 'force-on', background: 'abcdef' },
    });
    const replaced = await shell('?archive=other.nhproj', site);
    assert.equal(replaced.page.Module.publicationView, undefined);
    const sensitive = await shell('', { ...site, title: 'https://host/app?secret=local' });
    assert.equal(sensitive.page.Module.publicationView.title, undefined);
    assert.equal(sensitive.page.Module.publicationView.omitted, true);
});
