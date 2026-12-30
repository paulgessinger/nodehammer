# Viewer project + edit + save strategy

This document describes the target interaction model for the viewer's project
system, and connects that model to the existing
[`ProjectFs`](../src/viewer/project_fs.hpp) abstraction —
including which capabilities exist today, which need additions to (or
simplifications of) the base interface, and which are best expressed as new
concrete backends or decorators.

The [event workflow](project-event-workflow.md) applies these modes
to private recordings, bundled examples and published runs. A native action for
opening a publication in Viewer mode remains future work.

---

## 0. The model: the archive is the project

Steps 1–7 (§12) established the pieces; step 7 made `ArchiveProjectFs`
cross-platform. That changed the ground truth and the model was **reshaped**
around a single thesis:

> **The archive is the universal project unit.** One `ZipWorkingSet` is the thing
> you *author* (edit / curate / drop files into) and the thing you *publish*
> (serialize → host → share). Authoring and publishing are the same object flowing
> two directions.

This collapses the old separate **URL / bag / archive** web modes into one
working-set substrate. **Filesystem** stays a distinct mode (a native live folder,
its own source of truth). The old per-key URL "manifest" collapses into a thin
**sidecar** that points at an archive.

### Vocabulary (used throughout the rest of this doc)

This table is the canonical definition; the README carries a condensed copy for
readers who never open this document — keep the two in sync when a term changes.

| Term | Meaning |
|---|---|
| **Working set** | the live editable `ZipWorkingSet` that *is* the project (web always; native archive mode). |
| **Archive** | a serialized **`.nhproj`** (ZIP container; PK magic intact) of a working set — the portable, publishable content unit. No `.zip` projects, no legacy formats. |
| **Project manifest** | root `nodehammer.toml` *inside* the archive: `[project]` (entry keys and units), `[events]` (optional example) and `[view]` (initial steer). Makes an archive self-describing on every platform. |
| **Sidecar** | the `nh_manifest.json` next to `index.html` (already fetched by convention on load; 404 → app mode). Points at archive(s) + carries deployment presentation (lock, steer overrides). |
| **Steer** (view-state) | camera / angle-cut / rotation / toggles / selected-archive — the ephemeral per-link layer that lives in the URL query. |
| **Provenance** | `Empty \| Local(name) \| Remote(url)` — where the working set came from; drives persistence + posture. |
| **Package** | the self-contained deployable folder emitted by "Publish". |

### Two web postures (same wasm binary, branch on sidecar presence)

- **Application mode** (no sidecar): empty start, editable, native-like; the working
  set **auto-persists to IndexedDB** and restores on reload.
- **Viewer mode** (sidecar present): fetch the archive, present it, **content
  locked**, **re-fetched from source on reload** (IDB is *not* restored over it).
  Steer stays live and is committed to the URL so a link reproduces the exact screen.

App mode is *your document* (persists); viewer mode is *a publication* (reloads from
source). Content-lock is a sidecar (deployment) property; **view/steer is never
frozen**. The only viewer→app bridge is explicit: Save-as-archive downloads the
`.nhproj`, which you open in app mode — there is **no in-place fork-to-edit**.

---

## 1. Where we are today

Steps 1–7 and the core functionality of R1–R5 in §12 have shipped.
Native and web viewers open and save `.nhproj` archives. The web app
restores a single project from IndexedDB. Published viewers load the
archive named by the sidecar. The web viewer and the native CLI can both
publish a self-contained site (§6.6).

The per-file editor, conflict handling and related UI in §§3–11 are
proposals. R6 defers switching between named projects and sharing a
hosted runtime between published sites. The native viewer restores one
loose-file project on an ordinary launch (§11).

### Initial implementation

- Step 1: `DirNode::children` is gone; backends maintain per-directory
  caches keyed by `generation()`; the App's tree panel recurses via
  `project_->list(node.key)`.
- Step 2: `OpenedFile::bytes` is now a `ByteBuffer` (refcounted handle
  over a `shared_ptr<const vector<byte>>`); `FilesystemProjectFs` reads
  fresh from disk on every `resolve()` (no in-memory byte cache); archive
  entries share cached vectors by reference.
  `BuildSession` holds `ByteBuffer`s, dropping the immediate-copy
  protection it used to need.
- Step 3: `NativeBagProjectFs` wraps an inner `FilesystemProjectFs`.
  It writes each drop atomically, bumps `generation()` and warns on
  basename collision. See §12 step 3 for storage and recovery.
- Step 4: `WatchedFilesystemProjectFs` decorates `FilesystemProjectFs`
  and watches the mount root via wtr.watcher (Conan); a debounced
  on-disk change calls `inner->rescan()`, bumping `generation()` so the
  existing build path re-walks. Opening a folder enables the watcher.
  A [CLI mount](../src/cli/cmd_viewer_native.cpp) at a common ancestor of
  the config and geometry can span a large tree and skips the watcher.
  See §12 step 4 for the threading/safety details.

### Existing `ProjectFs` surface (relevant parts)

```
poll() / status() / errorMessage() / name() / warnings()
planAddPath / planAddBytes / addPath / addBytes        // user-gesture ingestion
resolve(key) -> {Ready | Pending | Missing | Error}    // byte access
generation()                                           // cache-invalidation gate
list(dir) -> span<DirNode>                             // hierarchy snapshot
rescan()                                               // force re-walk
```

