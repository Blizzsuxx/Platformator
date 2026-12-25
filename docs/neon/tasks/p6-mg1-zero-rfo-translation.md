# P6-MG1 — Zero-RFO Parallel Publish, Fused Empty-Clear, and Translation-Only Geometry Fast Path

```yaml
task_id: p6-mg1-zero-rfo-translation
branch: branch-for-testing-new-approach
base_commit: ac55114145b920d95a1a82c3ffff11441f91f40a
skills: [platformator-handoff, perf-prototype-protocol, mutation-test-pass]
deliverables: [report.md, implementation.patch, tests.patch]
```

Read `docs/neon/context/project.md` and `docs/neon/context/current-research.md` at the brief revision before checking out `base_commit`. Use an isolated clone. No commits or pushes.

## Goal and evidence

In `P5c2-p5b2-profile`, ordinary 65k lane steps spend **2.992 ms (83.2%)** in movement + geometry and **0.306 ms** in `pair_queue_empty_ns`. `p6-move-geom-soa-design` traced three concrete, low-risk inefficiencies that require **zero** public API or ABI changes:

1. **65,536 serial cross-core RFOs in `move_publish_ns` (`0.587 ms` lanes / `0.606 ms` clusters):** `Collider::gridQueueIndex` (offset 112) shares CL1 with `Collider::dirty` (offset 118), which TBB workers just dirtied into Modified state in `move_parallel_ns`, forcing the main thread to pull every modified cache line serially during `queueSyncColliderKnownUnique`.
2. **Serial empty-candidate clear in `pair_queue_empty_ns` (`0.306 ms` lanes / `0.339 ms` churn):** When `candidateCollisions.empty()` and no structural work occurred, `publishGeometryRange` already holds `Collider` CL1 in Modified state in worker L1/L2, yet `queuePairsForNarrowPhase()` streams all 65,536 colliders serially on core 0 just to clear `gridQueueIndex` and `dirty`.
3. **Redundant box frame/vertex/axis rebuilds in `prepare_ns` + `publish_ns` (`1.403 ms` lanes / `1.045 ms` clusters):** Translation-only unrotated moves still read `scale`, `width`, `height`, `sinRotation`, `cosRotation` and rewrite `publishedHalfWidth`, `publishedHalfHeight`, `xAxis` (CL4, straddling a cache-line boundary in 75% of pooled `BoxCollider` slots!), and recompute all 4 vertices from scratch instead of shifting `vertices[0..3]` by `delta` with SSE2 `addps`.

Modeled gain: **−1.15 to −1.55 ms** on 65k lanes (**−32% to −43%** ordinary step), **−0.70 to −1.00 ms** on 65k clusters, **−0.75 to −1.05 ms** on 65k churn, with **zero** public API or ABI changes.

## Scope and constraints

Prototype all three parts cleanly on `base_commit` (`ac55114145b920d95a1a82c3ffff11441f91f40a`), preserving **zero public header / ABI changes** (`engine/include/` untouched unless a strictly internal private helper flag in existing padding is needed — check if any `engine/include/` change can be avoided completely!):

1. **Zero-RFO parallel `move_publish_ns` (`engine/src/physics/physicsmanager.cpp`, `engine/src/physics/broadphase/grid.{h,cpp}`):**
   - Expose an internal `hasRegisteredSprites() const noexcept` helper (`!spriteComponents.empty()`) on `GameManager` / `SpriteRenderer`.
   - In `PhysicsManager::commitMovedBodies()`, when running the parallel movement path (`totalMoving >= ...` and `hasParallelPhysicsWorkers()`) AND `(manager.isSpriteVisibilityDirty() || !manager.hasRegisteredSprites())`:
     - Partition `0..totalMoving` into balanced chunks (`chunkCount` matching `balancedChunkCount`).
     - In Pass 1 (existing `move_parallel_ns` worker loop — **no extra pass over bodies!**), each chunk records its isolated-root `Collider*` pointers (for `bodyChanges == MOVED_ISOLATED_SYNC` or equivalent) into a chunk-local vector AND marks non-isolated bodies (parented/children/dirty-hierarchy) for the existing serial fallback.
     - After Pass 1:
       - If any non-isolated bodies exist, preserve exact order semantics (either fall back to the existing serial publish loop when any hierarchy body is present, OR handle non-isolated bodies deterministically while preserving `colliderChanges.entries` order!). **Be 100% strict about deterministic order:** the parallel publish fast path MUST produce the **exact same `colliderChanges.entries` order** (prefix-summed chunk offsets matching `0..totalMoving` index order!) as the serial loop!
       - Compute `O(chunkCount)` prefix offsets into `colliderChanges.entries`, resize `colliderChanges.entries` once, and let workers write `colliderChanges.entries[outIdx] = collider` AND `collider->gridQueueIndex = outIdx` in parallel (keeping `MovePublishNs` diagnostic timing accurate and batching benchmark counter increments once after the join!).
     - When `!visDirty && manager.hasRegisteredSprites()`, keep the existing serial `move_publish_ns` loop so the first moving sprite invalidates visibility identically!
