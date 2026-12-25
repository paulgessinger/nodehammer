# GDML through Geant4

Enable `NODEHAMMER_WITH_GEANT4` to read `.gdml` files, or select the importer
explicitly with `--input-format gdml`. The implementation calls `G4GDMLParser`
and translates its geometry objects; it does not interpret GDML XML itself and
has no dependency on ROOT or DD4hep. The Geant4 installation must include GDML
support (CMake component `gdml`). The ordinary wheel keeps this backend disabled.

```sh
nodehammer inspect --output-format json summary -i detector.gdml
nodehammer convert -i detector.gdml -o detector.nhb -o detector.glb
```

## Representation and coverage

The importer preserves logical-volume sharing, physical placement names,
transforms, material names and density, and placement copy numbers as
`copyNumber` tags. Pointer suffixes in source names are retained. Source system
is `geant4`. Geant4 lengths are converted to nodehammer's centimetres, density
to g/cm³, and angles remain radians. GDML expressions, references and units are
resolved by Geant4.

Boxes, tubes, cones, trapezoids (`G4Trd`), parallelepipeds (`G4Para`), tori,
polycones, historical/Z-plane polyhedra and union/intersection/subtraction solids
map to parametric semantic shapes. Boolean operand displacement is preserved.
Geant4's internally scaled polyhedra radii are converted to nodehammer apothems.

`G4ExtrudedSolid` retains its polygon (including concave outlines) and all Z
sections, offsets and scale factors. `G4GenericTrap` and `G4Trap` retain their
paired four-vertex endcaps. These shapes survive JSON and NHB round trips without
an import-time mesh. Extrusions and planar traps tessellate exactly apart from
floating-point rounding. Twisted generic-trap sides are bilinear surfaces.
The tessellator uses a common strip count based on the variation between
corresponding edges and the generic trap tolerance.

`G4CutTubs` preserves the angular sector and both inclined end planes, including
inside Boolean solids. It shares the `cut_tube` representation with `TGeoCtub`.
The tessellator samples the circular walls at the requested resolution and
projects their endpoints onto the planes.

For `G4ReflectedSolid` wrappers created with `G4ReflectZ3D`, the importer keeps
the underlying solid and moves the reflection into the placement. It compensates
daughter transforms to preserve their world positions. The render pass mirrors
shared meshes, normals and triangle winding so backface culling works on both
sides. See the [CMS comparison](cms.md) for a real detector example.

Remaining solids, including other reflection transforms and generic R/Z-contour
polyhedra, use
`G4VSolid::GetPolyhedron()` and become triangle meshes, with an `NH0112`
informational diagnostic. Their mesh resolution is fixed at import time by
Geant4; nodehammer's later circle-resolution setting cannot refine them. A solid
without a usable Geant4 polyhedron fails the import.

NHB files containing extrusions or generic traps require the NHS9 parametric-shape
feature. Cut tubes require the NHS9 cut-tube feature. Legacy NHS8 writing cannot
encode these shapes.

Replica and parameterised placements currently fail explicitly (`NH0110`),
rather than importing only one copy. Sensitive-detector bindings, optical
properties, GDML auxiliary metadata and material composition are not translated.
GDML schema validation and overlap checks are not enabled during import; a
remote schema URL is not needed. Geant4 still performs its normal semantic
checks when constructing solids and volumes.

## Lifetime and diagnostics

The importer serializes access with a non-blocking lock; concurrent nodehammer
GDML imports fail. Applications must also avoid concurrent external Geant4
geometry mutation. Existing material, element and isotope names are temporarily hidden during the
read so references resolve to the new file's definitions, then restored before
conversion. The exception handler and Geant4 output streams are restored
on success and failure. Backend warnings become `NH0111` diagnostics, fatal
Geant4 exceptions become `NH0110` errors, and parser progress stays out of stdout.

Only newly allocated solids and physical/logical volumes are deleted after
conversion, including after parser errors; pre-existing geometry remains owned
by its caller. Geant4 material, isotope, element and other global tables remain
process-owned because backend caches may reference them. For large batches,
separate CLI processes bound this retained state. The returned semantic scene
contains no Geant4 pointers.

The importer clears Geant4's reflection mappings before deleting imported
volumes, even if conversion fails. Geant4 can only clear the entire mapping.
If the host already has reflected volumes registered, the importer returns
`NH0110` and leaves those mappings intact. Run the GDML import in a separate
process in that case.

## Homebrew development build

After installing the repository's Conan dependencies (see the main README):

```sh
conan install . -s build_type=RelWithDebInfo --build=missing \
  -c tools.cmake.cmaketoolchain:generator=Ninja -o '&:viewer=True'
cmake --preset conan-relwithdebinfo -GNinja \
  -DNODEHAMMER_BUILD_TESTS=ON -DNODEHAMMER_WITH_VIEWER=ON \
  -DNODEHAMMER_WITH_DD4HEP=ON -DNODEHAMMER_WITH_GEANT4=ON \
  -DDD4hep_DIR="$(brew --prefix dd4hep)/cmake" \
  -DGeant4_DIR="$(brew --prefix geant4)/lib/cmake/Geant4" \
  -DROOT_DIR="$(brew --prefix root)/share/root/cmake"
cmake --build --preset conan-relwithdebinfo
```

Homebrew DD4hep's plugins live under `lib/dd4hep`. Set their runtime search path
when running DD4hep tests or imports:

```sh
export DD4hepINSTALL="$(brew --prefix dd4hep)"
export ROOT_INCLUDE_PATH="$(brew --prefix dd4hep)/include${ROOT_INCLUDE_PATH:+:$ROOT_INCLUDE_PATH}"
export DD4HEP_LIBRARY_PATH="$(brew --prefix dd4hep)/lib/dd4hep"
export DYLD_LIBRARY_PATH="$DD4HEP_LIBRARY_PATH${DYLD_LIBRARY_PATH:+:$DYLD_LIBRARY_PATH}"
export ROOT_LIBRARY_PATH="$DD4HEP_LIBRARY_PATH${ROOT_LIBRARY_PATH:+:$ROOT_LIBRARY_PATH}"
ctest --test-dir build/RelWithDebInfo --output-on-failure
```

GDML itself needs neither a DD4hep environment nor Geant4 physics datasets.
The tests under `[gdml]` cover shared placements, expression evaluation, mixed
units, placement and boolean rotations, facet winding, copy numbers, repeated
imports, failure recovery, changed material definitions on reload, clean JSON stdout and
NHB serialization.

The local sPHENIX integration input is not stored in this repository. Its Geant4
probe reports 965 logical volumes and 41,269 physical occurrences, with a world
bounding box of ±500 cm in x/y and ±550 cm in z. The importer preserves those
counts and dimensions. Rendering this detector also exercises boolean trees
deeper than 32 levels; the tessellator evaluates these operand graphs iteratively,
with shared-operand caching and explicit cycle detection.

The parametric regression fixture compares signed mesh volumes and surface
positions against Geant4, checks closed oriented edges and Manifold acceptance,
and covers partial tori/polyhedra, concave multisection extrusions, twisted traps,
collapsed trap edges, and general traps. The sPHENIX input's 12 extruded solids
and 24 generic traps now import parametrically with no `NH0112` fallbacks.
