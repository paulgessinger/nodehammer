#include <algorithm>
#include <charconv>
#include <cmath>
#include <limits>
#include <stdexcept>
#include <viewer/app.hpp>
#include <viewer/archive_project_fs.hpp>
#include <viewer/event_file.hpp>
#include <viewer/event_source.hpp>
#include <viewer/platform.hpp>
#include <viewer/project_fs.hpp>
#include <viewer/publisher.hpp>
#include <viewer/web_touch_input.hpp>
#include <viewer/zip_working_set.hpp>
#include <web/publication.hpp>
#include <web/runtime_locator.hpp>

#include <emscripten/emscripten.h>
#include <imgui.h>
#include <nlohmann/json.hpp>
#include <sokol_app.h>

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <print>
#include <span>
#include <string>
#include <utility>
#include <vector>

// The EM_JS bodies below go through Closure in the Release link, which renames
// every unquoted property. Anything reached off `Module` is therefore written
// quoted, without exception -- exports, runtime methods, host-set props and our
// own `__nh*` scratch alike -- because the runtime publishes them under their
// literal names and Closure preserves only the quoted side. Bare `HEAPU8` /
// `_malloc` (the module-scope bindings) are fine: Closure renames those
// consistently. scripts/check_em_js_closure.py enforces this.

// clang-format off
EM_JS(void, nh_viewer_commit_url_state, (const char *state_query, const char *managed_keys), {
    var url = new URL(window.location.href);
    var p = url.searchParams;
    var keys = UTF8ToString(managed_keys).split(',');
    for (var i = 0; i < keys.length; ++i) {
        if (keys[i]) {
            p.delete(keys[i]);
        }
    }

    var state = new URLSearchParams(UTF8ToString(state_query));
    // Retain a deep link while it loads. Once installed, the ordinal
    // replaces the key and disambiguates recordings with duplicate keys.
    if (state.has('eventIndex')) {
        p.delete('event');
    }
    state.forEach(function(value, key) { p.set(key, value); });

    history.replaceState(null, "", url);
});

EM_JS(char *, nh_viewer_load_persistent_text, (const char *key), {
    try {
        var storageKey = "nodehammer.viewer." + UTF8ToString(key);
        var value = window.localStorage.getItem(storageKey);
        if (value === null) {
            return 0;
        }
        var len = lengthBytesUTF8(value) + 1;
        var ptr = _malloc(len);
        stringToUTF8(value, ptr, len);
        return ptr;
    } catch (e) {
        console.warn("nodehammer: failed to load persistent text", e);
        return 0;
    }
});

EM_JS(void, nh_viewer_save_persistent_text, (const char *key, const char *bytes), {
    try {
        var storageKey = "nodehammer.viewer." + UTF8ToString(key);
        window.localStorage.setItem(storageKey, UTF8ToString(bytes));
    } catch (e) {
        console.warn("nodehammer: failed to save persistent text", e);
    }
});

EM_JS(void, nh_viewer_open_url, (const char *url), {
    var u = UTF8ToString(url);
    if (!u) {
        return;
    }
    window.open(u, "_blank", "noopener,noreferrer");
});

// Trigger a browser download of `size` bytes at `data` under `filename` with MIME
// type `mime`. Copies the bytes out of the wasm heap (it can move/detach) into a
// Blob, then clicks a transient <a download>. Used by the PNG screenshot export
// and the archive "Download" persistence path.
EM_JS(int, nh_viewer_download_bytes,
      (const char *filename, const char *mime, const uint8_t *data, int size), {
    var url, a;
    try {
        // Blob takes its own copy synchronously. A second full-sized copy
        // can exhaust memory for a ZIP containing all three wasm bundles.
        var blob = new Blob([HEAPU8.subarray(data, data + size)], { type: UTF8ToString(mime) });
        url = URL.createObjectURL(blob);
        a = document.createElement("a");
        a.href = url;
        a.download = UTF8ToString(filename);
        a.style.display = "none";
        document.body.appendChild(a);
        a.click();
        return 1;
    } catch (error) {
        console.error('Could not start download', error);
        return 0;
    } finally {
        if (a) { a.remove(); }
        if (url) { setTimeout(function() { URL.revokeObjectURL(url); }, 1000); }
    }
});
// clang-format on

// Keep transactions on one connection. A queued clear or replacement must
// run after an older save even when the previous write has not committed.
// clang-format off
EM_JS(void, nh_viewer_idb_open_helper, (), {
    if (Module['__nhIdbOpen']) { return; }
    var opening = new Promise(function(resolve, reject) {
        var req = indexedDB.open('nodehammer', 1);
        req.onupgradeneeded = function() {
            if (!req.result.objectStoreNames.contains('blobs')) {
                req.result.createObjectStore('blobs');
            }
        };
        req.onsuccess = function() {
            var db = req.result;
            if (Module['__nhIdbOpen'] !== opening) { db.close(); return; }
            db.onversionchange = function() { db.close(); forget(); };
            db.onclose = forget;
            resolve(db);
        };
        req.onerror = function() { reject(req.error); };
        req.onblocked = function() { reject(new Error('Browser storage is busy')); };
    });
    function forget() {
        if (Module['__nhIdbOpen'] === opening) { Module['__nhIdbOpen'] = null; }
    }
    Module['__nhIdbOpen'] = opening;
    opening.catch(forget);
});

