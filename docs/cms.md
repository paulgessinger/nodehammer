# Comparing CMS 2018 imports

The [benchmark script](../scripts/benchmark_cms.py) downloads a checksum-pinned
[CMS 2018 GDML file](https://github.com/celeritas-project/regression/blob/7b88994ee77afb926a0f8c687bcfddd8f0fcf1d3/input/cms2018.gdml)
from Celeritas and exports it with ROOT in centimetres. This gives TGeo and
Geant4 the same detector. Both files come from one source, so this comparison
cannot establish agreement with an independent CMSSW export. No CMS account,
CVMFS mount or lxplus session is needed.

## Run locally

Use Python 3.9 or later and put a GDML-enabled `root` on `PATH`. Configure
the native build with `NODEHAMMER_BUILD_TESTS`, `NODEHAMMER_WITH_TGEO` and
`NODEHAMMER_WITH_GEANT4` enabled. For screenshots also enable
`NODEHAMMER_WITH_VIEWER`. Run from the repository root in the build environment.

~~~sh
cmake --build --preset conan-relwithdebinfo --target nodehammer nodehammer_cms_bench
python3 scripts/benchmark_cms.py
~~~

Use `--build` to point at a binary directory other than `build/RelWithDebInfo`.
The benchmark is excluded from the default build and CTest. It downloads data
only on request and writes into `build/cms` unless you pass `--output`.
Add `--shots` to render both samples with backface culling forced on. The
viewer needs a working graphics device. Inspect the two PNGs side by side.

### Separate builds

Use `--prepare-only` on a machine with ROOT to create `cms2018.gdml` and
`cms2018.root`. In the output directory, import each file with a CLI that
supports its format. Disable deduplication to retain the source shape counts.

~~~sh
echo 'deduplicate_shapes = false' > cms2018-import.toml
nodehammer convert -i cms2018.root -c cms2018-import.toml -o cms2018.root.nhb.zst
nodehammer convert -i cms2018.gdml -c cms2018-import.toml -o cms2018.gdml.nhb.zst
~~~

Place the two compressed scenes in `build/cms`. From the repository root run
`python3 scripts/benchmark_cms.py --from-nhb`. This stage needs the CLI and
benchmark target but can run without ROOT or Geant4.

## What the comparison checks

- Each scene must have 2,104,795 placements including the world, 385 materials
  and 4,608 shapes before deduplication. Unknown shapes and mesh fallbacks fail.
  Geant4 keeps additional logical volumes for reflected copies.
- The benchmark walks both hierarchies in daughter order. It compares shape
  types and parameters, daughter counts, material densities and world transforms
  across 585,439 reflected placements and all ordinary placements.
  Position differences must be below 1e-5 cm
  and differences between corresponding basis vectors below 1e-7.
- It compares paired endcap corners for 1,107 traps, dimensions and outward
  normals for 144 cut tubes, and transforms of Boolean operands. Every trap and
  cut tube must tessellate to a closed Manifold solid with positive volume
  and unit normals.
- The [sample selection](../fixtures/configs/cms2018.toml) exports pixel
  endcap rings and mirrored ECAL barrel crystals with geometry fallback disabled.
  All 3,612 GLB instances must have positive determinants, matching transforms
  and matching local mesh bounds. Each instance's local mesh surface area must
  agree within a relative tolerance of 1e-5. The script reports compressed
  scene sizes, elapsed times and, on POSIX, peak child memory use.

The surface area check covers the sample selection and allows different
triangulations. The sample colors are for inspection. A full export without
material rules uses nodehammer's grey default.
