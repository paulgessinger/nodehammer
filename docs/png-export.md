# High-resolution PNG export (viewer screenshots)

Readback is implemented on all five backends. Metal output has been checked
visually. The [Windows viewer verification](maintainability-stage-6-7-plan.md#status)
exercised the D3D11 export state machine end to end. Separate pixel checks
on Windows and runtime checks on Linux and in browsers are listed
[below](#remaining-verification).

## Export a screenshot

Choose **File > Export PNG** in Workspace or in the native macOS viewer.
In Explore on other platforms and on the web, choose **Save and share > Export PNG**.
The camera button also works in Explore on all platforms.

The desktop app asks where to save the screenshot before rendering.
Cancelling the save dialog skips the export.
A viewer launched from the command line saves to the working directory, and
the web viewer starts a browser download.

For a one-shot capture with the native CLI, run the following from the
repository root with a working GPU context. The viewer quits after exporting.

```sh
nodehammer viewer -i odd.nhb.zst -c fixtures/configs/odd.toml shot \
  -o odd.png --shot-width 1280 --shot-height 720 --supersample 2
```

## Design

SSAA pipeline — render big, average down:

1. **Render** the scene at `output × supersample` with FXAA Ultra, full-resolution
   AO Ultra and HDR where supported. Export disables dynamic scaling,
   progressive AA and pause. Output dimensions determine the camera aspect
   ratio independently of the live window.
2. **Composite** that converged frame into a dedicated offscreen LDR target
   (`PngExporter::outTarget()`), using the swapchain's color/depth formats so the existing
   composite pipeline validates against it.
3. **Read back** the LDR target GPU→CPU.
4. **Downscale** by the supersample factor (exact integer box filter) and
   **encode** PNG (vendored `stb_image_write`).
5. **Deliver** the PNG to the selected file, the CLI viewer's working
   directory or a browser download.

Only two things are platform/backend specific: **GPU readback** (per graphics
backend) and **file delivery** (write vs. download). Everything else is shared.

**WebGPU `CopySrc` caveat.** WebGPU can't `copyTextureToBuffer` from a texture
unless it was created with the `CopySrc` usage — and sokol never sets that on
render targets (it hardcodes `TextureBinding | CopyDst | RenderAttachment`).
There's no `sg_image_usage` flag for it either. So `SceneRenderTarget::create`
takes a `for_readback` flag, and when set it asks the active backend for the
color image via `makeReadbackColorImage` (declared in `png_export_readback.hpp`,
one definition per readback TU). Metal/GL return `SG_INVALID_ID` (any color
attachment is readable as-is, so the caller allocates it normally); the WebGPU
TU injects a self-created `WGPUTexture` (with `CopySrc`) through
`sg_image_desc.wgpu_texture`, dropping its own ref afterwards so the texture is
freed with the `sg_image`.

### Where it lives

- `src/viewer/png_export.hpp` — `PngExportSettings`
  (`out_width`, `out_height`, `supersample`) + `downscaleBoxRgba8` /
  `encodePngRgba8` helpers.
- `src/viewer/png_export.cpp` — downscale + encode (no GPU).
- `src/viewer/stb_image_write_impl.cpp` — the single `STB_IMAGE_WRITE_IMPLEMENTATION` TU.
- `third_party/stb/stb_image_write.h` — vendored for PNG encoding and
  excluded from clang-format.
- `src/viewer/png_export_readback.hpp` — `ImageReadback` interface
  (`begin` / `poll` / `reset`, `ReadbackStatus`). Returns tightly-packed RGBA8,
  top-left origin (each backend handles BGRA→RGBA swizzle and bottom-left flips).
  Also declares `makeReadbackColorImage` — a per-backend hook for creating the
  export target's color image (see the WebGPU `CopySrc` note above).
- `src/viewer/png_export_readback_<backend>.{cpp,mm}` — one impl per graphics
  backend, selected in CMake by the `SOKOL_<backend>` being compiled.
- `src/viewer/png_exporter.cpp` — export state machine and file delivery.
- `src/viewer/app.cpp` — render integration.
- `src/viewer/ui/{view_panel,menu_bar,ui_context}.*` — UI + action wiring.
- `src/viewer/platform*.{cpp,mm}` + `src/viewer/platform.hpp` —
  `saveExportedImage` (native file write / web download).
- `src/cli/cmd_viewer_native.cpp` — native `viewer shot` CLI mode.

### Export state machine (driven from `App::Impl::onFrame`)

`Idle → Rendering → WaitGpu → Readback → Idle`

- **Rendering**: reuse the live scene/AO pipeline, but `render()` overrides the
  target dims to the export resolution and swaps in the maxed quality snapshot
  for the frame (restored before returning). After eight warm-up frames,
  composite the capture frame into the export target.
- **WaitGpu**: a few normal frames so the capture frame's GPU work drains before
  readback (on Metal a later `sg_begin_pass` blocks on the in-flight semaphore,
  guaranteeing completion).
- **Readback**: `ImageReadback::begin` then `poll` until `Ready`/`Failed`, then
  downscale + encode + deliver.

A pending export keeps the frame loop awake (bypasses the idle / pause /
fps-cap gates), otherwise an unfocused window would park before the trigger.

### Backend-based readback selection

Readback is chosen by the **compiled `SOKOL_<backend>`**, not by web-vs-native —
WebGPU (Dawn) and desktop GL can run natively too. `nh_add_viewer_lib(name
sokol_lib backend)` maps:

| Backend          | TU                                  | Notes                                |
|------------------|-------------------------------------|--------------------------------------|
| `SOKOL_METAL`    | `png_export_readback_metal.mm`      | Done + verified.                     |
| `SOKOL_WGPU`     | `png_export_readback_wgpu.cpp`      | Done (compiles/links); browser verify pending. `copyTextureToBuffer` + async map. |
| `SOKOL_GLES3`    | `png_export_readback_gl.cpp`        | Done (compiles/links); browser verify pending. FBO + `glReadPixels` (flip rows). |
| `SOKOL_GLCORE`   | `png_export_readback_gl.cpp`        | Done (compiles/links in CI); runtime verify pending. Same FBO path; libGL entry points via `GL_GLEXT_PROTOTYPES`. |
| `SOKOL_D3D11`    | `png_export_readback_d3d11.cpp`     | Export state machine exercised on Windows. Staging-texture `CopyResource` + `Map` (swizzle BGRA→RGBA). |

sokol exposes the native handles needed for each:
`sg_mtl_device` / `sg_mtl_query_image_info`,
`sg_wgpu_device` / `sg_wgpu_queue` / `sg_wgpu_query_image_info`,
`sg_gl_query_image_info` (`tex[]`, `tex_target`, `active_slot`).

## Done

- **Phase 1 — native/Metal end-to-end** (committed, `Add high-res PNG screenshot
  export (native/Metal)`):
  - Settings struct, downscale + stb PNG encode, vendored stb + REUSE entry.
  - `ImageReadback` interface + Metal impl (blit render-target texture to a
    shared `MTLBuffer`, swizzle BGRA→RGBA).
  - Export state machine + `render()` integration (dims/quality override, extra
    composite into `export_out_rt`, idle-gate bypass).
  - UI: width / height / supersample + "Export PNG" in the View panel and File
    menu, progress toast.
  - Platform delivery: native cwd write; web `nh_viewer_download_bytes` download.
  - The native one-shot capture produced correct ODD renders at the requested
    size and aspect (1280×720 at 2× and 800×600 at 3×).

- **Phase 2 — backend-based readback for GL, WebGPU and D3D11**
  - `nh_add_viewer_lib` takes the backend and selects the readback TU by
    `SOKOL_<backend>`; call sites in the root `CMakeLists.txt` updated. Removed
    the platform-named `png_export_readback_web.cpp` / `_native_other.cpp` stubs.
  - `png_export_readback_gl.cpp` — scratch FBO + `glReadPixels`, rows flipped for
    the top-left contract. No swizzle: `glReadPixels(GL_RGBA)` returns *logical*
    RGBA regardless of internal byte order. Synchronous (like Metal). Covers both
    `SOKOL_GLES3` and desktop `SOKOL_GLCORE`: the readback code is identical, and
    on GLCORE the FBO/`glReadPixels` entry points (all core since GL 3.0) bind
    straight against the platform `libGL` the viewer already links, requested via
    `GL_GLEXT_PROTOTYPES` — no GLAD/GLEW loader needed.
  - `png_export_readback_wgpu.cpp` — `copyTextureToBuffer` into a
    `MapRead|CopyDst` buffer (256-byte `bytesPerRow` align), submitted on
    `sg_wgpu_queue()`, then `wgpuBufferMapAsync` with
    `WGPUCallbackMode_AllowSpontaneous` polled across frames (`poll` returns
    `Pending` until the map callback flips a flag; the browser/Dawn event loop
    resolves it between render frames — no `processEvents` needed). De-pads rows
    + swizzles BGRA→RGBA on copy-out. Uses the modern future-based emdawnwebgpu
    signature (`WGPUBufferMapCallbackInfo`, `WGPUTexelCopy*Info`).
  - `makeReadbackColorImage` hook + `SceneRenderTarget::create(..., for_readback)`
    so the WebGPU export target gets a `CopySrc` texture (see the caveat above).
  - `png_export_readback_d3d11.cpp` — `CopyResource` the render-target texture
    into a `D3D11_USAGE_STAGING` + `CPU_ACCESS_READ` texture, `Map` it, de-pad
    rows by `RowPitch`, swizzle BGRA→RGBA. Top-left origin like Metal, so no row
    flip. Synchronous (`Map` blocks on the pending GPU copy).
  - Verified: native Metal screenshot still correct after the shared-file
    changes; the emscripten build configures and both `nodehammer-{gles3,wgpu}`
    bundles compile + link with their readback TUs.

## Remaining verification

- **Linux and Windows** — run the ODD command above. Check the image size,
  orientation and color channels. The Windows run recorded above did not
  document a separate pixel check.
- **WebGL2 and WebGPU** — run `just wasm` and `just wasm-serve`. Confirm the
  active backend for each run, export the same view and check each download
  for blank frames, swapped channels or a vertical flip. On WebGPU, confirm
  that the asynchronous map callback completes between frames.

## Open questions / possible follow-ups

- Transparent-background export (alpha PNG) vs. the current opaque clear + IBL
  dome.
- 16-bit / EXR HDR output (current export is 8-bit PNG matching the screen).
- Letterbox the live window during an export when the output aspect differs from
  the window (currently the in-progress preview can look stretched for a few
  frames; the exported file is always correct).