EM_JS(void, nh_viewer_idb_get, (const char *key), {
    var k = UTF8ToString(key);
    nh_viewer_idb_open_helper();
    Module['__nhIdbOpen'].then(function(db) {
        return new Promise(function(resolve, reject) {
            var tx = db.transaction('blobs', 'readonly');
            var req = tx.objectStore('blobs').get(k);
            tx.oncomplete = function() { resolve(req.result); };
            tx.onabort = function() { reject(tx.error); };
        });
    }).then(function(val) {
        if (val === undefined) {
            Module['_nh_viewer_project_blob_loaded'](0, 0, 1);
            return;
        }
        var bytes = new Uint8Array(val);
        if (!bytes.length) { throw new Error('Empty project data'); }
        var ptr = Module['_malloc'](bytes.length);
        if (!ptr) { throw new Error('Could not allocate project data'); }
        try {
            Module['HEAPU8'].set(bytes, ptr);
            Module['_nh_viewer_project_blob_loaded'](ptr, bytes.length, 1);
        } finally {
            Module['_free'](ptr);
        }
    }).catch(function(e) {
        console.warn('nodehammer: IDB get failed', e);
        Module['_nh_viewer_project_blob_loaded'](0, 0, 0);
    });
});

EM_JS(void, nh_viewer_idb_write,
      (const char *key, const uint8_t *data, int size, uint32_t request), {
    var k = UTF8ToString(key);
    function failed(error) {
        console.warn('nodehammer: IDB update failed', error);
        Module['_nh_viewer_project_blob_saved'](request, 0);
    }
    try {
        // Copy before returning to C++. Empty input explicitly clears the slot.
        var copy = size ? HEAPU8.slice(data, data + size) : null;
        nh_viewer_idb_open_helper();
        Module['__nhIdbOpen'].then(function(db) {
            var tx = db.transaction('blobs', 'readwrite');
            var store = tx.objectStore('blobs');
            if (copy) { store.put(copy, k); }
            else { store.delete(k); }
            tx.oncomplete = function() { Module['_nh_viewer_project_blob_saved'](request, 1); };
            tx.onabort = function() { failed(tx.error); };
        }).catch(failed);
    } catch (error) {
        failed(error);
    }
});
// clang-format on

// The single IDB key for the current application-mode project (single-document
// now; a named multi-document switcher would key per name — §12 R6).
static constexpr const char *kProjectBlobKey = "project/default";

// The startup sidecar belongs to the site, independent of URL overrides or
// subsequent event selections. Only show the basename, never a URL or query.
// clang-format off
EM_JS(char *, nh_viewer_publication_settings, (), {
    var events = Module['publicationEvents'] || {};
    var source = events['source'];
    var name = "";
    if (source) {
        try {
            name = new URL(source, window.location.href).pathname.split('/').pop();
        } catch (e) {
            name = "Unavailable recording";
        }
    }
    var settings = JSON.stringify({
        'view': Module['publicationView'],
        'source': name, 'worldScale': events['worldScale'],
        'initialEvent': events['initialEvent'], 'initialIndex': events['initialIndex'],
        'format': events['format'], 'energyScale': events['energyScale']
    });
    var size = lengthBytesUTF8(settings) + 1;
    var ptr = _malloc(size);
    if (ptr) { stringToUTF8(settings, ptr, size); }
    return ptr;
});

EM_JS(void, nh_viewer_choose_publish_file, (uint32_t request), {
    var input = document.createElement('input');
    input.type = 'file';
    input.accept = '.nhe,.json';
    input.hidden = true;
    input.addEventListener('cancel', function() { input.remove(); });
    input.addEventListener('change', function() {
        var file = input.files[0];
        input.remove();
        if (!file) { return; }
        var error = "";
        var name = file.name.toLowerCase();
        if (!name.endsWith('.nhe') && !name.endsWith('.json')) {
            error = 'Choose an indexed .nhe recording or a .json event map.';
        } else if (file.size > 64 * 1024 * 1024) {
            error = 'For files over 64 MiB use Publish on desktop or nodehammer project publish.';
        }
        if (Module['ccall']('nh_viewer_publish_file', 'number', ['number','string','string'],
                            [request, file.name, error])) {
            Module['__nhPublishFile'] = error ? null : file;
        }
    });
    document.body.appendChild(input);
    input.click();
});

EM_JS(void, nh_viewer_clear_publish_file, (), { Module['__nhPublishFile'] = null; });