2. **Fused & parallel `pair_queue_empty_ns` (`engine/src/physics/broadphase/grid.{h,cpp}`):**
   - Look closely at `Grid::applyImmediateChanges()`:
     - When `candidateCollisions.empty()` AND `pendingRetiredColliders.empty()` AND **no chunk in `publishGeometryRange` emitted any structural work** (`structuralCount == 0` — i.e., zero additions, zero fat-bound replacements, zero filter edits):
       - Can we clear `ColliderChangeQueue::markConsumed(collider)` right inside `publishGeometryRange`? **WAIT — THINK CAREFULLY!** During `publishGeometryRange`, chunk 0 doesn't yet know whether chunk 5 will emit structural work (which could create a candidate pair in `commitCellChanges()`!).
       - **Safe & exact condition:** Check whether **all** `scratch.geometry[i]` are ordinary inside-envelope geometry-only updates (`!anyStructuralWork` is ALREADY known after `prepareGeometryRange` / before `publishGeometryRange` if each prepare chunk sets a `bool chunkHasStructural` flag — check filter-only and unregistered colliders too: `!registered || replaceFatBounds || isBroadPhaseSyncNeeded() || (dirty & Filter) != 0`!).
       - If `candidateCollisions.empty() && pendingRetiredColliders.empty() && !anyStructuralWork`: it is **100% mathematically guaranteed** that `applyStructuralChanges` and `commitCellChanges` will be no-ops and `candidateCollisions` will STILL be empty after `publishGeometryRange`! So `publishGeometryRange` can safely call `ColliderChangeQueue::markConsumed(collider)` right after publishing each collider's geometry (while CL1 is hot in L1/L2!), and `applyImmediateChanges` skips `queuePairsForNarrowPhase()` (still recording `PairQueueEmptyEntries` and `0 ns` / keeping P5b-2 diagnostic contracts valid!) and calls `colliderChanges.finishImmediate()`!
     - **Fallback for steps with structural work that still end with `candidateCollisions.empty()`** (e.g., 65k lane refresh steps!): in `queuePairsForNarrowPhase()`, when `candidateCollisions.empty() && opCount >= GRID_PAIR_QUEUE_PARALLEL_THRESHOLD && hasParallelPhysicsWorkers()`, clear `ColliderChangeQueue::markConsumed(collider)` with `tbb::parallel_for` inside `PairQueueEmptyNs`!
     - Verify `benchmark_contract_test` (both `PHASE_TIMINGS=OFF` and `ON`, all 79 `grid_diagnostics` keys and P5b-2 assertions!) passes with zero regressions!
