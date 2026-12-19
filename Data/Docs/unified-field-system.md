# Unified SDF & Volume Field: first vertical slice

The first editor milestone generates a field surface and places it through the
standard custom mesh path. It does not make every field a distance function,
add a second renderer, or assume every machine supports mesh shaders or DXR.

## Field and mesh contract

- Local samples use double coordinates and the negative-inside convention.
  Quantity and distance guarantees are separate. Hard CSG retains a conservative
  bound when its operands have one; it must not be relabeled as exact. A general
  density or noise field cannot supply a sphere-tracing step without a proven bound.
- CPU extraction is the fallback and reference for future GPU generation. It
  samples a finite, explicitly bounded lattice, shares indexed edges and rejects
  invalid values or output over its limits. This first version does not stitch
  different lattice resolutions or prove a bound on curved-surface error.
- The three launch presets are Rounded Arch, Carved Rock and Organic Ring.
  They exercise Boolean operations and holes. They are neither a planet demo
  nor physically eroded terrain.
- Reuse the standard Mesh/Transform/Material components and upload route;
  scene and prefab serialization preserve the baked geometry, not the recipe.
  Treat editor fields as authoring inputs until a versioned field-asset format exists.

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