// Compose one batch from the viewer runtime and, only on explicit request,
// an external recording. An empty key asks C++ to validate and name that file.
EM_JS(void, nh_viewer_publish_fetch_runtime,
      (const char *files, int schema, int include_recording, int reuse_published), {
    var path = window.location.pathname;
    var base = path.slice(0, path.lastIndexOf('/') + 1);
    var names = JSON.parse(UTF8ToString(files));
    if (include_recording) { names.push(""); }
    var batch = new AbortController(), timer, stalled = false;
    // Browsers can queue requests behind a large Wasm download. Give the
    // entire batch one minute without progress before offering a retry.
    function progress() {
        if (batch.signal.aborted) { return; }
        clearTimeout(timer);
        timer = setTimeout(function() {
            stalled = true;
            batch.abort();
        }, 60000);
    }
    progress();
    // Keep callbacks out of the individual fetches. A failed batch may have
    // outstanding requests by the time the user starts another publication.
    Promise.all(names.map(async function(name) {
        try {
            var limit = 64 * 1024 * 1024;
            var tooLarge = 'For files over 64 MiB use Publish on desktop or nodehammer project publish.';
            var target = base + name;
            if (!name) {
                if (!reuse_published) {
                    var file = Module['__nhPublishFile'];
                    if (!file) { throw new Error('Choose a recording first'); }
                    if (file.size > limit) { throw new Error(tooLarge); }
                    return new Uint8Array(await file.arrayBuffer());
                }
                target = new URL(Module['publicationEvents']['source'], window.location.href);
                if (target.origin !== window.location.origin) {
                    throw new Error('Choose a local copy of the external recording');
                }
            }
            var response = await fetch(target, { cache: 'no-store', signal: batch.signal });
            if (response.status !== 200) { throw new Error('HTTP ' + response.status); }
            progress();
            if (!name) {
                if (Number(response.headers.get('Content-Length')) > limit) {
                    throw new Error(tooLarge);
                }
                if (!response.body || typeof TransformStream === 'undefined') {
                    throw new Error('Browser cannot stream the recording. Choose a local copy.');
                }
            }
            if (response.body && typeof TransformStream !== 'undefined') {
                var total = 0;
                response = new Response(response.body.pipeThrough(new TransformStream({
                    transform: function(chunk, sink) {
                        total += chunk.byteLength;
                        if (!name && total > limit) { throw new Error(tooLarge); }
                        if (chunk.byteLength) { progress(); }
                        sink.enqueue(chunk);
                    }
                })));
            }
            var bytes = new Uint8Array(await response.arrayBuffer());
            if (!bytes.length) { throw new Error('empty file'); }
            progress();
            if (name === 'nh_runtime.json') {
                var stamp = JSON.parse(new TextDecoder().decode(bytes));
                if (stamp['schema'] !== schema || typeof stamp['version'] !== 'string') {
                    throw new Error('incompatible runtime stamp');
                }
            }
            // Some static hosts return their HTML fallback with HTTP 200.
            if (name.endsWith('.js') &&
                new TextDecoder().decode(bytes.subarray(0, 256)).trimStart().startsWith('<')) {
                throw new Error('expected JavaScript, received HTML');
            }
            if (name.endsWith('.wasm') &&
                (bytes.length < 8 || new DataView(bytes.buffer).getUint32(0) !== 0x0061736d)) {
                throw new Error('invalid WebAssembly module');
            }
            return bytes;
        } catch (error) {
            if (stalled) { throw new Error('package download stalled'); }
            throw new Error((name || 'Recording') + ': ' + (error instanceof Error ? error.message : String(error)));
        }
    })).then(function(results) {
        results.forEach(function(bytes, i) {
            var ptr = Module['_malloc'](bytes.length);
            if (!ptr) { throw new Error('out of memory copying ' + names[i]); }
            try {
                Module['HEAPU8'].set(bytes, ptr);
                Module['ccall']('nh_viewer_publish_add_file', null,
                                ['string', 'number', 'number'], [names[i], ptr, bytes.length]);
            } finally {
                Module['_free'](ptr);
            }
        });
        Module['_nh_viewer_publish_finalize'](0);
    }).catch(function(error) {
        batch.abort();
        Module['ccall']('nh_viewer_publish_finalize', null, ['string'],
                        [error instanceof Error ? error.message : String(error)]);
    }).finally(function() {
        clearTimeout(timer);
    });
});
// clang-format on

// clang-format off
// Keep a browser File alive while ImGui asks what to do. In particular, avoid
// copying a whole NHE recording to Wasm merely to offer indexed private replay.
EM_JS(void, nh_viewer_install_event_files, (), {
    var files = new Map();
    var next = 0;
    Module['__nhPendingFiles'] = files;
    Module['__nhOfferEventFile'] = function(file) {
        var token = ++next;
        files.set(token, file);
        if (Module['ccall']('nh_viewer_offer_event_file', 'number',
                            ['string', 'number'], [file.name, token])) {
            return true;
        }
        files.delete(token);
        return false;
    };
    // Sokol dispatches the drop synchronously. Its public async file API only
    // offers full-file reads, so retain the original File during dispatch.
    window.addEventListener('drop', function(event) {
        if (!event.dataTransfer) { return; }
        var dropped = Array.from(event.dataTransfer.files);
        Module['__nhDroppedFiles'] = dropped;
        setTimeout(function() {
            if (Module['__nhDroppedFiles'] === dropped) { Module['__nhDroppedFiles'] = null; }
        }, 0);
    }, true);
    Module['__nhReadEventFile'] = async function(file, project) {
        var request = 0;
        if (!project) {
            request = Module['ccall']('nh_events_begin', 'number', ['number'], [0]);
            if (file.name.toLowerCase().endsWith('.nhe') && Module['openEventFile']) {
                Module['openEventFile'](file, request);
                return;
            }
        }
        var bytes, ptr = 0;
        try {
            // Avoid truncating a large file size at the wasm32 allocation boundary.
            if (file.size > 0x7fffffff) { throw new RangeError(); }
            bytes = new Uint8Array(await file.arrayBuffer());
            ptr = Module['_malloc'](bytes.length || 1);
            if (ptr) { Module['HEAPU8'].set(bytes, ptr); }
        } catch (error) {
            if (ptr) { Module['_free'](ptr); }
            ptr = 0;
        }
        try {
            if (project) {
                Module['ccall']('nh_viewer_add_event_file', null,
                    ['number', 'string', 'number', 'number'],
                    [project, file.name, ptr, ptr ? bytes.length : 0]);
            } else {
                Module['_nh_viewer_event_file'](request, ptr, ptr ? bytes.length : 0);
            }
        } finally {
            if (ptr) { Module['_free'](ptr); }
        }
    };
});

EM_JS(int, nh_viewer_offer_drop, (int index), {
    var files = Module['__nhDroppedFiles'];
    return files && files[index] && Module['__nhOfferEventFile'](files[index]) ? 1 : 0;
});

EM_JS(void, nh_viewer_read_choice, (uint32_t token, uint32_t project), {
    Module['__nhReadEventFile'](Module['__nhPendingFiles'].get(token), project);
});

EM_JS(void, nh_viewer_release_choice, (uint32_t token), {
    Module['__nhPendingFiles'].delete(token);
});

