# Unified SDF & Volume Field

## Current verification boundary

| Path | Verified without the Windows engine | Not verified or not implemented |
| --- | --- | --- |
| Field Studio solids and graphs | CPU field evaluation, meshing, file round trips, and editor wiring for standard mesh placement | Native interaction and scene round trip for newly added paths |
| Planet terrain | Finite same-resolution windows, fixed mixed-resolution Earth patch, a closed relief globe, transition seams, and regional hydraulic erosion | An orbit-to-ground planet, moving mixed-resolution cut, and production GPU residency |
| Global optics | Real software Vulkan sky and depth-limited atmospheric shading, with reference checks | Native terrain/atmosphere/cloud composition and performance |
| Sea level | CPU sea shell on the terrain grid and single-interface Fresnel/Snell/absorption reference | Scene water, trench depth, shadows, reflection and refraction integration |
| GPU-enabled field paths | Isolated shader execution or source-level D3D12 integration, as described below | Native D3D12 launch, RTX 3050 frame time, memory use and long-run behavior |

Run `python3 -B tools/test_unified_field_cpu.py` for the portable suite.
Fixtures modeling ECS/D3D12 calls are distinct from tests that execute
compiled shaders on software Vulkan. Neither measures actual GPU FPS or
VRAM. Keep new experimental rendering paths off for native use until tested.

## Field and mesh contract

- Local samples use double coordinates and the negative-inside convention.
  Quantity and distance guarantees are separate. Hard CSG retains a conservative
  bound when its operands have one; it must not be relabeled as exact. A general
  density or noise field cannot supply a sphere-tracing step without a proven bound.
- CPU extraction is the fallback and reference for GPU generation. It
  samples a finite, explicitly bounded lattice, shares indexed edges and rejects
  invalid values or output over its limits. Regular SDF extraction and the
  separately validated mixed-resolution terrain cut use different contracts.
- The original presets are Rounded Arch, Carved Rock and Organic Ring.
  They exercise Boolean operations and holes. They are neither a planet demo
  nor physically eroded terrain.
- Reuse the standard Mesh/Transform/Material components and upload route;
  scene and prefab serialization preserve the baked geometry, not the recipe.
  Versioned recipe and graph assets retain authoring inputs independently.

## Reuse and integration gates

| Area | Existing path to extend |
| --- | --- |
| Scene, material, GPU-driven and DXR | PrimitiveGeometry custom CPU vertices, normal MeshComponent ingestion, GpuScene/meshlets and triangle BLAS. Use those paths first; compare a procedural-AABB intersection path only if measurements justify it. |
| Mesh Shader / ExecuteIndirect / Virtual Geometry | Keep ordinary fallback; compare meshlet and VG paths with the same surfaces. No second meshlet streamer, and no assumption that a baked source automatically enters VG. |
| MegaLights / ReSTIR GI / Radiance Cache / NRD / VSM / TSR | Keep existing GBuffer, motion, depth and lighting consumers active. Validate generated mesh motion, depth, shadow and ray-hit consistency. |
| Procedural Studio / Material Node Graph / Blueprint / UNA | Reuse the existing noise and serialization/codegen patterns; don't maintain two noise libraries or round-trip physical inputs through color pins. Expose typed graph operations only when their CPU/GPU semantics match. |
| NaturalScience / Clouds / Atmosphere | Adapt ScientificField and SparseField at explicit SI, grid and boundary conventions; do not inherit X/Z wrapping for a finite field by accident. Reuse atmosphere/cloud lighting; keep extinction and density distinct. |
| RenderGraph / Texture Streaming | Reuse queue, fencing, memory-budget and request controls. Do not call a compute pass asynchronous overlap until proven. Account for in-flight, retirement, and BLAS scratch in peak VRAM. |

## Following milestones

1. Same-resolution planetary chunks on a common integer lattice, with double
   planet-local anchors and camera-relative float output. Verify shared faces,
   deep caves, protrusions, and reference surfaces before enabling culling.
2. 2:1 neighbor balance and a transition mesh. Hold the parent until children
   plus their transition geometry are ready. Compare GPU count / prefix / write
   against the CPU reference, with finite queues and overflow behavior.
3. Build continental and drainage maps before adding local rock detail.
   Evaluate the existing height-map erosion stages on a consistent map or tiles
   with borders; do not independently erode neighboring chunks.
4. Integrate optical fields and planetary atmosphere. Then add a versioned graph
   asset and expand authoring functions and presets based on measurements.