3. **Translation-only geometry fast path (`engine/src/physics/collider.cpp`, `engine/include/platformator/boxcollider.h`, `engine/src/physics/broadphase/grid.cpp`):**
   - Check how a `BoxCollider` knows it is eligible for the translation-only fast path **without** missing any `setScale`, `setWidth`, `setHeight`, `setOffset`, or `setRotation` edit:
     - Inspect `Collider::dirty`, `BoxCollider::setWidth`/`setHeight`, `Collider::setOffset`, `GameObject::setScale`/`setRotation`!
     - **CRITICAL SAFETY CHECK:** Right now `setWidth`, `setHeight`, `setScale`, `setRotation`, and `setOffset` all set `Collider::Geometry` (same bit as translation!). Do **NOT** assume `angularVelocity == 0` alone guarantees shape/rotation/scale didn't change via a script callback (`setScale`, `setWidth`, `setRotation`)!
     - Instead, verify a **100% sound eligibility check** (for example: adding a `ShapeOrRotationDirty` bit in the existing `uint8_t Collider::dirty` bitmask — zero size change! — set whenever `setWidth`, `setHeight`, `setRadius`, `setOffset`, `setScale`, `setRotation`, or `integrateAngular` changes rotation/scale/shape, and cleared on `publishGeometry`!).
     - When `collider->isRegisteredInGrid() && collider->isFatBoundsValid() && !collider->isBroadPhaseSyncNeeded() && !(collider->dirty & ShapeOrRotationDirty)`:
       - For `BoxCollider`: `dx = newCenter.x() - cachedWorldPosition.x()`, `dy = newCenter.y() - cachedWorldPosition.y()`. New tight bounds = old tight bounds `+ (dx, dx, dy, dy)`! Check in-fat-bounds directly (`newMinX >= fatMinX && ...`). In `publishShape`: update `cachedWorldPosition`, `tightMin..Max`, and shift `vertices[0..3]` by `(dx, dy)` using **2× 128-bit SSE2 `_mm_add_ps`** (scalar fallback on non-SSE2) — skipping `GameObject::scale`, `sinRotation`, `cosRotation`, `BoxCollider::width`, `height`, `publishedHalfWidth`, `publishedHalfHeight`, and `xAxis` (CL4)!
       - For `CircleCollider`: `newTight = newCenter ± publishedRadius` — skips `scale` and `radius` multiplication!
       - Verify exact floating-point parity (check if `cachedWorldPosition + delta` vs `center ± halfExtents` drifts over 384 steps on lanes/churn! **WAIT — CHECK FLOATING-POINT DRIFT!** In `publishShape`, adding `dx` repeatedly to `vertices[k]` over 1,000 steps can accumulate rounding error vs. `center ± (hx ± hy)`! Check whether `vertices[0] = center - hx - hy` vs. `vertices[k] += delta` differs, OR compute `vertices[k] = newCenter + (oldVertex[k] - oldCenter)` vs. exact `publishedHalfWidth`/`publishedHalfHeight`/`xAxis` — test exact drift over 1,000 steps and document clearly!). If `vertices[k] += delta` introduces drift on `physical_invariants`, use `oldCenter` + exact `dx/dy` or compare exact bit parity on `broad_phase_dynamic` and `many_pyramids`!
   - Preserve the all-or-nothing validation barrier (`prepareGeometryRange` runs completely before `publishGeometryRange`; NaN/out-of-range throws without publishing any collider).

## Verification

1. **Correctness:** Build Debug and Release (`PLATFORMATOR_BUILD_BENCHMARKS=ON`, `PHASE_TIMINGS=OFF` and `ON`). Run all 13 Debug physics tests (`ctest -L '^physics$'`), `platformator_render_culling_worker_test`, `platformator_benchmark_contract_test`, `platformator_benchmark_broad_phase`, and `platformator_benchmark_sweep_test`.
2. **Dedicated regression tests (`tests.patch`):**
   - Parallel `move_publish_ns` parity: 1-worker vs. multi-worker exact `colliderChanges` order and final states across >= 2,048 isolated movers AND mixed isolated + parented hierarchy movers AND rendered sprite (`visDirty == false` with registered `Sprite` must invalidate visibility!).
   - Fused empty-clear & parallel empty-clear: verify `P5b-2` `grid_diagnostics` contracts (`pair_queue_empty_entries`, `pair_queue_empty_ns <= pair_queue_ns + 16`), repeated moves after fused empty-clear, and transition from 0 candidates -> 1 candidate -> 0 candidates in consecutive steps.
   - Translation-only geometry fast path: verify `setScale`, `setWidth`, `setHeight`, `setRadius`, `setOffset`, `setRotation`, and `angularVelocity != 0` all invalidate the fast path and match full recomputation identically; verify failed-batch NaN/out-of-range validation barrier leaves all raycasts on prior published geometry; verify 1,000-step translation drift check against full recomputation.
3. **Negative-control mutations (disposable, report kills):**
   - Omit setting `ShapeOrRotationDirty` in `GameObject::setRotation` or `BoxCollider::setWidth` (confirming the new test catches stale vertices/tight bounds).
   - Enable fused empty-clear even when `anyStructuralWork == true` (confirming a 0-candidate -> new-overlap step fails).
   - Skip `visDirty` check in parallel `move_publish_ns` when a registered `Sprite` moves (confirming the rendered sprite visibility test catches it).
4. **Report:** Document exact `sizeof` checks (confirming zero public API/ABI growth), Release disassembly of the fused empty-clear and translation-only SSE2 vertex shift, floating-point drift check, and full test/mutation logs. State explicitly that cloud runs establish correctness only; local hardware timing follows review.

## Delivery

Return `report.md`, `implementation.patch`, and `tests.patch` to `Platformator-Sync/from_gemini/p6-mg1-zero-rfo-translation/`. Verify both patches apply cleanly in order (`git apply --check --whitespace=error`) against a fresh checkout of `ac55114145b920d95a1a82c3ffff11441f91f40a`. No commits or pushes.