EM_JS(void, nh_viewer_install_window_observers, (uintptr_t handle), {
    if (Module['__nhWindowObserversInstalled']) {
        return;
    }
    Module['__nhWindowObserversInstalled'] = true;

    var canvas = Module['canvas'] || document.getElementById('canvas');
    if (!canvas) {
        return;
    }

    var dragDepth = 0;
    function fileLike(ev) {
        var types = ev.dataTransfer && ev.dataTransfer.types;
        if (!types) return false;
        for (var i = 0; i < types.length; ++i) {
            if (types[i] === 'Files') return true;
        }
        return false;
    }
    function fileCount(ev) {
        var items = ev.dataTransfer && ev.dataTransfer.items;
        return items ? items.length : 0;
    }
    function setDrag(active, ev) {
        Module['_nh_viewer_platform_set_drag_hover'](
            handle,
            active ? 1 : 0,
            ev ? ev.clientX : 0,
            ev ? ev.clientY : 0,
            ev ? fileCount(ev) : 0,
            ev && fileLike(ev) ? 1 : 0);
    }
    function onDragEnter(ev) {
        ++dragDepth;
        setDrag(true, ev);
    }
    function onDragOver(ev) {
        if (fileLike(ev)) {
            ev.preventDefault();
        }
        setDrag(true, ev);
    }
    function onDragLeave(ev) {
        dragDepth = Math.max(0, dragDepth - 1);
        if (dragDepth === 0) {
            setDrag(false, ev);
        }
    }
    function onDrop(ev) {
        dragDepth = 0;
        setDrag(false, ev);
    }
    canvas.addEventListener('dragenter', onDragEnter);
    canvas.addEventListener('dragover', onDragOver);
    canvas.addEventListener('dragleave', onDragLeave);
    canvas.addEventListener('drop', onDrop);
    window.addEventListener('blur', function(ev) {
        dragDepth = 0;
        setDrag(false, ev);
    });
    // Persist on the way out. beforeunload is not fired reliably (bfcache, mobile
    // Safari/Chrome), so also flush on pagehide and on visibilitychange→hidden —
    // the latter is the most dependable "app is going away" signal. The viewer
    // state (root selection, UI) is written to localStorage synchronously, so it
    // survives even when the async IDB working-set flush doesn't complete.
    function nhPersistOnExit(event) {
        var unsaved = Module['_nh_viewer_save_persistent_state']();
        if (unsaved && event && event.type === 'beforeunload') {
            event.preventDefault();
            event.returnValue = true;
        }
    }
    window.addEventListener('beforeunload', nhPersistOnExit);
    window.addEventListener('pagehide', nhPersistOnExit);
    document.addEventListener('visibilitychange', function() {
        if (document.visibilityState === 'hidden') {
            nhPersistOnExit();
        }
    });

    // Sokol reports touchscreen contacts directly. Safari also sends gesture
    // events for the same pinch. Only forward standalone trackpad gestures.
    var touching = false;
    function contacts(ev) { touching = ev.touches.length > 0; }
    canvas.addEventListener('touchstart', contacts, { passive: true });
    canvas.addEventListener('touchend', contacts, { passive: true });
    canvas.addEventListener('touchcancel', contacts, { passive: true });
    window.addEventListener('blur', function() { touching = false; });
    var gestureScale = 1.0;
    function pushPinch(type, scaleDelta, ev) {
        if (touching) {
            return;
        }
        Module['_nh_viewer_platform_push_pinch'](
            handle,
            type, scaleDelta,
            ev ? ev.clientX : 0,
            ev ? ev.clientY : 0,
            ev ? ((ev.shiftKey ? 1 : 0) | (ev.ctrlKey ? 2 : 0) | (ev.altKey ? 4 : 0) | (ev.metaKey ? 8 : 0)) : 0);
    }
    canvas.addEventListener('wheel', function(ev) {
        if (!(ev.ctrlKey || ev.metaKey)) {
            return;
        }
        ev.preventDefault();
        pushPinch(1, Math.exp(-ev.deltaY * 0.01), ev);
    }, { passive: false });
    canvas.addEventListener('gesturestart', function(ev) {
        gestureScale = ev.scale || 1.0;
        ev.preventDefault();
        pushPinch(0, 1.0, ev);
    }, { passive: false });
    canvas.addEventListener('gesturechange', function(ev) {
        var next = ev.scale || gestureScale;
        var delta = gestureScale !== 0 ? next / gestureScale : 1.0;
        gestureScale = next;
        ev.preventDefault();
        pushPinch(1, delta, ev);
    }, { passive: false });
    canvas.addEventListener('gestureend', function(ev) {
        ev.preventDefault();
        pushPinch(2, 1.0, ev);
    }, { passive: false });
});

EM_JS(int, nh_viewer_prefers_compact, (), {
    return Module['compactDevice'] && Module['compactDevice'].matches ? 1 : 0;
});

EM_JS(void, nh_viewer_safe_area, (float *out), {
    var insets = Module['safeAreaInsets'];
    if (insets && insets.length === 4) HEAPF32.set(insets, out >>> 2);
});

EM_JS(int, nh_viewer_reduced_motion, (), {
    return window.matchMedia('(prefers-reduced-motion: reduce)').matches ? 1 : 0;
});

EM_JS(void, nh_viewer_startup_status, (const char *message), {
    if (Module['onViewerStatus']) { Module['onViewerStatus'](UTF8ToString(message)); }
});

#if defined(SOKOL_WGPU)
EM_JS_DEPS(nh_viewer_device, "$WebGPU");
EM_JS(void, nh_viewer_watch_device, (const void *device), {
    if (Module['onWebGPUDevice']) { Module['onWebGPUDevice'](WebGPU.getJsObject(device)); }
});
#endif
// clang-format on

