# P6-MG1 Rev2 — Apply `review-swarm` Fixes (Bit-Exact Translation Path, Non-Isolated Rotation, Aligned Publish Chunks)

```yaml
task_id: p6-mg1-rev2
branch: branch-for-testing-new-approach
base_commit: ac55114145b920d95a1a82c3ffff11441f91f40a
skills: [platformator-handoff, perf-prototype-protocol, mutation-test-pass]
deliverables: [report.md, implementation.patch, tests.patch]
```

Read `docs/neon/context/project.md`, `docs/neon/context/current-research.md`, and `docs/neon/inputs/p6-mg1.patch` (SHA-256 `692fe20162add20dedc860099f1bdfff2692b591d96f2259eab755ae17bfcae6`) at the brief revision before checking out `base_commit` (`ac55114145b920d95a1a82c3ffff11441f91f40a`). Use an isolated clone. No commits or pushes.

## Goal and evidence

`p6-mg1.patch` passed initial cloud correctness checks, and our blind `review-swarm` audit (`p6-mg1-review-swarm`) verified that parallel `move_publish_ns`, `fuseEmptyClear`, and struct layouts (`0 B` growth) are sound, while catching two **P0 bugs** and two **P1 issues** that must be fixed before local timing. This revision applies all four fixes cleanly on `ac551141`.

## Scope and constraints

Start from `ac55114145b920d95a1a82c3ffff11441f91f40a`, port `docs/neon/inputs/p6-mg1.patch`, and apply these exact fixes (preserving **0-byte growth** across `GameObject` 256, `Rigidbody` 136, `Collider` 216, `BoxCollider` 272, `CircleCollider` 224, `PreparedGeometry` 60, `PreparedStructuralGeometry` 32):

1. **P0-1 — Fix silent rotation drop on non-isolated bodies (`engine/src/physics/physicsmanager.cpp`):**
   - In `PhysicsManager::publishBodyMovement`, when `translated && rotated` on a non-isolated body (`parent != nullptr`, `!children.empty()`, or `transformQueueIndex != SIZE_MAX`), ensure `Collider::ShapeOrRotation` is ALWAYS marked even when `translated == true` (do not use `else if (rotated)` which skips marking `ShapeOrRotation` when `translated` is true!).
2. **P0-2 — Eliminate float32 ULP drift, SAT-vs-clipping divergence, and pointer-provenance UB (`engine/src/physics/collider.cpp`, `engine/include/platformator/boxcollider.h`):**
   - Remove `BoxCollider::translateShape(dx, dy)` and `<emmintrin.h>` completely!
   - On the translation-only fast path (`isRegisteredInGrid() && isFatBoundsValid() && !isBroadPhaseSyncNeeded() && (dirty & ShapeOrRotation) == 0`):
     - Compute `BoxCollider` half-axes directly from the already-published `xAxis`, `publishedHalfWidth`, and `publishedHalfHeight` (`hx = xAxis * publishedHalfWidth`, `hy = Eigen::Vector2f(-xAxis.y(), xAxis.x()) * publishedHalfHeight` — exact same arithmetic as `BoxCollider::prepareShape` / `publishShape`, skipping `GameObject` `scale`/`sin`/`cos` reads and skipping `width`/`height`/CL4 `xAxis`/`publishedHalf*` writes!).
     - Compute tight bounds (`center ± (|hx.x|+|hy.x|, |hx.y|+|hy.y|)`) and `vertices[0..3]` (`center ± hx ± hy`) **directly from `center`** — **100% bit-identical float32 parity with `ac551141`**, zero cumulative drift over arbitrary horizons, zero SAT-vs-clipping divergence, and zero C++20 pointer-provenance UB!