References: [neural-planetoid](https://github.com/3merillon/neural-planetoid),
[GPU Gems 3 terrain](https://developer.nvidia.com/gpugems/gpugems3/part-i-geometry/chapter-1-generating-complex-procedural-terrains-using-gpu),
[Transvoxel](https://transvoxel.org/),
[Pinionfall](https://pinionfall.com/),
[OpenVDB](https://www.openvdb.org/documentation/doxygen/overview.html),
[Hart, Sphere Tracing](https://graphics.stanford.edu/courses/cs348b-20-spring-content/uploads/hart.pdf).
The sources inform design; the first slice does not import their code or tables.

## Verification

Run the portable C++ checks from the repository root (Linux or another shell
with a C++17 compiler):

```sh
for test in core surface presets; do
  c++ -std=c++17 -O2 -Wall -Wextra -Werror -pedantic -Isource "tools/test_field_$test.cpp" -o "/tmp/field_$test" &&
  "/tmp/field_$test" || exit 1
done
```

The editor entry is **プロシージャルエディター → Field Studio**. The CPU-only
[mesh-bridge regression](../../tools/field_mesh_bridge_cpu_test/README.md)
covers the three presets across all 33 editor resolutions, substituting the
final ECS lookup and GPU upload. The CPU extractor and conversion are real.

For Windows acceptance, launch the engine on a scene with a floor, reflective
surface and moving light. Generate each preset in the procedural editor and
place it at an intersection with a normal mesh; inspect depth, winding, shadow
and reflection with existing rendering features left on. Save and reload the
scene and a prefab. Verify undo/redo and scene switch. Check memory after repeated
generation, undo, and scene teardown. Record the adapter, output resolution, CPU
and GPU frame times, and working memory; compile and unit checks do not replace
this test. Planet, LOD, scattering and world-origin acceptance apply only after
those features exist.

## Planetary CPU reference

The planet-local field uses a double-precision reference radius and an injected
elevation sampler. Close to the reference surface, it computes radial altitude
with a compensated squared difference rather than rounding the radius first.
Canonical integer chunk samples are shared by both sides of an edge. Matching
grid samples do not stitch mixed LOD tessellations. A common binary spacing
also lets this initial surface mesher reconstruct positions identically from
local floating bounds; arbitrary spacings should use the integer address at
sampling time instead of reconstructing a grid independently.

The Earth-like relief uses existing Procedural Studio 3D noise with domain
warping, continent/shelf/ocean shaping, and masked ridged mountain bands. This
is synthetic relief, not erosion, a river network, caves, or an editor preset.
The near-terrain chunks in the validation use the production CPU extractor
with 256 m spacing; that grid is a numerical test, not the target ground LOD.
Relief noise uses float inputs and does not guarantee centimeter-scale features,
even though the radial reference is calculated in double.

```sh
for test in field relief field_chunks; do
  c++ -std=c++17 -O2 -Wall -Wextra -Werror -pedantic -Isource "tools/test_planet_$test.cpp" -o "/tmp/planet_$test" &&
  "/tmp/planet_$test" || exit 1
done
```

The current mesh extraction uses fixed tetrahedra. Transvoxel regular and
transition cells must be treated as a matching pair: appending the transition
table to a tetrahedral regular mesh does not guarantee a shared contour.
The atmosphere and cloud implementations currently use a fixed shell and
world-up height; they must become planet-local before a global orbit-to-ground
render can be validated. Keep the renderer's existing reverse-Z pipeline.

### Two-tile baked planet preview

Choose **Planet Patch (Baked)** in Field Studio, then generate and add a mesh.
This option samples two adjacent 32³ tiles on the same planet lattice. It
preserves their relative locations, rebases both to one point, rotates them
to Y-up, and uses a uniform display scale of 4,096 m per scene unit. It is an
ordinary scene mesh, not a streamed view. There is no editable globe,
mixed-LOD transition, world origin shift, or special planet material yet.

The bounded patch builder keeps the old result on failure, distinguishes
inside/outside culls, and skips relief evaluation only when the whole AABB is
provably outside the maximum radius or inside the minimum radius. That promise
depends on the height sampler respecting the planet's displacement bound.
The current same-LOD tests compare every shared boundary edge after converting
to engine-sized float coordinates. They do not replace Windows visual QA.

```sh
for test in patch patch_preview; do
  c++ -std=c++17 -O2 -Wall -Wextra -Werror -pedantic -Isource "tools/test_planet_$test.cpp" -o "/tmp/planet_$test" &&
  "/tmp/planet_$test" || exit 1
done
```

### Same-LOD camera-following preview

The separate **惑星地形の追従プレビュー（試験）** toggle streams a bounded tangent
patch around the editor camera, not the whole globe. A request covers four
adjacent 32³ tiles, each with 1,024 m sample spacing. The window moves on the
existing lattice as the camera crosses a tile boundary, with hysteresis to
avoid rebuilding on small camera motions. Outside the supported range, the
last window remains visible. This preview has a fixed seed and scale, and is
not saved into the scene or replaced by the baked placement command.

The worker builds geometry away from the ECS and graphics device. There is
one running job and at most one queued replacement; only the newest relevant
revision can enter the render-thread upload. The previous ECS mesh remains
visible on failure. On success it is retired through a bounded list held
until the graphics submission fence completes. The expanded vertex-buffer
limit is 8 MiB per set; it is not a bound on total VRAM (in-flight buffers,
mesh data and ray-tracing allocations also count). Entering Play Mode,
switching scenes, or using Undo/Redo stops this transient editor preview.
The history operation stops it before capturing the inverse action so a
recycled preview ID cannot stand in for an authored object. Re-enable the
toggle to resume the preview after Undo/Redo.

```sh
for test in patch_stream patch_publish; do
  c++ -std=c++17 -O2 -Wall -Wextra -Werror -pedantic -pthread -Isource "tools/test_planet_$test.cpp" -o "/tmp/planet_$test" &&
  "/tmp/planet_$test" || exit 1
done
c++ -std=c++20 -O2 -Wall -Wextra -Werror -Itools/field_mesh_bridge_cpu_test/stubs -Isource \
  tools/test_planet_patch_live.cpp -o /tmp/planet_patch_live &&
  /tmp/planet_patch_live
```

The portable tests cover CPU worker ordering, cancellation, valid camera windows, bad inputs, and
publication with test doubles. Windows acceptance still requires moving the
editor camera repeatedly across patch boundaries, rapidly changing direction
while generation is in flight, toggling the preview, and switching or saving
scenes during generation. Verify the DX12 debug layer, rendering and retirement
in multiple in-flight frames; then measure CPU/GPU latency and peak VRAM.

## Additional portable shape evaluators

`rendering/field/fieldshapes.h` adds analytic rounded box, segment capsule,
capped cylinder, capped cone/frustum and plane distances. An ellipsoid with
unequal radii returns a conservative bound, not the exact Euclidean distance;
a gyroid is an uncertified signed isosurface. Gyroids can be extracted, but
their raw values must not be used as ray steps. These are C++ evaluators, not
new presets or GPU passes.

Nonuniform scale reduces the bound by the smallest scale factor. Smooth
CSG, mixed-shape morphs and displaced samples are uncertified signed
isosurfaces. The displacement input can come from the existing Procedural
Studio noise evaluator; no noise implementation is duplicated here.

```sh
c++ -std=c++17 -O2 -Wall -Wextra -Werror -pedantic -Isource \
  tools/test_field_shapes.cpp -o /tmp/field_shapes && /tmp/field_shapes
```

## CPU references for the next integration pass

- The same FieldCore sample type distinguishes absolute kelvin, pascal,
  water mass fraction (not relative humidity), emission, extinction and
  discrete material IDs. Vector and velocity samples use a separate value
  representation. The affine scalar and rigid-flow evaluators validate SI
  values without adding a new simulation or changing ScientificField.
- `fieldtrace.h` clips local-space rays to an AABB. It advances only with
  certified distances, distinguishes near-surface proximity from bracketed
  roots, and reports budget/precision failure rather than switching to an
  unsafe minimum step. A supplied continuous implicit function can refine a
  caller-proven bracket without using its values as step lengths.
- `volumeoptics.h` solves piecewise-constant Beer–Lambert attenuation, local
  emission and single scattering with normalized Henyey–Greenstein for a
  scalar radiance channel. Direct-light visibility is a caller input. It is
  not an engine draw pass or a multiple-scattering model.
- `planeterosion.h` applies the same excess-slope thermal transport used in
  Procedural Studio on a bounded metric height patch. The halo width equals
  the iteration count so independently cropped neighboring patches can agree
  exactly. It is not hydraulic erosion or a cube-face crossing.
- `test_planet_transition_topology.py` is a reproducible proof fixture for
  adapting the existing tetrahedral sample faces to 2:1 regions. Its exact
  integer/rational checks cover face, edge and corner contacts, including
  zero-valued samples. A deliberately broken edge-sharing version must fail.
  The tested recipe is not yet the engine's streaming transition mesh.

Run from the checkout, without DirectX or Windows:

```sh
for source in tools/test_physical_fields.cpp tools/test_field_trace.cpp \
              tools/test_field_volume_optics.cpp tools/test_planet_erosion.cpp; do
  exe="/tmp/$(basename "$source" .cpp)"
  c++ -std=c++17 -O2 -Wall -Wextra -Werror -pedantic -Isource "$source" -o "$exe" &&
  "$exe" || exit 1
done
python3 tools/test_planet_transition_topology.py
```

Run the current portable test suite as a single command:

```sh
python3 tools/test_unified_field_cpu.py        # GCC/Clang-compatible C++20 compiler
python3 tools/test_unified_field_cpu.py --list
```

These tests exercise geometry and data lifetimes. Some use ECS, file APIs or
graphics upload doubles and do not verify the native editor. The volume-ray
adapter skips only spans certified by the caller to contain neither extinction
nor emission. A zero-density sample by itself is not an empty-space certificate.

**Planet Patch (Thermal Erosion)** applies the halo-based erosion cache to the
same neighboring baked patch area. It is an opt-in, intentionally strong
example of downhill transport, not a water or weathering simulation. The
ordinary Baked mode does not use this cache. **Procedural Cave** and **Floating
Island** are closed meshes for authoring with the existing recipe format.

The adaptive CPU extractor takes a complete cut of a finite integer box,
checks its shared faces and quadtree/octree-style 2:1 boundaries before field
sampling, and extracts a closed mesh with exact integer node and edge keys.
The checked reference requires the isosurface to stay away from the box's
outer faces. It does not replace the resident terrain streamer. PlanetFrame
provides a CPU coordinate/floating-origin reference with explicit precision
failure before making a render float; it does not move the game camera.

The field graph compiler assigns a bounded program of up to 32 reachable
operations with the same 48-byte node ABI used by the HLSL evaluator. It can
produce a usable program or report validation errors without replacing the
last good program. The portable test checks the wire layout, evaluation
order and primitive semantics; the renderer still does not evaluate these
programs directly in a draw pass.

To compile the portable shader references and their parity fixtures, put an
official DXC on PATH or set `DXC` to its executable location:

```sh
python3 tools/test_unified_field_hlsl.py
python3 tools/test_unified_field_mesh_classify.py
python3 tools/test_field_volume_shader.py
```

The shader tests compile dynamic resource accesses and check fixed-value DXIL
results against the CPU contract. They do not dispatch on a device. The mesh
classifier counts allocation candidates; its upper bound is not the draw
count, particularly for zero-valued samples.

### Authoring a graph and baking the mixed-LOD sample

**Field Studio: ノード** in the procedural editor uses the existing NodeEditor canvas.
Place shape or CSG nodes, connect their surface pins to the single output, and
fix any reported compile errors. Generate a CPU mesh and inspect the wireframe
before choosing **シーンにメッシュを追加**. Operations are bounded; a graph that reaches the
bake box boundary is rejected as an open surface. Edits invalidate previous
bakes. Save a new `.fieldgraph` file to retain the nodes, links, output and
bake settings. Reopening resets canvas positions; it does not replace placed
scene geometry. Existing graph files are not overwritten. The graph has its
own 16-step edit history; placed meshes use scene save and scene Undo.

**Asteroid Cave (Mixed LOD)** is a separate baked preset. The cave and crater
regions use a finer lattice than the surrounding rock. This is a fixed closed
object, not a dynamic planetary cut. The portable mesh validation checks
opposite winding on mixed-resolution edges, including after float conversion.

### Software shader execution

For an optional Vulkan CPU-device integration test, follow the header of
`tools/test_unified_field_software_vulkan.cpp`. It dispatches the existing
compiled HLSL evaluator and the classify/validate/emit mesh stages over real
bound buffers and reads the results back. It rejects GPU devices deliberately
and runs the WaveOps comparison only if the CPU implementation supports it.
The test now computes both candidate and emitted offsets in the shader
pipeline. Its host reads the totals to set up the next fixture, but does not
build the mesh prefix. Passing this test does not validate DirectX 12, resource
view strides, or RTX performance.

The CPU open-pair extractor verifies one planar interface between two
independently built, adjacent mixed-LOD regions. It requires matching integer
keys and sampled values plus opposite edge winding and identical positions
and normals. The other external faces must remain in air. A stale field or
cut revision and a mismatch leave the previous accepted pair unchanged.
This is not yet a six-face atlas or the engine's terrain streaming path.

The separate mesh compaction passes validate both candidate and actual
exclusive offsets before copying only the generated prefix from each cell.
Source and destination must be distinct resources, with a UAV barrier
between validation and copy. Count the destination's 48 bytes per actual
triangle in the staging budget as well as the reserved source and retired
meshes. The optional Vulkan CPU test verifies dense output order and no
writes for rejected ranges. Its three-pass scalar scan covers up to 262,144
cells without WaveOps; a partial dispatch never marks its offsets publishable.
Resource scheduling and draw registration remain engine integration work.

The experimental **追従プレビュー** dropdown also supports a closed asteroid
whose refined region follows the camera. It uses the same bounded worker,
revision checks and GPU retirement queue as the same-LOD terrain cap. The
last visible mesh stays resident while the next one is built; a failed
transfer or a stale request cannot replace it. The editor camera may be
observed one tick later than its input. It is not planet-wide streaming.

The graph editor can export a current, successfully compiled graph with
**HLSLを書き出す**. This generates an include source using the field evaluator;
it does not compile or register a runtime shader in the Windows editor.
Existing files are never overwritten, and neither an edited nor undone
graph can export its older compiled result.


**Field Studio: ボリューム** displays a CPU preview of the emissive Nebula
field. The preview uses one background worker, keeps the last useful image
visible during a new bake, and supports separate display exposure and opacity
without reevaluating the field. It is an authoring view, not a scene volume or
a real-time fog pass.

### CPU shadow and occlusion reference

The field lighting reference measures equal-area rectangle visibility and
cosine-weighted finite-radius ambient occlusion with certified signed fields.
It does not evaluate a BRDF or supply final irradiance. Rays with invalid
samples, insufficient evaluation budget, or unresolved intersections do not
publish an occlusion value. Using this reference does not turn on shadows or
AO in the DX12 renderer. Run `python3 tools/test_unified_field_cpu.py field_lighting`
for the analytic sphere penumbra, roof occlusion and budget cases.

The Field Studio HLSL export also compiles in Slang without changing the
generated evaluator: include the exported file directly, or save the same
contents as a `.slang` module and import it. Add the repository's `shader/hlsl`
directory to the compiler include path. The generated file includes the shared
resource-free field operations; buffer-driven shaders still use
`UnifiedFieldEvaluation.hlsli`. Use
`DXC=/path/to/dxc SLANGC=/path/to/slangc python3 tools/test_field_graph_hlsl.py`
for the strict compiler checks. This is source interoperability, not a
Slang runtime or a shader compilation service in the editor.

### Volume recipe files

Use **Field Studio: ボリューム → レシピを保存 / レシピを開く** to move
a Glowing Nebula between editor sessions. A `.fieldvolume` v1 file preserves
the noise seed, the physical half extents in metres, and the emission intensity.
It does not contain the current view, exposure, render output, or a scene entity.
Loading a valid recipe queues a new preview and keeps the latest display on
screen until the new calculation is ready. A malformed file does not change the
recipe or preview. Saving does not overwrite an existing file.

### Finite terrain below the perspective camera

In **Field Studio → 追従プレビュー（試験）**, choose
**惑星の直下地形（有限・同一 LOD）**. The ordinary perspective camera
selects one 2×2×2 group of planet-local Cartesian tiles below it. Groups
near other longitudes and latitudes have the same fixed planet transform;
the camera and existing scene entities are not moved. One editor world unit
represents 4,096 m, placing mean sea level at y=0 on the +Y side. For the
+Z side, try camera position (0, −1555.42, 1557) and point at the surface.
The finite selection is independent of camera aim, and does not run for
an orthographic view.

Each group uses one LOD and the shared world lattice. Level changes and
new group positions retain the existing visible group until the replacement
is staged through the same single worker, upload and graphics fence path.
A group is not persisted. It is not a whole-planet renderer, a mixed-LOD
terrain frontier, an orbit scene transition, or a floating origin for the
engine. Native visual checks are still required.

### Optical texture export contract (runtime building block)

A volume recipe can be baked to a bounded RGBA16F, X-fastest optical lattice.
RGB is linear emitted radiance per metre and A is extinction per metre;
these are not interchangeable with condensate density. Extinction and
emission are independent, so an emission-only region still contributes light.
Outside the local bounds and exactly on a boundary face the sample is vacuum.
Node coordinates are remapped to texel centres before hardware interpolation.
The default 32³ data occupies 256 KiB and the capped 64³ data occupies 2 MiB,
before native alignment, buffering, or descriptors. This is a data-size
estimate, not a measured GPU allocation.

The packed HLSL sampler runs in software Vulkan and is compared against the
CPU interpolation. The `Texture3D` variant is DXC-compiled separately. A native
upload, froxel pass hookup, and scene entities are not enabled by this code.

### Development-only SDF viewport smoke test

To prepare a native DX12 smoke test, build x64 with the project's strict
sphere shader entry, then launch the editor in Deferred mode with
`DX12_UNIFIED_FIELD_SPHERE_PREVIEW=1`. Look at world position (0, 1.25, 5)
using a perspective editor camera. Only the diagnostic pass is opted in;
the preview does not appear in Play mode, forward rendering, or GPU
validation runs. It neither adds scene content nor changes other settings.
The default, with the variable unset, creates no preview resources and
records no preview work.

The pass uses the current jittered camera and the same six GBuffer targets
and writable depth as either the raster or compute GBuffer path. The R32
texture and D32 depth receive the same conservative depth; ties and existing
foreground geometry remain untouched. This is not a scene asset, does not
cast shadows or appear in the ray-tracing structure, and does not claim
general implicit surfaces or motion-vector correctness. A cloud software
Vulkan graphics fixture covers ordinary depth/occlusion and both
projections; the Windows smoke test, appearance in lighting, and GPU timing
remain to be run.

An independent native GPU optical preview can be opted into with
`DX12_UNIFIED_FIELD_VOLUME_PREVIEW=1`. Open Field Studio's existing volume
tab as usual. A CPU worker prepares a fixed 32³ optical texture on recipe
changes; orbit and exposure edits can reuse the source. The render thread
records one bounded optical image at a time and hands it back to the existing
display path after the actual graphics submission fence. Unsupported, rejected
or mismatched generations use the existing CPU preview, without replacing a
valid image with stale readback data. Legacy fog, scene compositing and
temporal history are unchanged. The native Windows path is not yet verified.

### Optional GPU surface mesh bake and regional hydraulic preset

For the development-only surface bake, set `DX12_UNIFIED_FIELD_GPU_BAKE=1`
and open the main Field Studio tab. **表面を生成 (GPU試験)** is available for
ordinary SDF recipes at up to 32 cells on each axis. Preset planet bakes and
higher resolutions still use the CPU button. The GPU route samples the
immutable field in local coordinates, records classification, scans,
emission and compaction on the ordinary direct list, then decodes only
after actual submission and completion. It does not block the UI for a
fence. An unsupported GPU path falls back to CPU extraction with the same
field and transform. It does not place an entity automatically.
Source-level hookups and portable/mock tests are verified;
the Windows device, final mesh appearance and timing still need testing.

**Planet Patch (Hydraulic Erosion)** is a separate fixed +X terrain sample.
Both adjacent tiles and their normal probes use one regional cache.
Droplets erode and deposit sediment on a 512 m chart with fixed limits.
This demonstrates regional hydraulic erosion, not independent per-tile
watersheds, global river generation, live LOD, or physically calibrated years
of weathering. The old Procedural Studio presets and unmodified planet
options were compared byte-for-byte against their previous CPU outputs.

### Standalone planetary sky image check

`UnifiedPlanetSkyPreviewCS.hlsl` maps a bounded perspective viewport onto
the same planet-relative frame as the terrain preview. It writes separate
linear radiance and transmittance plus validity and ground-hit flags. The
direct and sun-LUT routes use the same view integration. View or sun changes
do not invalidate a LUT for an unchanged physical atmosphere.

From the repository root on Linux with DXC, a Vulkan 1.2 driver and headers
available, set `PLANET_PREVIEW_IMAGES` to an existing writable directory to
save optional HDR PFM files and tone-mapped PPMs, then run:

```sh
sed -n '/^set -eu$/,/^\.\/test$/p' tools/test_planet_sky_preview.cpp | bash
```

The test exercises a low sun, orbital limb and rotated orbital limb, compares
the direct route against the cached route, and compares representative rays
against the double-precision CPU reference. These are software Vulkan checks,
not DX12 timings. Terrain stops rays at the reference sphere only; there is
no terrain color, scene depth, cloud compositing or native runtime hook.

**Weathered Rock Formation** is a regular, editable Field Studio recipe.
Procedural Studio noise and a tilted layer pattern shape a closed solid
with vertical runnels. The recipe can be saved/loaded and baked through the
same placement paths as the cave and floating island. Its evaluator is a
signed implicit field, not a certified distance. The appearance is
procedural weathering; no erosion simulation runs for this rock recipe.

### Finite mixed-resolution Earth terrain

The CPU adaptive pair now also supports an explicitly clipped ground window.
The caller supplies one solid bottom face; the opposite face must be empty.
Lateral exterior contours may end at the finite window edge, but a shared
edge between the independently baked halves must match by lattice support,
position, normal, and reversed winding. An exterior corner does not relax
interior stitching. The old all-exterior-air behavior remains the default.

The portable Earth-window case samples the engine's existing Earth relief
over a 40.96 × 24.58 km area in two orientations. It crosses 1,024 m and
2,048 m cells and checks the actual float-expanded mesh. This is a bounded
CPU mesh check, not a complete live planet cut or moving-camera LOD.

### Sea-level patch generation

The portable sea-level builder uses the same radial datum, chunk order,
spacing and local anchors as an existing terrain cohort. It produces a
separate zero-elevation shell; it neither alters terrain nor starts its
own stream. Empty matched batches are valid. Stale, mismatched, or
over-budget batches leave the previous result untouched. The numerical
chord bound describes ideal per-cell interpolation, not final depth
accuracy. Water has not been connected to a scene material, opaque terrain
occlusion, reflection, or refraction.

### Standalone aerial perspective over an opaque receiver

`UnifiedPlanetAerialSurfacePreviewCS.hlsl` reconstructs the ray endpoint
from an unjittered camera frame, the subtracted screen jitter and infinite
reverse-Z view depth. The source must be **unfogged linear RGB** plus raw
depth. It integrates only up to the visible receiver and applies RGB
transmittance once. A foreground hit in vacuum keeps the supplied color;
the opaque reference sphere hides any receiver at or behind it.

The software Vulkan test uses raw depths built from independent
double-precision triangle intersections. It tests foreground overlap,
ground, clear sky, vacuum, malformed depths and an exact depth tie.
Set `PLANET_AERIAL_IMAGES` to an existing writable directory to get
a side-by-side PPM, and run:

```sh
sed -n '/^set -eu$/,/^\.\/test$/p' tools/test_planet_aerial_surface.cpp | bash
```

This does not change native scene composition, read D32 directly, or
accept already-fogged SceneColor.

The opt-in indexed GPU-mesh decoder shares only bit-exact positions from
validated lattice readback. It retains per-face fallback normals at singular
points; the expanded triangle stream is unchanged for deterministic field
evaluators. In the software Vulkan sphere fixture, 324 faces require 984
CPU field probes instead of 5,832. This does not reduce the GPU readback
payload or the expanded scene vertices. The opt-in GPU bake uses this
decoder after its normal fence and completion proof, with legacy decoding
only when indexed scratch exceeds the same budget. The normal CPU bake
and the default configuration are unchanged.

**Earth Terrain (Fixed 2:1 LOD)** exposes the finite CPU window in Field
Studio. It selects the above-sea-level NegativeZ window, oriented to local +Y.
Generate it explicitly, then place the standard scene mesh.
Placement is relative to its sea-level datum (4096 m per scene unit),
not the live planet's position. The placed mesh uses the ordinary scene
save path. The fixed recipe is not a generic `.fieldrecipe` and has no
live streaming, collision enclosure, or automatic placement.

### Proven-empty optical bricks

The 32³ optical proof seals exactly zero extinction and emission with
the same immutable half-precision texture payload. A 4-cell brick is
skipped only when its interpolation nodes and one-node halo are empty.
Small nonzero half values and mixed boundary bricks remain sampled.
Unsupported dimensions or a mismatched resident payload take the dense path.

The software Vulkan comparison keeps all 176,892 half channels bit-exact.
Its Nebula samples 71 proven-empty bricks out of 512, reducing texture
evaluations from 217,088 to 141,343 in the tested oblique perspective.
This is fewer evaluations, not a measured FPS or VRAM improvement.
The D3D12 optical preview uses the existing dense PSO by default.

### Water interface reference

The CPU reference for a smooth air/water interface returns Fresnel power
reflection/transmission and Snell directions, with total internal
reflection on the water side. The caller supplies real water path length
in metres for RGB absorption via the existing volume optics. It does not
infer depth from an opaque image. Interface power fractions are not
radiance transport coefficients; the caller must account for refraction
geometry before a physically based render integration. Still not a
scene renderer.

### Drop a field graph as an ordinary mesh

Dropping a `.fieldgraph` from the Asset Browser onto the Scene View
captures the release point. A single bounded worker reads, compiles and
bakes the recipe; the editor then uses the ordinary named mesh and Undo
route used by Field Studio. It does not insert a live implicit surface.
Play, a scene change (including reopening the same file), Escape, or
application closing can revoke pending work. Failure has no fallback
shape and does not leave an empty entity. The CPU transaction and source
hooks are tested, but interaction and save/reload in native Windows have
not yet run. Path checks are best effort and do not claim handle-based
security against a concurrent filesystem rewrite.

A separate **SparseV1** entry runs the production optical integration with
the same 128-byte camera/field constants. Its 80-byte proof block has a
version tag and requires the supported 32³ texture layout. Unknown or
absent proof information retains the same texture samples. The software
Vulkan test compares 336,328 binary16 channels against the production
dense path, including inactive proof, valid proof and rejected proof
metadata. The dense source and DXIL are unchanged. To enable the separate
D3D12 source integration for development, set both
`DX12_UNIFIED_FIELD_VOLUME_PREVIEW=1` and
`DX12_UNIFIED_FIELD_VOLUME_PREVIEW_SPARSE=1` before launching the editor.
With no sparse bytecode, pipeline, or valid matching proof, it uses the
dense path. It allocates no additional viewport images and retains the
existing 1 MiB texture/upload/readback budget. The same immutable artifact
certifies the uploaded texture and proof; a confirmed graphics fence is
required before acknowledging residency. Native Windows execution and
performance are still unverified.

The separate `tools/test_planet_aerial_d32.cpp` fixture executes the
same aerial shader after actual software Vulkan D32 rasterization.
A compute pack copies raw depth and unfogged color within one command
sequence; CPU readback only verifies the result. Both the land and
seafloor mixed-resolution Earth meshes are drawn as baked, without
lifting the terrain to fit the test. In the compared seam regions,
coverage is continuous and raw-depth distances match the double
ray/triangle reference. The seafloor is occluded by the optical sea-level
datum; no water is rendered by this fixture.

### Far-planet geometry reference

The CPU-only far-planet proxy is an inscribed, closed 5,120-triangle
icosphere centred at the shared planet centre. The 720 KiB figure is
the expanded vertex payload only. The mesh sits within the guaranteed
inner radius and carries a conservative chord-error envelope including
the float conversion used by the draw bridge. It does not change the
atmosphere's sea-level radius. It is not yet resident, culled or displayed
by the engine; it cannot supply the real mountain horizon or near depth.

### Water and front-media composition reference

The CPU water compositor requires a certified reverse-Z interval and
rejects water hidden behind or tied with opaque depth. Reflection and
refraction input values describe different directions and must match
the appropriate interface rays. Water absorption follows the actual
water path in metres. Transmission applies the interface radiance factor
once, then camera-side inscatter/transmittance is composed once. It does
not accept a previously fogged scene pixel or assume screen-space depth
can recover a transmitted path. The reference is not a scene draw pass.

The standalone `PlanetWaterCompositeCS.hlsl` entry accepts an explicitly
resolved query for each pixel. It matches the CPU directional optics on
software Vulkan, leaves rejected pixels untouched, and applies absorption
in metres and front media once. It does not generate the refracted receiver
or reflection. In particular do not substitute the opaque pixel under
the water for independently resolved directional radiance. It is not
wired to RenderGraph, OIT, or live scene color.

`tools/test_planet_water_d32.cpp` exercises this mistake with real D32
rasterization, packing, independent analytic planar rays, and the water
compositor on the same software Vulkan device and command buffer. The
CPU oracle runs only after the final output is visible to the host. The
wrong screen sample selects the wrong floor material in 364 pixels.
The planar receiver is a test fixture, not a native scene ray service.

### Closed Earth-like globe

`PlanetClosedEarth` samples the same Earth relief from canonical signed
cube coordinates. The chosen face has twice as many cells along each
axis. Its four neighbours split just the shared edges on the same sample
keys and use actual relief at each added vertex. All six faces form one
closed surface. No second shell, overlap or skirt hides a seam. The
largest permitted bake has 9,282 indexed vertices and 18,560 triangles;
the expanded PBR vertex payload is about 2.55 MiB, not measured VRAM.
A failed build retains the previous result.

Field Studio's **Earth-like Globe (Fixed 2:1 LOD)** uses the existing
asynchronous bake and ordinary Mesh placement/undo. It uniformly scales
the generated mesh down to mean radius 4 so the whole model can be
inspected and placed. It is not used as the scene's atmosphere, shape,
or occlusion datum. `PlanetCubeFocus` is a shared hysteretic face selector;
the fixed globe preset does not track the camera. The portable
`PlanetRelativeMesh` adapter packs unique canonical positions in
camera-relative metres for two exposures, or explicitly resets history
when correspondence is unavailable. It refuses inadequate precision or
budget rather than silently accepting degraded positions.

This is distant terrain, not a ground surface or a smooth LOD handoff.
Planar facets miss kilometres of relief at this scale. A separate
high-resolution cut needs common topology/coverage, finer intermediate
levels and a visually continuous replacement policy. Never use a
sea-level sphere as a guaranteed opaque horizon bound for this mesh.
The standalone D32 fixture includes 4,500 km and 400 km camera views of
the same closed cohort and compares the software raster depth to double
ray intersections against the uploaded triangles. Sampled coverage agreed
on both sides of the seam. It does not measure error relative to the
continuous terrain, or validate a live camera path through moving LODs.

### Nested ground detail in one closed globe

`PlanetNestedEarth` keeps coarse coverage over all six Earth faces and
adds up to 12 dyadic levels toward the center of one chosen face. Each
level uses a ring of coarser neighbours with canonical shared midpoints.
There are no overlaid patches or skirts. The largest configuration is
13,632 triangles and 1,963,008 expanded vertex bytes. The existing
whole-face 2:1 globe stays available: it can give better quality across
the outer part of the chosen face, where the nested version spends fewer
vertices. **Earth-like Globe (Nested Ground Region)** places the new
fixed-focus bake as an ordinary, uniformly scaled Field Studio mesh.

Near the selected ROI the reduction in radial error is measurable against
the continuous relief. It depends on seed, face, region and depth; the
numbers in the test output are samples, not an error bound or a global
quality budget. On the same indexed cohort, `PlanetRelativeMesh` can use
tighter requested steps for near vertices than for distant ones. A vertex
still has just one packed position for each exposure. Absent matching
topology, reset history rather than mapping new detail onto old vertices.
These are building blocks for a continuous route, not a runtime orbit-to-
ground camera, floating-origin ECS integration, or proof that switching
the focused face will be visually seamless.

`test_planet_nested_earth_d32.cpp` draws the same physical-size cohort at
75 m, 700 m and 2,500 m over the default focus using D32 in software Vulkan.
All 4,608 sampled ground pixels had coverage. The largest read-back
depth delta against the uploaded triangles was under 0.4 mm, and radial
error against the evaluated relief at those sample positions was below
2.3 cm. Those numbers only apply to these central views, not all terrain.

Two CPU-only safety checks are deliberately not switches for a renderer.
`PlanetClosedHorizon` certifies an interior radius for the exact inspected
closed globe and the stated centre-local binary32 positions. A translated
camera-relative packing, a different revision, alpha masking or displaced
geometry needs its own certificate; the measured bound is not the
sea-level radius. `PlanetNestedEarthLod` bounds the screen displacement
of explicit corresponding triangles in a common camera frame, including
their interiors. It refuses near clipping or unsupported arithmetic.
It does not infer correspondence, visibility or new motion history.

### Moving the ground-detail region within one face

The nested builder accepts an integer focus on the selected face's
canonical chart. New positions snap before sampling. The coarse outer
ring stays undivided at the face border, and successive split regions
retain at least one child-cell ring of clearance. All six faces still
form one indexed surface; the vertex-key metadata takes at most 81,816
logical CPU bytes, separate from the unchanged expanded geometry budget.
The same centred request preserves the original vertex values and index
order. The focus selector refuses locations beyond the supported
interior instead of drawing an unrelated face or silently clamping.
A separate portable decision keeps the previous request within a
hysteresis band around quantization boundaries, so small camera jitter
does not reschedule a whole mesh at every tiny crossing.

The moving detail target does not by itself animate, stream, or replace
an existing scene mesh. Cross-face refinement, continuous orbit-to-ground
navigation, actual Windows/D3D12 execution, and measured RTX frame times
or VRAM usage are not established by these changes.

In Field Studio the **Nested Ground Region** preset now has a -Z face map
and numeric U/V controls. Set the detail region, then run the existing
asynchronous CPU bake. A mesh baked for a different snapped point cannot
be placed under the new setting. Placement still uses ordinary Mesh and
undo, not a procedural Planet ECS entity.

The angular overlay checks the oriented coverage of both face
triangulations and splits at edge crossings, even when the crossing is
not an original vertex. It uses exact integer chart coordinates with a
bounded common denominator. It supplies chart correspondence; lifting
back to the drawn surfaces requires depth-correct interpolation and its
own error accounting. It is not a screen-space morph or certificate.

For a future streaming host, a portable whole-cohort owner retains the
old mesh while a replacement is being built or waiting for submission
and fence completion. It limits concurrent leases, rejects stale work,
and keeps an old lease until all attributed draws complete. Its tests
use resource doubles, not a native queue or a real memory measurement.

The software water fixture also traces the actual submerged triangle
patch. It reuses the raster terrain buffer on the same device, chooses
the nearest valid refracted hit on inclines and overhangs, and leaves
missing receivers unchanged. The independent CPU ray/plane and material
oracle runs after one submission. A bounded direct search over at most
256 triangles is appropriate for this fixture, not a production
terrain-wide acceleration structure. The standalone planar version
remains as a separate regression. Neither fixture wires the water pass
into the engine or validates hardware ray tracing.

In the standalone moving-focus D32 sequence, five camera frames at
75–2,500 m retained coverage for all 31,525 depth pixels. The largest
sampled radial difference against evaluated relief was 3.4 cm. A second
test rendered both meshes from the same 4 km camera; 1,560 of 6,305
depth pixels did change, with no holes on either side and an observed
per-ray shift up to 0.151 m. These are sample camera views of separate
baked cohorts, not a verified no-pop transition or a hardware result.

### Field-derived planet surfels (mote reference)

[mote, 4e44342](https://github.com/3merillon/mote/tree/4e44342d97cb1071318585e4d9da05c1423a7ea1) independently demonstrates generating oriented samples from a signed field, selecting the nearest surface instead of sorting translucent layers, then filtering nearby compatible samples. This implementation is original C++ using the engine's signed field and planet relief, not a WebGPU code port.

- `PlanetFieldSplat::Build` evaluates a bounded brick of up to 16³ cells. Shared corners within a brick are sampled once; one sample is emitted per crossing. A clamped projection starts at the mean of the edge crossings and falls back to a bracketed edge. Centers and normals use double precision, and tangent radius and material ID travel with each sample. Budget/invalid input never publishes a partial brick. A continuous signed zero set is required; this does not treat the radial residual as a ray-marching distance.
- `tools/planet_field_splat_preview.cpp` uses the existing seeded Earth field for all samples. Its CPU reference selects nearest tangent-disc depth, then filters samples with compatible depth and normal using Gaussian weights. By default it writes a side-by-side PPM (sparse display vs reconstructed surface), and optionally an oriented point PLY; this is not a trained 3DGS interchange format.
- This is an independent renderer reference, not an enabled Field Studio or native DX12 pass. One orbital view does not prove silhouettes, temporal/LOD stability or all-angle coverage. Corner signs miss wholly enclosed sub-cell detail and tangent zero sets; they do not certify empty space. For integration, keep terrain meshes authoritative for depth/shadows/collision and evaluate additional visible surface detail against that reference. No new GPU feature or 64-bit atomic is required by this CPU path.

```sh
python tools/test_unified_field_cpu.py planet_field_splat
c++ -std=c++20 -O2 -Wall -Wextra -Werror -pedantic tools/planet_field_splat_preview.cpp -o /tmp/planet-splat-preview
/tmp/planet-splat-preview /tmp/planet.ppm /tmp/planet.ply
```

#### Local stone field and depth-tested draw prototype

- `PlanetStoneField` builds a finite seeded catalogue (up to 16 faceted stones) at a fixed planet direction, from the same terrain elevation callback. The negative-inside union exposes protruding portions and retains the underlying terrain outside local influence. It is an authored patch, not planet-wide placement.
- `PlanetSplatWindow` derives cell keys from the shared dyadic planet lattice. It describes a fixed-scale 27-brick neighborhood and separates retained, incoming and outgoing keys. Intra-brick camera motion does not move the field; a one-axis step keeps 18 of 27 keys. This is a portable selection/delta, not an async publisher or a seamless LOD blend.
- `PlanetFieldSplatDraw::Pack` subtracts the camera in FP64 before packing a 32-byte record (2 MiB maximum logical upload per draw). The view matrix must not subtract the origin again. A precision or budget failure preserves the previous batch.
- `PlanetFieldSplatVS/PS` projects actual normal-aligned discs, uses the opaque depth test and discards pixels outside the circle. The RGB output encodes a diagnostic material ID only; ordinary PBR and Gaussian resolve are not part of this pass. The DXIL and SPIR-V builds use the same HLSL. `tools/test_planet_field_splat_d32.cpp` exercises same-target reverse-Z rendering with an independently rasterized Earth relief mesh and foreground obstruction. These shaders are not registered in the default DX12 scene or editor.

Cloud regression: three translated 97×65 views rasterized 142 actual extracted stone discs. The opaque obstruction was unchanged on all 2,898 covered pixels (including 687 where a stone disc would otherwise be in view); all 14,642 fallback terrain pixels retained their original color and depth. Non-ambiguous color matched an independent ray/plane oracle, with maximum raw reverse-Z D32 difference 5.79e-8. The oracle excludes 134 samples near disc silhouettes, not obstruction/fallback checks. These are three snapshots, not a temporal flicker, high-resolution, PBR or GPU performance test.

### Procedural 4D Gaussian primitives

This optional time-varying branch is separate from the opaque planet terrain and its shadow/collision mesh. It uses authorable spatial **and** temporal Gaussian parameters. It is not a trained reconstruction pipeline and does not change the existing static terrain-splat visibility pass. The joint/conditional decomposition follows the rendering formulation described by [Yang et al., ICLR 2024](https://proceedings.iclr.cc/paper_files/paper/2024/hash/26230ff5299de0929d03ed3576c3bbf9-Abstract-Conference.html); this code is an original implementation.

For a primitive, let σₜ be its lifetime scale, **v** its spatial/time regression coefficient, and $D$ the diagonal covariance of position conditioned on time:

- The spatial marginal covariance is $D + \sigma_t^2 vv^T$ and the space–time cross covariance is $\sigma_t^2 v$. This is a joint 4D covariance, not a 3D sprite translated by per-frame accumulation.
- A slice at $\Delta t$ has position $p+v\Delta t$, conditional spatial covariance $D$, and peak extinction scaled by $\exp(-\tfrac12(\Delta t/\sigma_t)^2)$. A smooth window from 3σₜ to 4σₜ permits bounded lifetime without a step at expiry. A fixed primitive has a fixed conditional shape; overlapping primitives can represent changing shapes. Reverse playback and arbitrary seeks produce the same slice at the same time.
- Spatial input is in metres, time in seconds, peak extinction in inverse metres, and color is nonnegative linear RGB. Conditional ellipsoids are axis-aligned in this first version. There is no learned deformation, appearance harmonics, native runtime hookup, or measured GPU throughput claim.
- `Gaussian4DPack` rebases both the world origin and the time epoch in FP64; the 64-byte input and 48-byte output have logical per-batch limits of 4 MiB and 3 MiB respectively, not measured total VRAM. `UnifiedGaussian4DSliceCS` writes deterministic slices. Actual DXC→software Vulkan readback covers arbitrary time order and large-origin packed production inputs.
- `Gaussian4DOptics::Integrate` computes an analytic, anisotropic line integral between a ray start and its opaque receiver, followed by Beer–Lambert transmission. The CPU preview integrates 13 same-color dust kernels (so they can share a source function) and keeps the background and camera fixed. It is not a general solution for differently colored, interleaved scattering sources.

#### Experimental cloud render mode

In the Procedural Cloud panel choose **雲の描画モード → 4D ガウシアンスプラット（実験版）**. Older projects and new settings use **レイマーチング** by default. Settings retain the user's selection; the physical cloud simulation still uses ray marching. Only the experimental mode overrides the procedural cloud bank: it uses the base layer's altitude, coverage and density and a fixed 1,600-world-unit square around XZ = 0. It does not use the legacy extra layers or texture noise.

The feature integrates a bounded mixture of 16 time-dependent Gaussians instead of stepping through the volume. Each kernel drifts and fades, with no discontinuous handoff at the 128-second clock boundary. It renders without a cloud mesh, as does the existing ray marcher; this mode is not a claim of a speedup. View, panorama, direct cloud shadows and shaft/height-fog transmission use the same clipped field. The experimental path bypasses the old shadow grid and temporal history rather than reusing stale density, and uses the real receiver depth on reduced-resolution opaque silhouettes. View lighting uses a representative point, not full multiple-scattering radiative transfer. This stage relies on cloud compilation, mathematical comparison and source/host tests; no Windows editor launch, RTX image quality or GPU time has been verified.

In the production optical-path Vulkan fixture, two fixed cameras rendered 179,200 pixels per clock sample. Time 0 vs 128 s was bit-identical, while both 32 and 64 s changed the image. A final test capped every ray at a foreground receiver before the cloud bank and returned zero contribution at all 179,200 pixels. This validates the density/opacity path, not default game lighting or GPU timing. Future acceleration should compare projected tile bins against this analytic path before claiming a speedup.

#### Combining the 4D cloud bank with noise

The first layer's **大きな模様の細かさ** (BaseScale), **細部の細かさ** (DetailScale), and **ノイズの強さ** (DetailStrength) now shape the experimental Gaussian bank. The legacy field names and project serialization are unchanged. At strength zero the old Gaussian integral and output are unchanged. Positive strength reuses the shared procedural value noise at two bounded frequencies in the lobe's moving coordinates, with stronger erosion toward the edge. The factor is in [0,1]; it cannot invent matter beyond the lobe's compact support or a foreground receiver. The detail phase closes with the same 128-second loop as the cloud bank.

The exact un-eroded line mass remains the baseline. The hybrid applies a bounded positive quadrature **within** its valid chord and uses only that eroded mass for the view, shadow/shaft and atmospheric paths; it does not layer an independent noise cloud over the Gaussian cloud. The sampled erosion is an approximation. The raymarch default, physics-simulation override and texture-noise workflow are unchanged. The hybrid does not yet sample custom textures and it has additional work versus an un-eroded lobe; RTX performance has not been measured.

Cloud regression: zero strength is bit-identical to the analytic reference, and both strengths preserve the 128-second wrap and receiver clipping. At full strength, actual Vulkan readback differs from zero strength in 54,347 pixels by more than 0.001 opacity across the two fixed views at time zero. A separate software-Vulkan check compares 768 rays to a 2,048-point density integral; at the default 0.18 strength the worst relative mass error in that sweep is 0.154%. A larger relative error at strength 1 was measured on a nearly extinct tangent ray; this is not a universal precision guarantee. The diagnostic images show opacity, not in-engine lighting.

### Closed planet detail across cube faces

`PlanetMultiFaceCut` selects detail in one exact Cartesian cube-shell lattice rather than choosing a single face and rejecting a boundary request. The focus neighborhood can span two faces or a three-face corner. All faces use the same distance rule, so neighboring leaves remain within a 2:1 ratio. Budgets are transactional.

`PlanetMultiFaceEarth` verifies that oriented adjacent edges cover the exact same integer intervals before baking. It splits a coarse edge at the actual fine midpoint, not an interpolated height; every shared sample ID uses the same relief and normal on either face. A request still returns a complete bounded cohort. Across-face continuity within a cohort is distinct from the temporal change between cohorts.

`PlanetAngularLift` maps common angular overlay points back to each cohort's actual triangle using inverse signed face depth, not a linear blend of chart weights in world space. The two lifted positions are suitable for measuring displacement or preparing a common transition mesh; this does not itself implement visibility-safe screen-space morphing or streaming.

Software Vulkan D32 validation: 14 physical-scale views (75, 700 and 2,500 m) across the +X/−Z boundary and +X/+Y/−Z corner, 88,270 covered pixels, zero missing. At two fixed 2,500 m cameras the maximum ray-distance change from swapping cohorts was 9.33 mm near the two-face boundary and 37.16 cm near the three-face corner. The corner change remains open. These are metre distances along corresponding rays, not image-space displacement, frame-time measurements or native screenshots.

Field Studio exposes this as **Earth-like Globe (Cross-Face Detail)**. Longitude and latitude select the detail neighborhood anywhere on the sphere. The asynchronous job captures the direction by value, refuses to place a result from an older selection and uses the existing Mesh/Undo path. It does not secretly replace an existing scene mesh as the camera moves.