// Open a transient <input type=file multiple> picker. After the user
// selects N files, we wait until every FileReader has resolved (Promise.all)
// and then push the whole batch through the C exports as one gesture:
//   begin → add × N → end
// Matches the drop-event model on the C side: one source per user gesture,
// installed on the App only once all bytes have landed. Filenames are
// UTF-8-encoded via TextEncoder to avoid depending on emscripten's
// stringToNewUTF8 helper being in EXPORTED_RUNTIME_METHODS.
// clang-format off
EM_JS(void, nh_viewer_open_file_picker, (), {
    var input = document.createElement('input');
    input.type = 'file';
    input.multiple = true;
    input.accept = '.nhproj,.toml,.lua,.nhb,.zst,.gltf,.glb,.gdml,.root,.fb,.json,.xml,.nhe';
    input.style.display = 'none';
    input.addEventListener(
        'change', async function(ev) {
            var files = Array.from(ev.target.files).filter(function(file) {
                return !Module['__nhOfferEventFile'](file);
            });
            document.body.removeChild(input);
            if (files.length === 0) {
                return;
            }
            var buffers = await Promise.all(files.map(function(f) { return f.arrayBuffer(); }));
            var handle = Module['_nh_viewer_begin_upload_batch']();
            var enc = new TextEncoder();
            for (var i = 0; i < files.length; ++i) {
                var bytes = new Uint8Array(buffers[i]);
                var size = bytes.length;
                var data_ptr = Module['_malloc'](size);
                Module['HEAPU8'].set(bytes, data_ptr);

                var name_utf8 = enc.encode(files[i].name);
                var name_ptr = Module['_malloc'](name_utf8.length + 1);
                Module['HEAPU8'].set(name_utf8, name_ptr);
                Module['HEAPU8'][name_ptr + name_utf8.length] = 0;

                Module['_nh_viewer_add_upload'](handle, name_ptr, data_ptr, size);

                Module['_free'](name_ptr);
                Module['_free'](data_ptr);
            }
            Module['_nh_viewer_end_upload_batch'](handle);
        });
    document.body.appendChild(input);
    input.click();
});
// clang-format on

EM_JS(void, nh_seek_event,
      (uint32_t token, uint32_t request, double offset, uint32_t length, uint32_t span,
       uint32_t checksum),
      { Module['seekEvent'](token, request, offset, length, span, checksum); });

EM_JS(void, nh_release_events, (uint32_t token), { Module['releaseEvents'](token); });

// A local event overlay bypasses both the project upload batch and IndexedDB.
// Carry the request ID across the asynchronous read, even for an error.
// clang-format off
EM_JS(void, nh_viewer_open_event_picker, (), {
    var input = document.createElement('input');
    input.type = 'file';
    input.accept = '.json,.nhe,.xml';
    input.hidden = true;
    input.addEventListener('cancel', function() { input.remove(); });
    input.addEventListener('change', async function() {
        var file = input.files[0];
        input.remove();
        if (!file) {
            return;
        }
        Module['__nhReadEventFile'](file, 0);
    });
    document.body.appendChild(input);
    input.click();
});
// clang-format on

// Open a single `.nhproj` archive as a whole project. A transient
// `<input type=file accept=.nhproj>` (dispatched inline off the click gesture),
// then the archive bytes are pushed to C++ via `nh_viewer_open_archive`, which
// calls `App::openArchiveFromBytes` → a fresh working set (setProject swap).
// clang-format off
EM_JS(void, nh_viewer_open_archive_picker, (), {
    var input = document.createElement('input');
    input.type = 'file';
    input.accept = '.nhproj';
    input.style.display = 'none';
    input.addEventListener(
        'change', async function(ev) {
            var files = Array.from(ev.target.files);
            document.body.removeChild(input);
            if (files.length === 0) {
                return;
            }
            var buffer = await files[0].arrayBuffer();
            var bytes = new Uint8Array(buffer);
            var data_ptr = Module['_malloc'](bytes.length);
            Module['HEAPU8'].set(bytes, data_ptr);
            Module['_nh_viewer_open_archive'](data_ptr, bytes.length);
            Module['_free'](data_ptr);
        });
    document.body.appendChild(input);
    input.click();
});
// clang-format on

