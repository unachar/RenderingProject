# RenderingProject: parallel implementation and validation

Base: local dev_main at 69295789 (clean when the implementation started).
The previous collider-gizmo implementation is in that commit. Changes to unrelated
assets are out of scope. Do not stage, commit, push, or open Codex work sessions.

## Parallel wave 1

- [x] #2 DXR: combine shadow + AO apply when both signals are valid; keep the
  single-signal paths for failures and toggles. RaytracingCS, raytracing.cpp,
  shader build integration. DXC compile every entry and test channel write parity.
- [x] #4 Niagara: deliver one usable engine-specific Niagara module without
  changing GPU scheduling by default. Select an emitter, add the module, verify
  enabled/disabled and missing-input behavior. Keep GPU residency a distinct task.
- [x] #5 Editor: batch the selected-root dependency search for gizmo transforms;
  preserve parent/child selection and Undo/Redo. Test duplicate and nested roots.
- [x] #6 Gizmos: separate source triangles (cyan) from collision shape; target
  translation units and standalone edge regression previously passed. Full editor
  visual/Play check remains separate; preserve this implementation.
- [x] #7 Noise: pass a compatible footprint to scalar fBm and keep direct/cache
  parity. Preserve legacy non-fBm, trilinear seams and height/gradient inputs.
- [x] #9 Script VM: move duplicated per-entity preparation to shared assets;
  keep per-instance runtime state, failure and hot reload semantics. Test reloads
  and how many file probes/compiles occur for shared scripts.
- [x] #10 RAM: coalesce GPU-driven mesh upload ranges, retain sparse updates and
  re-upload correctness. Test overlap/boundaries and compare metadata capacity.

## Follow-on wave

- [x] #1 UNA lifecycle: invalidate deferred requests when a numeric entity ID
  is recycled or the Play session ends. Add an entity-reuse regression. UNA2
  execution and hot reload safety can be tested independently afterward.
- [x] #3 Material nodes: first end-to-end reusable graph layer/preset or a
  scene-data input through the supported paths. Preserve serialization; test
  field/pin typing and runtime parity before migrating other assets.
- [x] #8 Blueprint: expose a usable engine-specific gameplay node with
  explicit execution semantics; test serialization and generated UNA.
- [ ] #11 Neural textures: run an opt-in RTXNTC asset prototype against the
  existing BCn/KTX2 path. Report actual SDK/device availability. Keep the
  conventional asset fallback; do not advertise VRAM savings for On Load.

## Merge-free integration gates

Compile affected code and all changed shader entry points, run each regression,
and review combined diffs for overlap. Keep project-wide build output local and
clearly report whether the engine was linked or exercised on the GPU. The UX
benchmark uses normal editor mode, and GPU timing uses a fixed camera/scene.
Don't claim a frame time, noise, or memory gain from compile-only evidence.
## Additional core optimization (requested after the first implementation pass)

- [ ] ECS: optimize large ordered intersection rebuilds without changing
  component membership, ascending entity order, invalidation, or active view
  ownership. Retain an efficient path for sparse queries; benchmark both.
- [ ] Frame core: remove one proven unit of redundant engine-wide work.
  Preserve per-frame execution and reset semantics; add an isolated regression.
- [ ] Rebuild after changes to ECS or core source and rerun the available
  engine smoke paths. The pre-core build is not verification of a later diff.
## Cloud rendering follow-up

- [ ] Improve the raymarch where a numeric or rendered comparison shows a
  benefit. Preserve the existing cloud assets, controls, shadow paths, and
  scene intersections. Validate main and fallback shader entry points.
- [ ] Extend the existing physically shadowed fog/air shafts rather than
  layering an unrelated radial blur. Preserve existing behavior when the new
  parameter is unset and preserve occlusion, HDR and sun selection.
- [ ] Exercise cloud validation when a matching integrated executable is
  available. Record shader-only tests separately from renderer images and timing.
## TSR and editor latency follow-ups

- [ ] Extend the stable low-resolution TSR path with native-reference
  comparison of static and moving thin edges. Do not claim universal native
  parity. Remove no-op passes only when outputs match.
- [ ] Batch scene restore GPU synchronization at the ownership boundary.
  Preserve old state on initial synchronization failure; test Undo/Redo and
  record model/asset waits separately.
- [ ] Put asset-folder tree enumeration off the UI thread; reject old work
  after a root change and preserve ordering/filtering.

## Approved researched additions

- [ ] Reference output: upgrade the existing deterministic render benchmark
  to optional 1080p and comparable output; keep readback out of timing runs.
- [ ] Feedback streaming: start with an opt-in D3D12 2D texture diagnostic or
  bounded tile streamer, resident coarse fallback and explicit feature tiers.
- [ ] Thin-film PBR: expose a material control and preserve existing behavior
  at zero thickness. Validate angle dependence and energy handling.
- [ ] Local exposure: add an independent opt-in tone-map modifier without
  changing exposure history or the concurrently edited TSR scheduling.
- [ ] Water caustics: connect a bounded sun/water/terrain case to the existing
  optical calculation. Do not modify shared material lighting if avoidable.
## UNA authoring and GI/NRD follow-ups

- [ ] UNA CodeSpace: reuse completion results for unchanged edit/caret context,
  rank local and fuzzy matches, and avoid scanning all highlight tokens when
  painting a viewport. Preserve input composition, Undo and current shortcuts.
- [ ] UNA symbol analysis: add a compatible reusable navigation/diagnostic
  improvement where the existing compiler can provide stable source spans.
  A Visual Studio feature-for-feature port is not a single task.
- [ ] GI/NRD: inventory the motion/depth/normal/roughness and first-bounce hit
  distance contracts, then correct one demonstrated GI input/spatial reuse issue.
  Keep the already validated shadow+AO composition and reflection history fixes.
- Validation status: standard Release hit LNK1103 with MSVC 14.52.37025 during
  linking. An isolated Release x64 build with WholeProgramOptimization=false
  linked successfully and the built-in UNA smoke passed. The 364-frame cloud
  renderer run initialized its pipelines but reached its timeout before complete
  evidence; shader-level WARP and FXC/DXC tests are separate.