See the [backend table](#6-mapping-each-mode-to-backends) for the current
implementations and their storage.

### Decoration discipline (already documented)

The base header explicitly anticipates wrappers:

> Wrapping is an atomic swap at the App layer:
> `app.setProject(std::make_unique<Wrapper>(std::move(impl_->project_)))`.
> Inner heap objects survive the swap intact …

This is the lever for everything below. **WatchedFilesystemProjectFs** and
graduation paths fit cleanly as decorators or as new concrete backends
consumed via the same interface — no API churn at the App boundary.

### App-side state already wired

- [`App::setProject`](../src/viewer/app.cpp) clears root keys + session state
  and accepts any new `unique_ptr<ProjectFs>`. This is where every mode
  transition lands.
- [`BuildSession`](../src/viewer/build_session.hpp) reads
  `generation()` and re-walks on bump or `force_walk`. Any mutation that
  bumps `generation()` (write-through to disk, watcher reload, archive
  remount) already flows through the existing rebuild path.
- The newly hoisted polling loop in `App::Impl::onFrame` runs the
  pipeline regardless of whether a scene is loaded, so file additions and
  edits drive a rebuild even after the first scene renders.
- A platform persistent-text primitive is in place:
  [`Platform::loadPersistentText` / `savePersistentText`](../src/viewer/platform.hpp)
  store small TOML/ini blobs under the config dir on native
  (`sago::getConfigHome()/nodehammer/<key>`) and in browser
  `localStorage` on web. [`app_state.{hpp,cpp}`](../src/viewer/app_state.cpp)
  uses it to round-trip `ViewerConfigState` (panel visibility,
  cull/cut/PBR toggles, **camera**) to TOML — loaded on startup, flushed
  on quit; on web the same state is also mirrored into the URL query
  string via `Platform::commitUrlState`. The native loose-file project
  keeps its own root selection alongside its content.

---

## 2. Core principles

1. **Bytes always flow through the project FS.** Drops, edits, and saves
   all go through `ProjectFs`. The build session and the editor each
   manage the lifetime of their own consumed bytes (build session copies
   into the build job; editor copies into its text buffer). The project
   itself does not need to keep bytes "live" for outside consumers across
   frames.
2. **Storage is platform-native.** The native bag writes to an app-owned directory.
   The web application stores the working set in IndexedDB. A native
   archive has a persistent path once saved.
3. **The storage layer is the cache.** Backends backed by a real storage
   tier (filesystem, native bag's storage dir) do **not** keep an
   in-memory byte cache on top — the OS page cache already does that
   job. Backends without a cheap re-read (URL fetch results; ZIP entries
   that paid a decompression cost) keep what they need resident, but
   only for that reason.
4. **`ResolveResult` carries a `ByteBuffer`, not a span.** `ByteBuffer`
   is a thin wrapper around a `std::shared_ptr<const std::vector<std::byte>>`
   exposing only a read-only `span()`. Storage-backed backends allocate
   a fresh vector per `resolve()` call; cache-backed backends (URL,
   `ZipWorkingSet`) share their cached vector by refcount-bump — same
   `ByteBuffer` shape, no API split. Consumers (BuildSession, editor)
   hold a `ByteBuffer` for as long as they need; the buffer survives
   any backend mutation because the `shared_ptr` keeps it alive even
   after the cache slot drops its own reference. The editor
   copy-on-writes into its own mutable buffer when the user starts
   editing, dropping its `ByteBuffer` handle once it owns a private
   copy. A future memory-mapped backend can plug a custom deleter into
   the same `shared_ptr` shape (munmap on last release) without touching
   any caller.
5. **Hierarchy is the universal listing model.** All backends expose a
   tree. Flat backends are simply trees that are one level deep. Lazy
   expansion is part of the contract so large filesystems and archives
   don't pay full-walk cost up front.
6. **Each backend owns its own save semantics.** No unified overlay layer.
   Filesystem saves individual files; bag has no save target other than
   archive export; archive (native) saves in place; URL is read-only.
7. **Mode transitions are explicit `setProject` swaps.** Promotions are
   user-initiated and irreversible within a session, with the previous
   project's relevant state migrated into the new one before installing.

---

## 3. Per-mode contract

### 3.1 Filesystem mode (native)

- **Source of truth**: on-disk files (`FilesystemProjectFs`).
- **External edits** in watched folders trigger a rebuild. `WatchedFilesystemProjectFs`
  debounces notifications, rescans the directory and bumps `generation()`.
- **Export** uses **File > Create archive from scene**, then **Save archive as**.
  The native CLI can publish the saved archive (§6.6).
- **Planned editing** gives each open file its own buffer and save action.
  A clean buffer would reload after an external edit. A dirty buffer would
  offer to reload, keep local changes or show a diff.

### 3.2 Working set (the project) — application mode

The working set is a `ZipWorkingSet` (§6.5). It backs **native archive mode** and
the **web application mode**. Provenance (`Empty | Local(name) | Remote(url)`)
records where it came from and determines persistence.

- **Ingestion**: dropping/picking loose files calls `add`, which `writeEntry`s them
  into the working set (bumps `generation()`). Dropping/opening a single **`.nhproj`**
  swaps the whole project to a working set opened from those bytes (`openFromBytes`).
- **Resolve**: served from the in-memory working set; entries decompress lazily on
  first `read(key)` and stay hot. A **basename-fallback** resolve policy (ported from
  the retired bag) is enabled for loose-drop provenance so flat-dropped include trees
  (`materials/common.toml` referenced, `common.toml` dropped) still link; archives
  with real paths keep strict resolution.
- **Native archive mode** (`ArchiveProjectFs`, bound to a path): `save()` serializes
  a fresh `.nhproj` and writes it atomically (temp + fsync + rename); unchanged
  entries pass through compressed via `mz_zip_writer_add_from_zip_reader`, overrides
  deflate fresh (cost ∝ archive size, not edit size). For a new, unbound
  archive, **Save archive as** chooses a path and binds the working set.
- **Web application mode** (no sidecar): the working set **auto-persists to
  IndexedDB** (debounced `serialize()` → one blob under `project/default`), restored on
  reload — this is what makes the web app feel native (your work survives refresh).
  A single blob = one IDB transaction per save and is exactly the bytes
  `Save as archive` / `Publish` hand out — no separate serialization. The debounce
  (quiet interval or `visibilitychange`/`beforeunload`) keeps the rewrite off the
  keystroke path.
- **Planned editing** would commit changes via `add` into the working set.
  The native archive would wait for a user save and the web app would
  persist automatically.
- **Export** in the web viewer offers **Download archive** and **Publish package** (§3.4).
- **Recovery** waits for the initial IndexedDB read before allowing writes.
  An unreadable project or a restore that conflicts with new edits leaves
  the old copy untouched. The viewer warns the user to download changes
  before reloading. A save counts only after its transaction commits.
  Failed writes can retry on the next change or when the tab is hidden.
- **Close project** clears the current IndexedDB slot in web application
  mode and returns to an empty working set. A paused restore keeps its
  protected copy.

### 3.3 Viewer mode (web, sidecar-driven presentation)

When a **sidecar** (`nh_manifest.json`) is present, the deployment is a *publication*,
not a scratchpad:

- **Source of truth**: the sidecar names a `.nhproj` archive (URL); the viewer fetches
  those bytes once and opens a working set with provenance `Remote(url)`. The
  archive's **project manifest** (`nodehammer.toml` → `[project]`) seeds the root keys
  so the scene "just builds"; `[view]` seeds the initial steer.
- **Content locked** (a sidecar/deployment property): drops/edits are disabled, and
  the working set **never touches IDB**.
- **Reload = re-fetch from source.** Revisiting the URL always reloads the published
  archive; there is no IDB restore to override it. A published presentation reflecting
  its published source is correct.
- **Steer stays live** and is committed to the URL (§3.4) — locking content does *not*
  freeze the view; that's the whole point of a shareable posed link.
- To work on a copy, choose **File > Download archive** and open the
  downloaded `.nhproj` in application mode.

### 3.4 Steer, publishing & sharing

- **Steer** (camera / angle-cut / rotation / toggles / selected-archive) is resolved
  as a layered cascade, most-specific-wins per key:
  `app default < archive [view] < sidecar overrides < URL query`. The viewer
  updates the URL when continuous syncing is enabled. In **Sync to URL**, choose whether
  to include the camera and view toggles, or use **Copy link now** for a
  manual update. Sharing a link reproduces the detector only when the
  recipient can fetch the same archive.
- The interactive web viewer stores the camera, view settings, panel visibility,
  and sync preferences separately for each resolved archive URL. This keeps the
  app's saved view and project selection intact when visiting a publication on
  the same origin. A publication waits for the first framed scene before saving
  or syncing its view. Dock layout and render quality remain shared.
- **Publish package** in the web viewer downloads a ZIP containing the
  viewer, sidecar and archive. The native ImGui window and CLI write a directory. See
  [§6.6](#66-the-publish-package) for runtime contents and archive naming.

---

## 4. State the App tracks

```
Substrate      { Filesystem, WorkingSet }     // the two backends
Provenance     { Empty, Local(name), Remote(url) }  // where the working set came from
Posture (web)  { Application, Viewer }         // derived from sidecar presence
SaveTarget     { None, ArchivePath(path) }     // native archive bound path
EditorWindow[] open_editors;                   // each owns: key, buffer, dirty bit
```

- `Substrate` is `Filesystem` (native live folder) or `WorkingSet` (everything else).
- `Provenance` replaces the old `ManifestOrigin`: it records origin and gates
  persistence — `Local` app-mode working sets auto-persist to IDB; `Remote` viewer-mode
  sets never do.
- `Posture` (web) is derived from whether a sidecar (`nh_manifest.json`) was present at
  load: it governs content-lock + IDB persistence, not the backend. Native has no
  posture (always editable, path-bound `SaveTarget`).
- `SaveTarget` lives on the App: only native archive mode has a bound path. Filesystem
  writes through individual files; the web working set persists to IDB.
- Editor windows live entirely above `ProjectFs`; they commit via `add` (see §5).

---

## 5. Simplified `ProjectFs` interface

The interface gets a little tighter. There is **no** separate `writeBytes`
entry point: `addBytes` already replaces an existing entry on
base-name collision (the bag emits a `replaced foo.toml` warning today),
which is exactly what an editor-save needs to do. Editor commits and
drag-drop ingestion both flow through the same write surface — the App
just routes drops through the `planAdd` decision and editor commits
straight to `add` (no plan / no modal, since the user already pressed
save).

The hierarchical-list change replaces today's eager-snapshot model with
a per-directory lazy one (§5.2).

### 5.1 Surface after the changes

```cpp
class ProjectFs {
public:
    virtual ~ProjectFs() = default;

    // Lifecycle
    virtual void poll() {}
    virtual ProjectFsStatus status() const = 0;
    virtual std::span<const ProjectProgress> progress() const = 0;
    virtual const std::string &errorMessage() const = 0;
    virtual std::string_view name() const = 0;
    virtual std::span<const std::string> warnings() const { return {}; }

    // Read
    virtual ResolveResult resolve(std::string_view key) const = 0;
    virtual std::uint64_t generation() const { return 0; }

    // Hierarchical listing — lazy per directory (§5.2)
    virtual std::span<const DirNode> list(std::string_view dir = {}) const = 0;
    virtual void rescan() {}                          // optional

    // Write surface (drops, picks, AND editor commits). Default reject.
    virtual ProjectDropDecision planAdd(const FileInput &) const { return reject(); }
    virtual void add(const FileInput &) {}            // replace-on-collision

    // Removal (editor delete, archive prune). Default no-op.
    virtual bool canRemove() const { return false; }
    virtual void removeKey(std::string_view key) {}
};
```

What changed from today:

- **`planAddPath` + `planAddBytes` collapsed** into one `planAdd(FileInput)`,
  where `FileInput` is a tagged variant `{Path{path} | Bytes{key, span}}`.
  Same for `addPath` + `addBytes` → `add(FileInput)`. The variant lets
  native drops carry a path (zero-copy file copy on supported platforms)
  and web drops carry bytes, without the App calling different methods
  per platform.
- **`add` is the editor commit path too.** No new method; the existing
  replace-on-collision semantics already cover edit-save. Two callers,
  one method:
  - **User drop / pick** (App-level `ingestFile`): call `planAdd` first,
    then `add` if Accept, else show the Confirm or Reject modal.
  - **Editor save** (App-level `commitEdit`): call `add` directly with
    a `Bytes{key, bytes}` payload — bypasses `planAdd` because the user
    already gave consent by pressing save.
- **Filesystem's split policy** (drops rejected, edits accepted) is
  expressed inside `planAdd`: filesystem returns Reject for inputs whose
  key doesn't already exist on disk, Accept for those that do — i.e.
  drop-onto-existing is a replace, drop-onto-new is rejected. Editor
  saves, by definition, write to keys that exist, so going through
  `add` directly does the right thing without consulting `planAdd`.
- **Added `removeKey`** for editor file deletion and archive pruning.
  Backends that don't support it leave `canRemove()` returning `false`.
- **`list(dir)` is now lazy.** See §5.2.

### 5.2 Hierarchical lazy listing

`DirNode` simplifies — no more embedded `children` span:

```cpp
struct DirNode {
    std::string name;            // last path component
    std::string key;              // logical key relative to project root
    bool is_directory{false};
    std::uint64_t bytes{0};       // 0 for directories
    // No `children` — children are obtained by calling list(key).
};
```

Contract:

- `list("")` returns the immediate children of the project root.
- `list(dir_key)` returns the immediate children of `dir_key`, where
  `dir_key` is the `key` field of some `DirNode` with `is_directory == true`.
- The returned span is valid until the next `generation()` bump. Backends
  may keep per-directory caches; spans into different directories may
  share a cache pool, but each entry's lifetime is bounded by
  `generation()`.
- Backends are free to drop unused per-dir caches at their own
  discretion (memory pressure, on directory collapse via a future
  `discardCache(dir_key)` hook). Within a single rendered frame, no span
  may be invalidated under the App's feet.

UI consequences:

- The tree panel walks visible directories via repeated `list(dir)`
  calls — typically O(visible directories × entries-per-directory) per
  frame. With per-directory caches, this is cheap after the first
  expansion.
- "Walk all UI-visible files" becomes a clean operation: traverse only
  expanded subtrees, calling `list(dir)` on each, decorating leaves with
  type icons or dirty markers without recursing into collapsed
  directories.
- Large filesystems pay no walk cost up front. Opening a 100k-file
  directory only walks the root; subdirectories walk on expand.

Backend behavior:

| Backend                       | `list("")`                                  | `list(dir)` for a non-root dir                                       |
| ----------------------------- | ------------------------------------------- | -------------------------------------------------------------------- |
| `FilesystemProjectFs`         | one `directory_iterator` over root          | one `directory_iterator` over `root / dir`                           |
| `WatchedFilesystemProjectFs`  | wraps the above, invalidates on watcher     | same, plus watcher-driven invalidation                               |
| `NativeBagProjectFs`          | iterates the storage dir's root             | iterates the storage dir's subdirectory                              |
| `ArchiveProjectFs` (web working set) | synthesized from working-set key prefixes | synthesized from key prefixes (subdirectories are virtual)     |
| `ArchiveProjectFs`            | synthesized from archive entries            | synthesized — archives carry full paths, entries grouped by prefix   |

"Flat is a special case" falls out: bag-with-flat-keys, URL-with-flat-manifest,
and archive-with-flat-keys all just have one level of children under root.

`rescan()` becomes "drop all per-dir caches and re-list lazily as the UI
re-expands." Bumps `generation()`.

### 5.3 Save / export hooks (App-level)

These are App-level operations because they target the user's filesystem, the
browser download path, or a deployable package — not the project's internal storage:

- **Create archive from scene** (landed, step 7) — promote the current project into a
  live, unbound working set (`ArchiveProjectFs`) seeded with the build closure
  (filesystem) or the whole working set (bounded backends).
- **Save archive as** binds a new native archive to a path. **Save archive**
  writes later changes to that path.
- **Download archive** saves a copy of the web working set as `project.nhproj`.
- **Publish package** writes a site directory on native or downloads a ZIP on web (§6.6).

There is **no** `saveAsFolder` (filesystem already *is* a folder) and **no
fork-to-edit**; editing a viewer-mode publication is Save-as-archive → open in app
mode.

---

## 6. Mapping each mode to backends

| Situation                          | Backend                                                                 |
| ---------------------------------- | ----------------------------------------------------------------------- |
| Empty (native)                     | `NativeBagProjectFs`, empty store                                       |
| Native CLI fallback for loose inputs | In-memory `BagProjectFs` when no directory is mounted                 |
| Empty (web, app mode)              | `ArchiveProjectFs` (unbound working set), provenance `Empty`            |
| Filesystem (native)                | `FilesystemProjectFs`, wrapped by `WatchedFilesystemProjectFs`          |
| Open/drop a `.nhproj` (any)        | `ArchiveProjectFs` — native bound to the path; web unbound `Local`      |
| Web viewer mode (sidecar)          | `ArchiveProjectFs` from fetched archive bytes, provenance `Remote`, locked |

Notable sharing:

- `NativeBagProjectFs` and `FilesystemProjectFs` both walk a directory and resolve
  from disk (the native bag is "filesystem pointed at an app-owned dir that accepts
  ingestion").
- **The web app-mode project, web viewer-mode project, and native archive mode are all
  the same `ArchiveProjectFs` over a `ZipWorkingSet`** — they differ only in
  *provenance*, *persistence* (file path vs. IDB vs. none), and *posture* (lock). The
  web viewer no longer fetches individual project files via `UrlProjectFs`.

### 6.5 The shared `ZipWorkingSet` helper

Native archive mode and the web working set (app + viewer) are all wrappers around
the same in-memory abstraction: a ZIP-backed read-on-demand store with an overlay
of edits. Pulling that out as a helper keeps the miniz integration in one place.

```cpp
class ZipWorkingSet {
public:
    // Open a ZIP from raw bytes (web: bytes from IDB or a fetched/dropped
    // archive; native: a full file read). Parses the central directory
    // immediately.
    static ZipWorkingSet openFromBytes(std::span<const std::byte>);

    // Open a ZIP from a file path (native archive). Holds the file
    // open for lazy entry reads via mz_zip_reader_init_file.
    static ZipWorkingSet openFromFile(std::filesystem::path);

    // Read on demand. Returns the original archive bytes for unchanged
    // entries (decompressed and cached on first hit) or the override
    // bytes for entries written via writeEntry. Caller's view is "no
    // distinction between original and edited" — that's the point.
    std::span<const std::byte> read(std::string_view key);

    // Override an entry. Stored in memory; archive bytes are not
    // touched until serialize().
    void writeEntry(std::string_view key, std::vector<std::byte> bytes);
    void removeEntry(std::string_view key);

    // List entries (for ProjectFs::list synthesis). Synthesizes virtual
    // directories from key prefixes.
    std::span<const DirEntry> listAtPrefix(std::string_view prefix) const;

    // Serialize current state (originals + overrides + removals) to a
    // fresh ZIP blob. Used by:
    //   - native archive Save: write blob to temp file, fsync, rename.
    //   - web app-mode persistence: write blob to IDB.
    //   - Save as archive: download (.nhproj) / write to a path.
    //   - Publish package: the project.<hash>.nhproj entry.
    std::vector<std::byte> serialize() const;

    bool dirty() const;
};
```

Properties relevant to the rest of the doc:

- **Lazy reads via miniz.** No upfront unpack. The central directory is
  small (one entry per file: name + offset + compressed size + crc).
  Entry decompression happens on `read(key)` and is cached.
- **In-place ZIP updates aren't possible.** Each `serialize()` produces
  a fresh ZIP. miniz makes "stream original entries through, swap
  modified ones" cheap by passing through the already-compressed bytes
  for unchanged entries (`mz_zip_writer_add_from_zip_reader`), so the
  cost is dominated by re-compressing the (typically small) edited
  entries plus copying the (potentially large) unchanged compressed
  bytes through. Linear in archive size, not in edit size.
- **One abstraction, three persistence policies over the same bytes.** A bound
  native `ArchiveProjectFs` calls `serialize()` on user-initiated Save → atomic
  write to its path. Web **app mode** calls `serialize()` on a debounce timer →
  IDB blob (`project/default`). Web **viewer mode** never persists (re-fetched from
  source). All of them, plus **Save as archive** and **Publish**, use the same
  `serialize()` byte stream — the `.nhproj`.

This means **native archive mode, web app mode, and web viewer mode share ~all of
their implementation** — one `ArchiveProjectFs` over a `ZipWorkingSet`, specialized
only by provenance/persistence/posture.

### 6.6 The publish package

The [publishing window](project-event-workflow.md#publish-a-run) creates
a static site with these files. The recording is optional.

```
index.html                               # shell; fetches nh_manifest.json → viewer mode
nh_runtime.json                          # runtime schema and version
compute_worker.js                        # worker for tessellation and boolean cuts
nodehammer-gles3.js  / .wasm             # WebGL2 runtime
nodehammer-wgpu.js   / .wasm             # WebGPU runtime
nodehammer-compute.js/ .wasm             # compute module
nh_manifest.json                         # deployment settings
project.<hash>.nhproj                    # serialized working set
events-<hash>.nhe                        # optional recording, or a JSON map
```

Serve the folder over HTTP or HTTPS. The `index.html` shell fetches
`nh_manifest.json` and loads the named archive in viewer mode.

- **Web viewer** — **File > Publish package** downloads `nodehammer-package.zip`
  with a content hash in the archive name. Unzip it before deploying.
  The [publisher](../src/viewer/platform_web.cpp) fetches the
  [required runtime files](../src/web/runtime_locator.hpp) from the viewer's
  own directory. If a file is missing or the runtime stamp is incompatible,
  it reports the file and cancels the download.
- **Native application** — **File > Publish package** takes a snapshot of
  the working project. A background job validates the recording and writes
  the site to a new or empty directory.
- **Native CLI** — `nodehammer project publish scene.nhproj -o site/` writes
  the site with the [same runtime files](../src/web/runtime_locator.hpp). It keeps the input
  archive's filename or uses `project.nhproj` when packing from `-c` and
  `-i`. For a matching web runtime, use
  [`just bundle`](../README.md#building) or pass `--web-assets DIR` to point
  at an existing runtime.
- **Deferred** — a thin package could reference a hosted, versioned runtime
  instead of bundling it.

---

## 7. Proposed editor windows (above `ProjectFs`)

Editor windows are an App-level component, not part of `ProjectFs`. They:

1. Read initial bytes via `App::project()->resolve(key)` and copy into a
   text buffer.
2. Track dirty per-window (independent of project-level dirty).
3. Commit by calling `App::commitEdit(key, bytes)`, which routes to
   `project_->add(FileInput{Bytes{key, bytes}})` directly — no `planAdd`
   gate (the user already gave consent by pressing save):
   - Filesystem mode: per-window `Save` (icon, ⌘S) writes through to
     disk via `add`.
   - Working-set mode: on window close (or focus loss with a dirty
     buffer) calls `commitEdit` to overwrite the entry in the working
     set (web app-mode then auto-persists to IDB; native archive waits
     for `save()`). Viewer mode is read-only — no editor commits.
4. Subscribe to `generation()` bumps to detect external changes and
   apply the conflict policy in §3.1.

One window per key (modal-per-key); reopening the same key focuses the
existing window.

---

## 8. Mode transitions in terms of `setProject`

Opening another project replaces the active backend. Dropping loose files
and saving a new archive can update the existing backend in place.

| Transition                       | Trigger                                                    | New backend                                                     |
| -------------------------------- | ---------------------------------------------------------- | -------------------------------------------------------------- |
| Empty → working set              | first drop / pick                                          | same working set, contents just appear (`add`)                 |
| Empty → Filesystem               | `Open folder…`                                             | `FilesystemProjectFs(path)`                                    |
| Open a `.nhproj` (native)        | `Open archive…` / drop                                     | `ArchiveProjectFs(path)` (bound)                               |
| Open a `.nhproj` (web app mode)  | `Open archive…` / drop                                     | `ArchiveProjectFs(openFromBytes)` (unbound, `Local`)          |
| Create archive from scene        | menu action (step 7)                                       | unbound `ArchiveProjectFs` seeded from the closure/whole set   |
| Unbound → bound native archive   | `Save archive as…`                                         | same `ArchiveProjectFs` bound to the chosen path               |
| Web viewer mode (on load)        | sidecar names an archive                                   | `ArchiveProjectFs(openFromBytes(fetched))` (`Remote`, locked)  |
| Anything → Empty                 | `Close project`                                            | fresh empty working set / `makeEmptyBag()`                     |

There is **no** URL→bag graduation and **no** viewer→app fork transition anymore:
web viewer mode is a locked publication; to edit, Save-as-archive downloads the
`.nhproj` and the user opens it in app mode (a fresh `setProject` from those bytes).
There is no folder-promotion path — filesystem already is a folder.

---

## 9. Proposed UI per mode (panel + chrome)

| Mode                     | Status line                       | Toolbar actions                            | Editor save behavior                                       |
| ------------------------ | --------------------------------- | ------------------------------------------ | ---------------------------------------------------------- |
| Empty                    | "no project"                      | Open files / folder / archive              | n/a                                                        |
| Filesystem (native)      | `folder: /path/to/odd`            | Rescan, Save as archive, Publish           | per-window save (⌘S) writes through to disk                |
| Native bag               | `bag · N files · persisted`       | Add files, Create archive, Publish         | per-window edit, commit on close                           |
| Web app mode             | `project · N files` (IDB `*`)     | Add files, Save as archive, Publish        | per-window edit, auto-persists to IDB                      |
| Archive (native, bound)  | `project.nhproj *`                | Save (in-place), Save as archive, Publish  | per-window edit; `Save` flushes the working set            |
| Web viewer mode          | `viewer · <title>` (locked)       | Save as archive, Publish; **no edits**     | read-only (edit = download + open in app mode)             |

A trailing `*` denotes unsaved/uncommitted state. Per-leaf dirty markers (rendered
while walking visible `list(dir)` results) help locate edits.

---

## 10. Filesystem watcher and proposed editor behavior

A `WatchedFilesystemProjectFs` decorator wraps `FilesystemProjectFs` and
rescans on changes. The proposed editor would handle changes as follows.

1. Modified key backs an active scene root or a transitively included
   file → invalidate the byte cache for that key, invalidate the
   per-dir lazy cache for the parent dir, bump `generation()`.
2. Modified key has an open editor window with a clean buffer → reload
   buffer silently.
3. Modified key has an open editor window with a dirty buffer → conflict
   banner inside that window.
4. Deleted key with active root → put the project into a recoverable
   error state (existing `ProjectFsStatus::Error` path); don't tear down
   the rendered scene.

The lazy-list cache integrates here: a directory event invalidates that
directory's cached entries. The UI re-fetches lazily on next render.

---

## 11. Closing, replacing and quitting

**File > Close project** is available even before a scene builds. Closing a
mounted directory starts an empty loose-file project. Closing or replacing
a project with unsaved changes asks whether to save, discard or cancel.
Cancelling a save dialog or failing to write leaves the current project open.
Opening an invalid archive also leaves it in place.

| Project | Close or replace | Quit |
| --- | --- | --- |
| Mounted directory | No prompt. Files remain on disk. | No prompt. |
| Native loose files | **Save archive as** exports every dropped file, even without a complete scene. **Discard** retires the recovery copy. | A recoverable project stays on disk. Temporary projects prompt before quitting. |
| Native archive | A dirty archive offers **Save** for a bound path or **Save archive as** for a new archive. | The same prompt applies to a window quit request. |
| Web application | Edits and restored working sets offer **Download archive**. Check the download and choose **Discard** to proceed. | The page requests a save on unload and asks the browser to warn if changes remain uncommitted. |
| Editable publication or live session | Download edits before discarding them. | The page asks the browser to warn about unsaved edits. These sessions never write to the application slot. |
| Locked publication | The project is read-only. | Reloading fetches it again. |

If a browser storage read fails or the archive cannot be opened, autosave
pauses. The saved config and geometry selection stays with the protected
copy, even if you edit another project. Reload to retry.
**File > Replace saved copy** asks for confirmation
before resuming autosave with the current project. An empty project clears
the slot. The action stays unavailable while the initial read is pending.

On native, `nodehammer viewer open` with no project, input, event or live
source resumes the loose files and the saved config/geometry pair, falling
back to the current directory when no session is available. Explicit launches,
screenshots and benchmarks leave recovery alone. If a second viewer cannot
claim the recovery slot, it uses temporary storage and warns when the user
starts a loose project. Creating an archive from a recoverable project keeps
the original loose files until the archive is saved or explicitly discarded.
Subsequent archive edits require a save.

When both roots are selected, loose-file export records them in the archived
`nodehammer.toml` and preserves the existing view settings. If that file
is itself the selected scene config or cannot safely hold the roots, the
viewer keeps it unchanged and warns that you may need to select the files
again after reopening.

---

## 12. Recommended build order

Each step is independently shippable and lights up real user value. Editor
work is deliberately deferred to the end — the project-organization layer
(backends, mode transitions, save/export, watcher) gets to settle first
without an editor sitting on top of churning APIs.

1. ✅ **Hierarchical lazy `list(dir)` redesign** — the original bag,
   filesystem and URL backends adopted the lazy per-directory API.
   The archive backend now uses it to synthesize its hierarchy.
   Remote archives replaced the URL backend.
2. ✅ **Introduce `ByteBuffer` and drop the filesystem byte cache** —
   landed. `ByteBuffer` (wrapping `shared_ptr<const vector<byte>>`,
   exposing `span()`/`size()`/`empty()`) lives at
   [`src/viewer/byte_buffer.hpp`](../src/viewer/byte_buffer.hpp);
   only public construction is from a `vector<std::byte>`, after which
   it's a copyable handle (refcount bump) — no `shared_ptr` is exposed
   on the API. `OpenedFile::bytes` carries it. `FilesystemProjectFs`
   reads from disk on every `resolve()` (cache + mutex deleted; OS page
   cache handles repeats). `BagProjectFs` stores one
   `ByteBuffer` per cached entry and hands out a copy. `BuildSession`
   holds `ByteBuffer`s in `bytes_by_key` (no immediate-copy step). The
   future editor will copy-on-write into a mutable buffer when editing
   starts, dropping the `ByteBuffer` once it owns a private copy.
   `NativeBagProjectFs` follows the same storage principle from §2.
3. ✅ **`NativeBagProjectFs`** wraps
   [`FilesystemProjectFs`](../src/viewer/filesystem_project_fs.hpp).
   Its interactive recovery slot is `sago::getDataHome()/nodehammer/loose-files`.
   An OS lock guards `current/files` and the adjacent `current/roots.toml`.
   Each drop stages a file outside the listing and renames it into place.
   Restoring scans the flat directory to rebuild progress and collision
   checks. Discard renames the session out of the active slot before cleaning
   up known files. Temporary bags have their own process-owned directories.
   Both variants delegate reads to the filesystem and retry missing subdirectory
   references by basename for flat-dropped includes.
4. ✅ **`WatchedFilesystemProjectFs` decorator** + rebuild-on-change —
   landed. A pimpl decorator that wraps a `FilesystemProjectFs` and
   watches `inner->root()` via the header-only **wtr.watcher** library
   (Conan `watcher/0.14.1`, viewer-gated + native-only like
   `platform_folders`; compiled into `nodehammer_lib`). wtr delivers
   change callbacks on a background thread; the callback co-owns a
   `shared_ptr` change-state block (mutex + dirty flag) — never `this` —
   so a late callback during teardown can't touch freed memory. `poll()`
   (main thread, in the existing `onFrame` loop) debounces (default
   150 ms, coalescing an editor's truncate/write/rename burst and
   skipping half-written files) and on a settled change calls
   `inner->rescan()`. Invalidation is **coarse** — `rescan()` drops the
   whole per-dir cache and bumps `generation()`; `FilesystemProjectFs`
   exposes no finer hook and the re-walk is cheap for config trees.
   Hidden-path events (.DS_Store/.git/swap files) are filtered to match
   the inner FS's `skip_hidden_files`. `name()` forwards to inner
   (`"filesystem"`) so folder-mode UI is unchanged — watching is
   transparent. Wired at all three native filesystem-mode entry points
   (CLI folder, Open-folder picker, drag-drop folder). Watcher errors are
   stashed and surfaced as a warning from `poll()` (never from the
   background thread). A `notifyChanged()` seam makes the
   debounce/coalesce logic deterministically testable without threads;
   one `[.]`-tagged integration test exercises the real FSEvents path.
5. ✅ **`ZipWorkingSet` helper (§6.5)** — landed. miniz-backed
   ([`zip_working_set.{hpp,cpp}`](../src/viewer/zip_working_set.hpp)):
   `openFromBytes`/`openFromFile` parse the central directory into memory,
   `read(key)` decompresses lazily and caches as a `ByteBuffer`,
   `writeEntry`/`removeEntry` maintain an override+tombstone overlay,
   `listAtPrefix` synthesizes a `ZipDirEntry` tree from flat keys, and
   `serialize()` streams a fresh ZIP (unchanged entries passed through
   compressed via `mz_zip_writer_add_from_zip_reader`, overrides deflated).
   No `ProjectFs` bindings — pure substrate. miniz is Conan
   `miniz/3.0.2`, viewer-gated on **both** native and web (step 8's web
   bag reuses it), unlike the native-only watcher. Tested directly.
6. ✅ **`ArchiveProjectFs` (native)** — landed
   ([`archive_project_fs.{hpp,cpp}`](../src/viewer/archive_project_fs.hpp)).
   Wraps a `ZipWorkingSet` bound to a path; `resolve` reads from the
   working set (no basename fallback — archive keys are full paths),
   `list(dir)` synthesizes a `DirNode` tree with a per-dir cache keyed to
   `generation()` (mirrors `FilesystemProjectFs`), and drops are accepted
   as working-set overrides (Accept new / Confirm replace). `save()`
   serializes and writes atomically (temp + fsync + rename), then reopens
   from the saved bytes to drop the dirty flag. Wired into the App via
   **File → Open archive…** (native picker) and a single-`.nhproj` drag-drop;
   **File → Save archive** (⌘S label) is enabled when the archive is dirty.
   An integration test drives `open-archive → BuildSession → scene` headlessly.
   Step 7 added saving unbound archives.
7. ✅ **"Create archive from scene" — cross-platform archive promotion** —
   landed
   ([`archive_export.{hpp,cpp}`](../src/viewer/archive_export.hpp)).
   Instead of a one-shot save, the project is *promoted* into a live,
   unbound `ArchiveProjectFs` seeded with `buildArchiveWorkingSet` (the
   **build closure** — root config + transitive includes + geometry — for
   filesystem mode via a `ProjectFs::listingIsComplete()==false` walk that
   reuses `ConfigLoader::peekIncludesFromBytes`/`resolveIncludeKey`; the
   **whole working set** for bounded backends where `listingIsComplete()`).
   The current root keys are re-seeded so the same scene rebuilds from the
   bundle; the user then drags extra files in (archive mode accepts drops on
   both platforms) and Saves. **Archive mode is now cross-platform** (not
   native-only): only persistence differs — a **bound** archive writes in
   place (`save()`), an **unbound** one is **save-as**'d to a path (native,
   `saveTo` via NFD `SaveDialog`) or **downloaded** (web,
   `nh_viewer_download_bytes`). `ZipWorkingSet::create()` builds the
   from-scratch set; `writeBytesAtomic` is shared with step-6 `save()`.
   Tests: closure-vs-whole-set walk + unbound save/bind round-trip; verified
   on native (393 tests) and the wasm build compiles + links the whole path.
   R1 added opening an **existing** archive into a live web project.

### The §0 reshape (supersedes old steps 8–9)

The following changes superseded steps 8 and 9 of the original plan.

- **R0** — documented the archive model and its terminology.
- **R1** — unified the web working set on `ArchiveProjectFs` and added
  cross-platform `.nhproj` opening by picker or drop.
- **R2** — added debounced IndexedDB persistence and restore in application
  mode using `Platform::saveProjectBlob` and `loadProjectBlob`.
- **R3** — switched publications to `nh_manifest.json` and the archive's
  `nodehammer.toml`, with locked content and reload from the source.
- **R4** — added layered view settings, URL updates and the sync panel (§3.4).
- **R5** — added static publishing from the web viewer and native CLI (§6.6).
- **R6** *(deferred)* — named multi-document switcher; thin package runtime.

### Editor (unchanged, still last)

10. **Editor windows + per-key dirty buffers** (no save yet) —
    establishes the edit UX shape across all modes that now exist.
    Reads via `resolve()` (copying immediately, per the tightened
    lifetime), writes nowhere. Deliberately lands after all storage
    backends so the editor isn't dragged through their churn.
11. **Editor commit path: per-window ⌘S save + filesystem `add`
    policy** — `App::commitEdit` calls `add` directly (no `planAdd`
    gate, the user gave consent by pressing save). Filesystem's
    `planAdd` returns Accept only for keys that already exist on disk
    (so editor saves work, raw drops onto FS mode stay rejected). Bag
    and working-set backends commit via the same `add` surface; the bag
    overwrites in its storage dir, the working set writes its override
    and (native archive) waits for the user-initiated `Save`.

---

## 13. Decisions

These were called out as open questions during design; the choices below
are the ones we're going with.

- **Two methods for ingestion (`addPath` + `addBytes`), not a `FileInput`
  variant.** Matches today's shape. The path overload internally reads
  the file and delegates to the bytes overload, so the underlying write
  path is single. Keeps variants out of the header.
- **Editor windows are modal-per-key.** One window per file; reopening
  the same key focuses the existing window. We're not trying to support
  multiple simultaneous editor windows on the same file — see the note
  below on why that's the right choice for our setup.
- **Per-directory `list` cache lives until the next `generation()` bump,
  no collapse-driven eviction.** Caches are dropped en masse on
  generation bumps. Add eviction only if a real dataset shows memory
  pressure.
- **Tree UI state survives generation bumps.** The cache going away
  doesn't mean the UI's "expanded directories" set goes away. The tree
  panel keeps an App-side set of expanded keys; on the next render after
  a bump it re-calls `list(dir)` for each open directory and the UI
  pops back into the same shape. This means "save a file" doesn't
  collapse the tree.
- **Filesystem editor saves are manual only**, no auto-save toggle.
  Matches "explicit save = explicit rebuild" and avoids rebuild storms
  during typing.
- **The archive is the project (`.nhproj`); no back-compat.** One `ZipWorkingSet`
  substrate for authoring + publishing; a custom extension (ZIP internally). No
  `.zip` projects, no legacy per-key sidecar, `UrlProjectFs` retired.
- **Two web postures on sidecar presence; no fork-to-edit.** App mode persists to
  IDB; viewer mode is a locked publication that reloads from source. Editing a
  publication is the explicit Save-as-archive → open-in-app-mode path.
- **Content-lock is a sidecar (deployment) property; steer is never frozen.** A
  posed shareable link needs a live, URL-committed view even over locked content.
- **Single current IDB document now** (`project/default`), multi-document switcher later.

### Things deliberately not solved

- **Multiple OS-level viewer windows on the same project.** ImGui is
  immediate-mode and the app is one window per process. We treat the
  viewer as single-window-per-machine and enforce that at the OS level
  rather than in the data layer — see
  [viewer-single-instance.md](viewer-single-instance.md) for the plan
  (lockfile + IPC forward for terminal invocations, macOS `.app`
  bundle with `LSMultipleInstancesProhibited` for GUI invocations).
  Once that ships, "single window per project" is an enforced invariant
  rather than a convention; if multi-window ever becomes important,
  revisit by introducing an explicit document layer (`NSDocument` +
  `NSWindowController` is the macOS-native shape) rather than
  retrofitting one.
- **Multiple browser tabs on the same web project.** IDB is origin-scoped and shared
  across tabs, so tabs can't be neatly keyed apart. Decision:
  - **Viewer mode (sidecar) never persists to IDB at all** — the published archive is
    the source of truth on reload. To keep edits, Save-as-archive and open the
    `.nhproj` in application mode.
  - **Application mode** persists to a single IndexedDB slot (`project/default`).
    The last tab to save or discard determines what the next reload restores.
    Keep the project open in one tab. A future document switcher (R6) could
    give each project its own slot.
