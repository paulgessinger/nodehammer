// Exercise the real shell up to nh_viewer_start, without loading a GPU runtime.
const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const { test } = require('node:test');
const vm = require('node:vm');

const html = fs.readFileSync(path.join(__dirname, '../../web/index.html'), 'utf8');
const script = new vm.Script(html.match(/<script>([\s\S]*?)<\/script>/)[1]);

async function viewerOptions(query, defaults = {}) {
    let options;
    const page = {
        location: new URL('https://example.org/app/' + query),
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