3. **P1-1 — Fix `MovePublishChunk` false sharing, dead `PHASE_TIMINGS=OFF` counters, and dead scratch writes (`engine/src/physics/physicssolvertypes.h`, `engine/src/physics/physicsmanager.cpp`):**
   - Mark `struct alignas(64) MovePublishChunk` so adjacent chunks never share a 64-byte cache line.
   - Guard the 5 diagnostic-only counters (`unchanged`, `isolatedRoots`, `translationOnly`, `rotationOnly`, `bothTransRot`) and their per-body branches behind `#if PLATFORMATOR_ENABLE_BENCHMARKS && PLATFORMATOR_BENCHMARK_PHASE_TIMINGS` so `PHASE_TIMINGS=OFF` pays zero dead counter overhead.
   - On the `canParallelPublish` path, avoid writing `moveScratch.bodyChanges[i]` and `moveScratch.fastColliders[i]` for isolated fast-path bodies unless `anyFallback` requires them (or only fall back cleanly by recording fallback body indices / re-running serial publish from `publishChunks` without 585 KiB of dead writes on the 99% fast path — prove zero extra writes when `!anyFallback`!).
4. **P1-2 — Preserve `MoveVisAlreadyDirty` vs. `MoveVisSpriteLookups` semantics (`engine/src/physics/physicsmanager.cpp`):**
   - When `!manager.isSpriteVisibilityDirty() && !manager.hasRegisteredSprites()` (rendered frame with zero registered sprites), ensure diagnostic counters (`MoveVisSpriteLookups` vs. `MoveVisAlreadyDirty`) match `ac551141` cleanly (e.g., gate `visAlreadyDirty` strictly on `manager.isSpriteVisibilityDirty()`, incrementing `visSpriteLookups` when `!visDirty && !hasRegisteredSprites()`).

## Verification

1. **Build & Test Matrix:** Debug (`PHASE_TIMINGS=ON`), Release (`PHASE_TIMINGS=OFF` and `ON`) across all 13 `ctest -L '^physics$'`, `platformator_render_culling_worker_test`, `platformator_benchmark_contract_test`, `platformator_benchmark_sweep_test`, and `platformator_benchmark_broad_phase`.
2. **Dedicated regression tests (`tests.patch` -> `engine/tests/grid_pairs_test.cpp`):**
   - Port the `P6-MG1` regression tests AND add three targeted tests covering every `review-swarm` finding:
     1. **P0-1 test:** Parented / child-bearing dynamic `BoxCollider` translating AND rotating simultaneously while staying inside fat bounds — assert `getVertices()` and `getPublishedXAxis()` match a freshly rotated reference box on every step.
     2. **P0-2 test:** 1,000-step translation & oscillation inside fat bounds at large coordinates (`x ~ 1e4f`) — assert **0.0f bit-exact** equality of `getVertices()` and `getTightMinX..MaxY()` against full recomputation from `cachedWorldPosition`!
     3. **P1-2 test:** Zero-sprite rendered step (`simulateAndRenderFrame` with 0 sprites after warmup) — assert `MoveVisAlreadyDirty == 0` and `MoveVisSpriteLookups` parity between 1-worker and multi-worker runs.
3. **Negative-control mutations (disposable, report kills):**
   - Revert `publishBodyMovement` to `else if (rotated)` (confirming the P0-1 parented translate+rotate test kills it!).
   - Omit `ShapeOrRotation` on `setScale` (confirming scale test kills it).
   - Remove `!anyStructuralWork &&` from `fuseEmptyClear` (confirming empty-clear test kills it).
4. **Report:** Confirm 0-byte struct growth, `alignof(MovePublishChunk) == 64`, `PHASE_TIMINGS=OFF` disassembly of `Collider::publishGeometry` (zero writes to `xAxis`/`publishedHalfWidth`/`publishedHalfHeight`) and `commitMovedBodies` (zero dead counters / zero dead 585 KiB writes), and exact bit parity. Cloud runs establish correctness only; local hardware timing follows review.

## Delivery

Return `report.md`, `implementation.patch`, and `tests.patch` to `Platformator-Sync/from_gemini/p6-mg1-rev2/`. Verify both patches apply cleanly in order (`git apply --check --whitespace=error`) against a fresh checkout of `ac55114145b920d95a1a82c3ffff11441f91f40a`. No commits or pushes.
