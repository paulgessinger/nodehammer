# Calorimeter moiré, material prefiltering and hull LOD

The viewer combines a material filter, per-instance hull level of detail
(LOD) and [progressive antialiasing](../README.md#progressive-antialiasing)
for still views. The [ODD calorimeter config](../fixtures/configs/odd/calorimeters.toml)
enables stack averaging on merged staves.

## The problem

At distance the calorimeter staves shimmer with strong moiré. Investigation
(see Diagnosis) split it into two independent axes:

1. **Shading aliasing** — the cycling absorber/scintillator/readout layer
   colors (esp. thin bright layers) are a high-frequency *material* signal that
   aliases; plus specular/normal highlight shimmer on the faceted surfaces.
2. **Geometric coverage aliasing** — the thin slab edges and the sub-slab air
   gaps: *which triangle wins each pixel*, decided before shading. This is the
   dominant residual when zoomed out.

Two axes ⇒ two families of fix. Material-space tricks (averaging, roughening)
only ever touch axis 1. Axis 2 needs supersampling or geometric LOD.

## Diagnosis (conclusions, so we don't relitigate)

- MSAA / render-scale SSAA only **relocate** the moiré ("it dances") because a
  fixed sample grid can't reach Nyquist on sub-pixel geometry. Confirmed live.
- **Progressive AA** improves geometric coverage by averaging subpixel
  samples of a still view. The viewer resets the average on motion.
- The thin bright "white slice" layers are **albedo**, not specular — so
  albedo averaging is the right tool for that part.
- Overdraw was already removed by `drop_coincident_faces` on the interior
  faces; the remaining gaps are **not coincident** (air-separated), so
  `drop_coincident_faces` can't touch them.
- FXAA acts on image edges after shading. It cannot restore subpixel
  coverage of the gaps. The prefilter acts per pixel while hull LOD
  replaces the geometry of each distant stack.

## ODD geometry structure (verified via `nodehammer inspect tree`)

```
ECalBarrel [subdetector]            <- the ring (CONCAVE, has beam hole)
  stave1 .. stave16                 <- each stave IS a ~22.5° azimuthal wedge
    stave_inner_0
      layer1_0 .. layerN
        slice1_0 .. slice8_7 [leaf] <- the slabs (8/layer ECal, 4/layer HCal)
```

- HCalBarrel: same shape. Endcaps: `stave_outer_0..15` (16 petal-wedges).
- **The wedge IS the stave** (~16/ring, direct children of the subdetector).
  There is NO intermediate "group of staves" node. So the config-clean hull
  granularity is the existing `stave*` rule; the only coarser node is the whole
  (concave) subdetector.
- `merge_descendants` is already tagged on the `stave*` rules
  (`fixtures/configs/odd/calorimeters.toml`).

## Implementation

- **Overdraw diagnostic heatmap** (`DebugView::Overdraw`). Scene
  re-renders through an additive/no-depth pipeline; composite maps the per-pixel
  fragment count through a jet ramp. View panel → debug view → "overdraw" +
  range slider.
- **Material-stack prefilter** (axis-1 shading fix):
  - Config flag `average_material_stack` (per-rule, gated on `merge_descendants`,
    independent of `drop_coincident_faces`). Full TOML + Lua plumbing. Tags
    merged stack meshes with a `StackAverage` (avg color + feature size).
  - Scene shader blends albedo toward the average once the pixel footprint
    outgrows the feature size; plus specular AA (roughen with the same footprint
    factor + geometric specular AA from normal variance).
  - Runtime toggle `enable_material_prefilter` + `material_prefilter_scale`
    slider. Enabled on ECal/HCal staves in the ODD config (tracker excluded).

### Hull generation and selection

- **`convexHull(points)`** helper in `boolean_tessellator.cpp` — manifold
  `Hull()` + `manifoldToMesh` → flat-shaded watertight proxy. (Manifold has
  ONLY convex hull; concave shapes must be recovered with `Hull() - solid`
  booleans, e.g. `Hull(allStaves) - beamCylinder` for the subdetector shell.)
- At merge time, for each `average_material_stack` stack, also build the convex
  hull of the whole stack, paint it the stack average (matte, metallic 0,
  roughness 1), and attach it as `RenderNode::lodProxyBindings`. Instanced per
  prototype via the merge cache (`MergeResult{detail, proxy}`).
- [`HullFade`](../src/viewer/scene_visibility.hpp) measures the projected
  size of each instance's bounding sphere. The renderer draws detailed
  slabs up close and the hull farther away. Within the transition band it
  draws both representations using complementary dither patterns.
- **Cut-invariant, shape-agnostic average**: `C_avg` is **volume-weighted**
  (divergence theorem over each slab mesh), NOT area- or thickness-weighted.
  - Area-weighting was cut-sensitive (a phi wedge cut changes the tessellated
    faces → the cut scene's hull got a different color than the base scene).
  - Thickness-weighting (min-bbox-dim) fixed the cut issue but assumed thin flat
    axis-aligned plates.
  - Volume assumes nothing about shape, is invariant to a proportional phi cut
    (same volume fraction removed from every slab → ratios preserved), and
    matches thickness/area weighting for uniform thin plates. This is the
    current choice.
  - Feature size still uses the min-bbox-dim thin-plate heuristic, but it only
    sets the prefilter transition distance (tunable via the scale slider), not
    the color — much less sensitive.

## Try it on the Open Data Detector

After a [native build](../README.md#building), run this command from the repository root.

```sh
build/RelWithDebInfo/nodehammer viewer -i odd.nhb.zst -c fixtures/configs/odd.toml open
```

Open **View > Render Quality** and try the following controls.

- **hull LOD** is on by default. Zoom out to see the coarse representation.
  **hull switch (px)** sets the midpoint of the transition (default 64 px)
  and **hull fade band (px)** sets its half-width (default 24 px).
  **force hull (debug)** shows all available hulls at any distance.
  Disable hull LOD to compare with the detailed layers.
- **stack prefilter (AA)** smooths the material colors. Under PBR,
  [calorimeter filter](../README.md#calorimeter-reflections) also controls
  how much metallic reflection survives as the layers become unresolved.
- **progressive AA** averages subpixel samples once the view is still.
  Set it to 1 to isolate the effect of the moving-view controls.

## Key files

- `src/tessellation/tessellation_pass.cpp` — `tessellateMergeDescendants`:
  `StackAverage` (volume-weighted C_avg + percentile feature size), hull proxy
  gen, `MergeResult` cache.
- `src/tessellation/boolean_tessellator.{hpp,cpp}` — `convexHull`.
- `src/ir/render.hpp` — `StackAverage`,
  `RenderNode::lodProxyBindings`.
- `shaders/scene.glsl` — prefilter blend + specular AA (`stack_prefilter`,
  `mode_flags.w` enable).
- `src/viewer/scene_renderer.{hpp,cpp}` — `GpuMesh` stack fields,
  `DrawGroup::LodRole`, LOD-gated cull/draw, `RenderFlags::{material_prefilter,
  material_prefilter_scale, lod_hull_enable, lod_hull_force}`.
- `src/viewer/render_quality.hpp` — the runtime toggles/sliders.
- `src/viewer/ui/view_panel.cpp` — the UI controls.
- `fixtures/configs/odd/calorimeters.toml` — `average_material_stack = true` on
  the calo stave rule.
- config plumbing for `average_material_stack`: `config_ast.hpp`,
  `config_keys.hpp`, `config_loader.cpp`, `lua_config.cpp`, `config_writer.cpp`.

## Open questions / caveats

- Hull convexity: a stave wedge's inner arc is chorded straight by the convex
  hull (bulges toward the beam). Likely invisible at LOD distance / occluded;
  `Hull() - beamCylinder` is the fix if not.
- Inter-wedge gaps remain at the per-stave hull level; only the subdetector
  shell would close those. A coarser shell could use the mother volume
  or a hull of all staves with the beam cylinder subtracted.
- A separate config flag for hull generation could make it independent of
  `average_material_stack`. The two viewer toggles already work independently.
