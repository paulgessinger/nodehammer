# Zensical documentation site

`zensical.toml` owns the site settings and navigation. The build stages sources
in a temporary directory, then invokes Zensical without modifying this checkout:

- `index.html` is the animated detector gallery. The generator fills the grid in
  `gallery/index.html` from `gallery/detectors.toml` and the available publications.
  The full site uses relative viewer URLs. Documentation-only builds use the
  hosted nodehammer viewers.
- `overview.md` is generated from the repository `README.md`, keeping one source of
  truth. Its logo is copied locally; other repository-relative links point to
  GitHub until those documents are migrated into the site.
- `catalog.md` is generated from `examples/catalog.toml`. When CI results are
  supplied, it includes the published viewers, validation results, and provenance.
- Add future hand-written pages under `docs/site/pages/` and register them in
  `zensical.toml`. The index, overview and catalog are reserved generated pages.
  Existing design notes elsewhere in `docs/` are not automatically published.

Build documentation without detector inputs or a WASM build:

```bash
uv run --no-project --with zensical==0.0.71 python scripts/build_example_gallery.py \
  --site build/docs-site
python3 -m http.server --directory build/docs-site 8000
```

For a local preview, `just gallery` builds and serves the same site on loopback.
The catalog in this mode lists available presets and inputs, without claiming
validation or linking to missing local viewer publications. Use a separate
output directory from the complete gallery.

After `just wasm-release`, run `just pages-site` to build the gallery with the
local app and ODD viewers. Other cards use the hosted viewers. Serve the result
with `python3 -m http.server 8000 --bind 127.0.0.1 --directory build/pages`.

To include local example publications, run
`just pages-site build/pages Release build/example-results build/fccee-results`.
Only cards with matching publications appear, plus ODD. The catalog still lists
every supplied preset. See [the example build](../../examples/README.md) for the
CI invocation and input requirements. The site keeps the `app/`, `odd/`,
`odd-simple/`, and `viewers/` URLs, with the catalog at `catalog.html` and
validation results at `results.json`.

## Animated previews

The page, transparent wordmark and six previews come from the
[original detector gallery](https://claude.ai/artifact/Nr1YyJAyco4suKPFSUJUk6).
The IDEA preview was regenerated with the corrected simplified calorimeter
geometry. The site builds its own viewer and uses each publication's
`nh_manifest.json` to locate the archive.

The rotating showcase and grid share a Three.js canvas. Three.js is pinned on
jsDelivr. Cards load their models near the viewport and remain regular links
if WebGL or the CDN is unavailable. Opening a card moves its model to the
full-screen canvas and sends the camera pose to the embedded viewer. The page
fades to the live view on `nh:ScenePresented`. The comparison slider and return
animation use the viewer's latest camera. See [the embed protocol](../viewer-embed.md).

The GLBs in `gallery/models/` are static previews. To refresh one, use the
simplified preset and its corresponding NHB input. For example, from the
repository root with nodehammer and gltfpack 0.24 on PATH, run

```bash
nodehammer convert -i odd.nhb.zst -c fixtures/configs/odd_simple.toml \
  --wedge-cut 0 90 -o build/odd-preview.glb
gltfpack -i build/odd-preview.glb -o docs/site/gallery/models/odd-simple.glb -mi -cc
```

The FCC-ee inputs use `fixtures/configs/fccee/<model>/simplified.toml`.
For IDEA o2, use the full NHB or the detailed publication's `selected.nhb.zst`.
The old simplified archive lacks the towers needed to fit the calorimeter sectors.
ATLAS and sPHENIX use the matching example's `selected.nhb.zst` and
`scene.toml`. Add `-vpf -vp 16` for those models to retain thin features.

In `gallery/detectors.toml`, each table name is a GLB basename. Set
`publication` to the matching viewer key and `unit` to the glTF export scale.
The gallery derives camera distance from the preview bounds. Table order
sets the grid order and `hero` sets the rotation order. Update `nodes` and
`tris` when replacing a preview.