namespace nodehammer::viewer::platform {

std::unique_ptr<ProjectFs> makeEmptyBag() {
    // The web "empty project" is a scratch working set (provenance Empty): loose
    // drops accumulate into it with basename-fallback resolve, and application
    // mode persists it to IDB. Opening a `.nhproj` or entering viewer mode swaps
    // in a fresh working set with Local/Remote provenance.
    return std::make_unique<ArchiveProjectFs>(ZipWorkingSet::create(),
                                              ArchiveProjectFs::Provenance::Empty);
}

namespace {

// Per-file fetch context. sokol writes the file's bytes into `buffer` then
// invokes the callback; we transfer ownership via `release()` into
// req.user_data and reclaim with a fresh unique_ptr in the callback. Each
// file's bytes flow straight into the App's long-lived project, so there
// is no per-gesture batch object to refcount — the App owns the project,
// the project lifetime survives any number of in-flight fetches.
struct WebDropCtx {
    std::vector<std::byte> buffer;
    std::string filename;
};

void webDropFetchCallback(const sapp_html5_fetch_response *response) {
    std::unique_ptr<WebDropCtx> ctx{static_cast<WebDropCtx *>(response->user_data)};
    std::println(stderr, "[viewer] drop callback: file='{}' succeeded={} size={}", ctx->filename,
                 response->succeeded, static_cast<std::size_t>(response->data.size));
    if (!response->succeeded) {
        std::println(stderr, "viewer: failed to fetch dropped file '{}'", ctx->filename);
        return;
    }
    auto *app = App::instance();
    if (app == nullptr) {
        std::println(stderr, "[viewer] drop callback: App::instance() is null");
        return;
    }
    if (app->project() == nullptr) {
        std::println(stderr, "[viewer] drop callback: app->project() is null");
        return;
    }
    app->addProjectBytes(ctx->filename,
                         std::span<const std::byte>{ctx->buffer.data(),
                                                    static_cast<std::size_t>(response->data.size)});
}

} // namespace

/// Web platform state. Empty — the browser file picker dispatches
/// inline at button-click time, byte-fetch callbacks for drops route
/// through `App::instance()`, and there are no latches to hold. The
/// `app` back-reference is here for symmetry with the native impl in
/// case future web flows need it (e.g., a setProject call from a JS
/// shim that prefers a typed reference over the singleton).
struct Platform::Impl {
    App &app;
    WindowCustomizationRequest window_request;
    PlatformWindowState window_state;
    std::vector<PlatformGestureEvent> gesture_events;
    WebTouchInput touch;
};

Platform::Platform(App &app) : impl_(std::make_unique<Impl>(app)) {}
Platform::~Platform() = default;

void webStartupStatus(const char *message) { nh_viewer_startup_status(message); }

void Platform::configureWindowDesc(sapp_desc & /*desc*/, const Config & /*cfg*/,
                                   const WindowCustomizationRequest &request) {
    impl_->window_request = request;
}

void Platform::attachWindow(const WindowCustomizationRequest &request) {
    impl_->window_request = request;
    impl_->window_state.drag_hover.supported = request.track_drag_hover;
    impl_->window_state.supports_pinch_gesture = request.track_platform_gestures;
    impl_->window_state.prefers_reduced_motion = nh_viewer_reduced_motion() != 0;
    // Reserve space for UI only. The framebuffer and touch positions stay in
    // the full canvas coordinate system, including during device rotation.
    ImGui::GetPlatformIO().Platform_GetWindowWorkAreaInsets = [](ImGuiViewport *) {
        float edges[4]{};
        nh_viewer_safe_area(edges);
        return ImVec4{edges[0], edges[1], edges[2], edges[3]};
    };
    nh_viewer_install_event_files();
    nh_viewer_install_window_observers(reinterpret_cast<std::uintptr_t>(impl_.get()));
#if defined(SOKOL_WGPU)
    // Observe the device sokol created, independently of its frame loop.
    nh_viewer_watch_device(sapp_get_environment().wgpu.device);
#endif
}

bool Platform::handleWindowEvent(const sapp_event *ev, bool compact) {
    if (ev->type == SAPP_EVENTTYPE_FILES_DROPPED) {
        impl_->window_state.drag_hover.active = false;
    }
    return impl_->touch.handle(*ev, compact);
}

TouchFrame Platform::takeTouchInput() {
    return {impl_->touch.takeMotion(), impl_->touch.takeTap()};
}

bool Platform::touchNavigating() const { return impl_->touch.navigating(); }

void Platform::cancelTouch() { impl_->touch.cancel(); }

void Platform::beginFrameWindowSync() {
    impl_->window_state.prefers_compact_ui = nh_viewer_prefers_compact() != 0;
}

const PlatformWindowState &Platform::windowState() const noexcept { return impl_->window_state; }

std::vector<PlatformGestureEvent> Platform::takeGestureEvents() {
    return std::exchange(impl_->gesture_events, {});
}

bool Platform::hasPendingGestures() const noexcept { return !impl_->gesture_events.empty(); }

void Platform::dispatchDroppedFiles() {
    const int n = sapp_get_num_dropped_files();
    std::println(stderr, "[viewer] dispatchDroppedFiles: n={}", n);
    if (n == 0) {
        return;
    }
    // Bytes land asynchronously through `webDropFetchCallback`, which
    // reaches the App via `App::instance()` — sokol's fetch callbacks
    // are plain C function pointers and outlive any per-gesture
    // context, so we don't try to thread `impl_->app` through them.
    for (int i = 0; i < n; ++i) {
        if (nh_viewer_offer_drop(i)) {
            continue;
        }
        const auto size = sapp_html5_get_dropped_file_size(i);
        auto ctx = std::make_unique<WebDropCtx>();
        ctx->filename = sapp_get_dropped_file_path(i);
        ctx->buffer.resize(static_cast<std::size_t>(size));
        sapp_html5_fetch_request req{};
        req.dropped_file_index = i;
        req.callback = &webDropFetchCallback;
        req.buffer = sapp_range{ctx->buffer.data(), ctx->buffer.size()};
        req.user_data = ctx.release();
        sapp_html5_fetch_dropped_file(&req);
    }
}

std::optional<std::string> Platform::loadPersistentText(const std::string &key) const {
    char *bytes = nh_viewer_load_persistent_text(key.c_str());
    if (bytes == nullptr) {
        return std::nullopt;
    }
    std::string out{bytes};
    std::free(bytes);
    return out;
}

void Platform::savePersistentText(const std::string &key, const std::string &bytes) {
    nh_viewer_save_persistent_text(key.c_str(), bytes.c_str());
}

void Platform::commitUrlState(const std::string &state_query, const std::string &managed_keys) {
    nh_viewer_commit_url_state(state_query.c_str(), managed_keys.c_str());
}

void Platform::openUrl(const std::string &url) { nh_viewer_open_url(url.c_str()); }

std::optional<std::string> Platform::saveExportedImage(const std::string &filename,
                                                       std::span<const std::byte> bytes) {
    if (!nh_viewer_download_bytes(filename.c_str(), "image/png",
                                  reinterpret_cast<const std::uint8_t *>(bytes.data()),
                                  static_cast<int>(bytes.size()))) {
        return std::nullopt;
    }
    return filename;
}

void Platform::downloadArchive(const std::string &filename, std::span<const std::byte> bytes) {
    if (!nh_viewer_download_bytes(filename.c_str(), "application/zip",
                                  reinterpret_cast<const std::uint8_t *>(bytes.data()),
                                  static_cast<int>(bytes.size()))) {
        throw std::runtime_error("Browser could not start the download");
    }
}

void Platform::saveProjectBlob(std::span<const std::byte> bytes, std::uint32_t request) {
    nh_viewer_idb_write(kProjectBlobKey, reinterpret_cast<const std::uint8_t *>(bytes.data()),
                        static_cast<int>(bytes.size()), request);
}

void Platform::loadProjectBlob() { nh_viewer_idb_get(kProjectBlobKey); }

PublishedSite Platform::publishedSite() const {
    std::unique_ptr<char, decltype(&std::free)> raw(nh_viewer_publication_settings(), &std::free);
    PublishedSite site;
    if (!raw) {
        throw std::runtime_error("Could not read the published settings");
    }
    const auto settings = nlohmann::json::parse(raw.get());
    if (settings.contains("view")) {
        const auto &view = settings.at("view");
        site.title = view.value("title", std::string{});
        site.lock = view.value("lock", true);
        site.omitted_settings = view.value("omitted", false);
        if (!view.at("defaults").empty()) {
            site.view_defaults = view.at("defaults").dump();
        }
    }
    auto &result = site.events;
    result.source = settings.at("source").get<std::string>();
    if (settings.contains("worldScale")) {
        result.event_world_scale = settings.at("worldScale").get<double>();
    }
    if (settings.contains("initialIndex")) {
        const auto &index = settings.at("initialIndex");
        if (!index.is_number_unsigned() || index.get<std::uint64_t>() > SIZE_MAX) {
            throw std::runtime_error("Invalid starting event in publication");
        }
        result.event_index = index.get<std::size_t>();
    }
    result.initialEvent = settings.value("initialEvent", std::string{});
    result.event_format = settings.value("format", std::string{"auto"});
    if (settings.contains("energyScale")) {
        result.event_energy_scale = settings.at("energyScale").get<double>();
    }
    return site;
}

void Platform::choosePublishFile(std::uint32_t request) { nh_viewer_choose_publish_file(request); }

void Platform::clearPublishFile() { nh_viewer_clear_publish_file(); }

void Platform::fetchRuntimeForPublish(bool include_recording, bool reuse_published) {
    const auto files = nlohmann::json(web::kRuntimeFiles).dump();
    nh_viewer_publish_fetch_runtime(files.c_str(), web::compiledSchema(), include_recording,
                                    reuse_published);
}

void Platform::openFilePicker() { nh_viewer_open_file_picker(); }
void Platform::openEventPicker() { nh_viewer_open_event_picker(); }
void Platform::openFolderPicker() {} // no folder picker on web today
void Platform::openArchivePicker() { nh_viewer_open_archive_picker(); }
void Platform::saveArchivePicker() {} // web archives persist via downloadArchive
void Platform::drainPickers() {}      // web pickers dispatch inline

void setWebDragHover(Platform::Impl *impl, bool active, float x, float y, int file_count,
                     bool file_like) {
    if (impl == nullptr) {
        return;
    }
    DragHoverState state{};
    state.supported = true;
    state.active = active;
    state.file_like = file_like;
    state.file_count = active ? file_count : 0;
    state.x = x;
    state.y = y;
    impl->window_state.drag_hover = state;
}

void pushWebPinch(Platform::Impl *impl, int type, float scale_delta, float x, float y,
                  uint32_t modifiers) {
    if (impl == nullptr) {
        return;
    }
    PlatformGestureEvent event{};
    switch (type) {
    case 0:
        event.type = GestureType::PinchBegin;
        break;
    case 2:
        event.type = GestureType::PinchEnd;
        break;
    case 3:
        event.type = GestureType::PinchCancel;
        break;
    case 1:
    default:
        event.type = GestureType::PinchUpdate;
        break;
    }
    event.scale_delta = scale_delta > 0.f ? scale_delta : 1.f;
    event.x = x;
    event.y = y;
    event.modifiers = modifiers;
    impl->gesture_events.push_back(event);
}

} // namespace nodehammer::viewer::platform

extern "C" {

EMSCRIPTEN_KEEPALIVE
int nh_viewer_offer_event_file(const char *filename, std::uint32_t token) {
    using namespace nodehammer::viewer;
    auto *app = App::instance();
    if (!app || !filename || !possibleEventFile(filename)) {
        return 0;
    }
    // Cancellation and project replacement also release the pinned File.
    struct Choice {
        std::uint32_t id;
        ~Choice() { nh_viewer_release_choice(id); }
    };
    auto file = std::make_shared<Choice>(token);
    app->offerEventFile(
        filename, [file]() { nh_viewer_read_choice(file->id, 0); },
        [file](std::uint32_t project) { nh_viewer_read_choice(file->id, project); });
    return 1;
}

EMSCRIPTEN_KEEPALIVE
void nh_viewer_add_event_file(std::uint32_t project, const char *filename, const std::uint8_t *data,
                              std::size_t size) {
    if (auto *app = nodehammer::viewer::App::instance()) {
        app->addApprovedEventFile(project, filename, std::as_bytes(std::span{data, size}));
    }
}

EMSCRIPTEN_KEEPALIVE
void *nh_viewer_begin_upload_batch() { return reinterpret_cast<void *>(std::uintptr_t{1}); }

EMSCRIPTEN_KEEPALIVE
void nh_viewer_add_upload(void * /*handle*/, const char *filename, const std::uint8_t *data,
                          std::size_t size) {
    std::println(stderr, "[viewer] nh_viewer_add_upload: filename='{}' size={}",
                 filename != nullptr ? filename : "(null)", size);
    if (filename == nullptr) {
        return;
    }
    auto *app = nodehammer::viewer::App::instance();
    if (app == nullptr) {
        std::println(stderr, "[viewer] nh_viewer_add_upload: App::instance() is null");
        return;
    }
    if (app->project() == nullptr) {
        std::println(stderr, "[viewer] nh_viewer_add_upload: app->project() is null");
        return;
    }
    app->addProjectBytes(filename, std::as_bytes(std::span{data, size}));
}

EMSCRIPTEN_KEEPALIVE
void nh_viewer_end_upload_batch(void * /*handle*/) {
    // No-op: each addBytes already updated the project; the build trigger
    // picks up the new state on the next frame poll.
}

EMSCRIPTEN_KEEPALIVE
std::uint32_t nh_events_begin(bool published) {
    auto *app = nodehammer::viewer::App::instance();
    return app ? app->beginBrowserEvents(published) : 0;
}

EMSCRIPTEN_KEEPALIVE
void nh_events_error(std::uint32_t request, const char *message) {
    if (auto *app = nodehammer::viewer::App::instance()) {
        app->onEventFileError(request, message);
    }
}

EMSCRIPTEN_KEEPALIVE
void nh_events_receive(std::uint32_t request, std::uint32_t token, double total, const char *key,
                       const char *position, const std::uint8_t *data, std::size_t length,
                       std::size_t window, bool published, bool worker_decoded) {
    using namespace nodehammer;
    auto *app = viewer::App::instance();
    if (!app) {
        return;
    }
    try {
        std::optional<std::size_t> ordinal;
        if (position && *position) {
            const auto *end = position + std::strlen(position);
            const auto [ptr, ec] = std::from_chars(position, end, ordinal.emplace());
            if (ec != std::errc{} || ptr != end) {
                throw std::invalid_argument("Invalid event ordinal");
            }
        }
        const auto bytes = std::as_bytes(std::span{data, length});
        if (token) {
            if (!(total >= eventFooterSize && total <= 9007199254740991. &&
                  total == std::floor(total))) {
                throw std::invalid_argument("Unsupported event recording size");
            }
            auto recording = std::make_shared<viewer::BrowserRecording>();
            recording->published = published;
            auto keep =
                std::shared_ptr<void>(nullptr, [token](void *) { nh_release_events(token); });
            recording->fetch = [token, keep, window](std::uint32_t id,
                                                     std::span<const EventIndexEntry> entries) {
                // Optional lookahead keeps only stored bytes, validated one
                // record at a time. Never expand a large single request.
                const auto &entry = entries.front();
                auto length = entry.length;
                for (const auto &candidate :
                     entries.first(std::min(entries.size(), std::clamp<std::size_t>(window, 1, 8)))
                         .subspan(1)) {
                    if (length + candidate.length > (16u << 20)) {
                        break;
                    }
                    length += candidate.length;
                }
                nh_seek_event(token, id, static_cast<double>(entry.offset),
                              static_cast<std::uint32_t>(entry.length),
                              static_cast<std::uint32_t>(length), entry.checksum);
            };
            recording->index = decodeEventIndex(bytes, static_cast<std::uint64_t>(total));
            app->onEventIndex(request, std::move(recording), key, ordinal);
        } else {
            app->onPublishedEvent(request, bytes, key, ordinal, total < 0, published,
                                  worker_decoded);
        }
    } catch (const std::exception &error) {
        if (token) {
            nh_release_events(token);
        }
        app->onEventFileError(request, error.what());
    }
}

EMSCRIPTEN_KEEPALIVE
void nh_viewer_event_file(std::uint32_t request_id, const std::uint8_t *data, std::size_t size) {
    auto *app = nodehammer::viewer::App::instance();
    if (app == nullptr) {
        return;
    }
    if (data == nullptr) {
        app->onEventFileError(request_id, "Cannot read the event file into memory");
    } else if (size == 0) {
        app->onEventFileError(request_id, "The event file is empty");
    } else {
        app->onEventFile(request_id, std::as_bytes(std::span{data, size}));
    }
}

EMSCRIPTEN_KEEPALIVE
void nh_viewer_open_archive(const std::uint8_t *data, std::size_t size) {
    auto *app = nodehammer::viewer::App::instance();
    if (app == nullptr || data == nullptr) {
        std::println(stderr, "[viewer] nh_viewer_open_archive: no app / null data");
        return;
    }
    app->openArchiveFromBytes(std::as_bytes(std::span{data, size}));
}

EMSCRIPTEN_KEEPALIVE
int nh_viewer_publish_file(std::uint32_t request, const char *name, const char *error) {
    auto *app = nodehammer::viewer::App::instance();
    return app && name && error && app->publisher().onPublishFile(request, name, error);
}

EMSCRIPTEN_KEEPALIVE
void nh_viewer_publish_add_file(const char *name, const std::uint8_t *data, std::size_t size) {
    auto *app = nodehammer::viewer::App::instance();
    if (app == nullptr || name == nullptr) {
        return;
    }
    app->publisher().addPackageFile(name, std::as_bytes(std::span{data, size}));
}

EMSCRIPTEN_KEEPALIVE
void nh_viewer_publish_finalize(const char *error) {
    auto *app = nodehammer::viewer::App::instance();
    if (app != nullptr) {
        app->publisher().finalizePackage(error ? error : "");
    }
}

EMSCRIPTEN_KEEPALIVE
void nh_viewer_platform_set_drag_hover(std::uintptr_t handle, int active, float x, float y,
                                       int file_count, int file_like) {
    auto *impl = reinterpret_cast<nodehammer::viewer::platform::Platform::Impl *>(handle);
    nodehammer::viewer::platform::setWebDragHover(impl, active != 0, x, y, file_count,
                                                  file_like != 0);
}

EMSCRIPTEN_KEEPALIVE
void nh_viewer_platform_push_pinch(std::uintptr_t handle, int type, float scale_delta, float x,
                                   float y, std::uint32_t modifiers) {
    auto *impl = reinterpret_cast<nodehammer::viewer::platform::Platform::Impl *>(handle);
    nodehammer::viewer::platform::pushWebPinch(impl, type, scale_delta, x, y, modifiers);
}

EMSCRIPTEN_KEEPALIVE
int nh_viewer_save_persistent_state() {
    auto *app = nodehammer::viewer::App::instance();
    if (app == nullptr) {
        return 0;
    }
    app->savePersistentState();
    return app->flushWebProjectPersistence() ? 1 : 0;
}

EMSCRIPTEN_KEEPALIVE
void nh_viewer_project_blob_loaded(const std::uint8_t *data, std::size_t size, int success) {
    if (auto *app = nodehammer::viewer::App::instance()) {
        app->onProjectBlobLoaded(std::as_bytes(std::span{data, size}), success != 0);
    }
}

EMSCRIPTEN_KEEPALIVE
void nh_viewer_project_blob_saved(std::uint32_t request, int success) {
    if (auto *app = nodehammer::viewer::App::instance()) {
        app->onProjectBlobSaved(request, success != 0);
    }
}

} // extern "C"
