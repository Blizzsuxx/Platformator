# P6-BP1 Rev2 — Rebase onto `ac551141` and Apply `review-swarm` Fixes

```yaml
task_id: p6-bp1-rev2
branch: branch-for-testing-new-approach
base_commit: ac55114145b920d95a1a82c3ffff11441f91f40a
skills: [platformator-handoff, perf-prototype-protocol, mutation-test-pass]
deliverables: [report.md, implementation.patch, tests.patch]
```

Read `docs/neon/context/project.md`, `docs/neon/context/current-research.md`, and `docs/neon/inputs/p6-bp1.patch` (SHA-256 `2ffaa40c6d3f0083a31ed7e169c3a84fb2aacbeb097a02b989454c8e30c1cf00`) at the brief revision before checking out `base_commit` (`ac55114145b920d95a1a82c3ffff11441f91f40a`). Use an isolated clone. No commits or pushes.

## Goal and evidence

The initial `P6-BP1` prototype (`docs/neon/inputs/p6-bp1.patch`, built on `6fab3704`) passed cloud correctness and disassembly checks, and our blind `review-swarm` audit verified zero data races / zero ABA bugs on normal paths while surfacing five specific fixes required before local hardware timing and integration onto `ac551141`. This revision cleanly rebases `P6-BP1` onto `ac551141` and incorporates all five fixes.

## Scope and constraints

Start from `ac55114145b920d95a1a82c3ffff11441f91f40a`, port `docs/neon/inputs/p6-bp1.patch` (preserving its `GridProxySoA` with 16 B `Bounds4`, dense `CandidatePairSoA`, branchless SSE2 `overlapsBounds4`, and `verifySoaInvariants()`), and apply these exact fixes:

1. **P0 — Rebase onto `ac551141` and preserve `P5b-2` diagnostic contracts:**
   - In `Grid::queuePairsForNarrowPhase()`, preserve all `P5b-2` timers and counters cleanly:
     - When `shouldUseDirectPairQueueScan(opCount, candidateCount)` is true:
       - If `hasParallelWorkers`: record `PairQueueParallelEntries += opCount`, wrap `collectNarrowPhasePairsDirect` in `PairQueueParallelCollectNs`, wrap `publishNarrowPhasePairsDirect` in `PairQueueParallelPublishNs`, and record `PairQueueParallelAppendedPairs += (pendingNarrowPhasePairs.size() - pendingBefore)` (guarded with `#if PLATFORMATOR_ENABLE_BENCHMARKS && PLATFORMATOR_BENCHMARK_PHASE_TIMINGS` so timer-off Release codegen has zero instrumentation residue!).
       - If `!hasParallelWorkers` (1 worker): record `PairQueueSerialEntries += opCount` and wrap the serial direct scan in `PairQueueSerialNs`.
     - Confirm `platformator_benchmark_contract_test` (both `PHASE_TIMINGS=OFF` and `ON`) and `platformator_benchmark_broad_phase` pass with all 79 `grid_diagnostics` keys and `pairQueueChildrenNs <= pair_queue_ns + 16`.
2. **P1 — Fix standalone `Grid` (`owner == nullptr`) OOB crash in `Grid::unregisterProxy()`:**
   - Inside `Grid::unregisterProxy()`, when repairing `moved->adjacentPairs`, add `if (pairIdx == ColliderPair::INVALID_INDEX) { continue; }` before asserting `pairIdx < candidatePairSoa.pairs.size()` and updating `candidatePairSoa.proxyA/B[pairIdx]`.
3. **P1 — Zero-byte `Collider` size growth (`sizeof(Collider) == 216 B`) via `Component` packing:**
   - In `engine/include/platformator/gameobject.h`, reorder `Component`'s private members so `ComponentType type` precedes `GameObject* gameObject` (closing the 4-byte padding hole at offsets `44..47` and shrinking `Component` from `64 -> 56 B`, while matching constructor initializer order in `engine/src/core/gameobject.cpp`).
   - Place `uint32_t gridProxyIndex = INVALID_INDEX;` in `Collider` right next to `physicsManagerIndex` (bytes `56..63`), keeping `cachedWorldPosition` aligned at byte `64` and keeping **`static_assert(sizeof(Collider) <= 216)`** intact! (Verify `sizeof(Component) == 56`, `sizeof(Collider) == 216`, `sizeof(BoxCollider) == 272`, `sizeof(CircleCollider) == 224`, `sizeof(ColliderPair) == 160` and check whether any other `static_assert` on `Rigidbody` or `Component` subclasses changes — report full `sizeof` table!).
4. **P1 — Fuse `immediateGeomFlag` marking into `publishGeometryRange()` (eliminate extra TBB barrier):**
   - Inside `Grid::publishGeometryRange()`, set `proxySoa.immediateGeomFlag[proxyIdx] = 1u;` gated strictly on `if ((collider->dirty & Collider::Geometry) != 0)` (do NOT gate on `needsGeo`, so filter-only or `BROADPHASE_SYNC_NEEDED`-only entries are never marked as geometry-dirty!).
   - Remove the separate `markChunks` `tbb::parallel_for` from `queueNarrowPhasePairsDirect()`.
   - Clear `proxySoa.immediateGeomFlag[collider->gridProxyIndex] = 0u;` alongside `ColliderChangeQueue::markConsumed(collider)` in ALL non-direct branches (`candidateCollisions.empty()`, `queueNarrowPhasePairsSerial()`, and `publishNarrowPhasePairs()`), so `verifySoaInvariants()` always holds (`immediateGeomFlag[p] == 0u` after every flush!).
   - In `publishNarrowPhasePairsDirect()`, cap the clear-pass chunk count cleanly (e.g., use `balancedChunkCount(changes.size(), 256)` or check `idx < end` without spawning empty tasks when `chunkCount > changes.size()`).
5. **P2 — Exception safety & cleanups:**
   - Use an RAII guard around `retiredProxiesThisFlush` in `applyImmediateChanges()` (or clear on unwind) and ensure `immediateGeomFlag` is cleared if an allocation throws before `finishImmediate()`.
   - In `registerCandidatePair()`, gate the `pA < proxySoa.colliders.size() && proxySoa.colliders[pA] == objectA` lookup behind `if (owner == nullptr)` in Release (keeping `assert(hasProxyA && hasProxyB)` when `owner != nullptr`).
   - Keep `shouldUseDirectPairQueueScan(opCount, candidateCount)` clean (also note in `report.md` what degree/pair ratio triggers it on 65k clusters, 65k lanes, 65k churn, and 22k `many_pyramids`).
   - **Note on `pendingNarrowPhasePairs` order:** Verify whether `broad_phase_dynamic`, `broad_phase_clusters`, `broad_phase_churn`, and `many_pyramids` match baseline counters and `physical_invariants` (report explicitly whether `many_pyramids` shows any trajectory difference from solver coloring order and confirm exact 1-worker vs. multi-worker determinism!).

## Verification

1. **Correctness:** Build Debug and Release (`PLATFORMATOR_BUILD_BENCHMARKS=ON`, `PHASE_TIMINGS=OFF` and `ON`). Run all 13 Debug physics tests (`ctest -L '^physics$'`), `platformator_benchmark_contract_test`, `platformator_benchmark_broad_phase`, `platformator_benchmark_sweep_test`, and `platformator_scene_io_contract_test`.
2. **Dedicated regression tests (`tests.patch`):**
   - Port the `P6-BP1` regression tests (`grid_pairs_test.cpp`: proxy/candidate swap-remove churn, hybrid sparse vs. dense threshold, `geometryChangedMask` on already-queued pairs, separating active contacts, 1-worker vs. multi-worker parity).
   - Add a **standalone `Grid` (`owner == nullptr`)** test mixing `queueAddCollider` + raw `AABB` pair insertion followed by `unregisterProxy` swap-removal (directly covering P1 #2!).
   - Add a test with **filter-only edits** (`dirty == Collider::Filter`, no geometry change) + **mixed non-direct and direct flushes** verifying `immediateGeomFlag` stays `0` after every flush (`verifySoaInvariants()`).
   - Verify `runParallelPairOwnershipOrderTest` or a `>= 1024`-candidate contact test exercises `shouldUseDirectPairQueueScan() == true` with 1-worker vs. multi-worker parity.
3. **Negative-control mutations (disposable, report kills):**
   - Remove the `if (pairIdx == ColliderPair::INVALID_INDEX) continue;` guard in `unregisterProxy()` (confirming the standalone `Grid` test catches it).
   - Omit clearing `immediateGeomFlag[proxyIdx] = 0u` in `queueNarrowPhasePairsSerial()` or the empty-candidate branch (confirming `verifySoaInvariants()` catches it).
   - Omit `pair->geometryChangedMask |= changedEndpoints` on an already-queued pair in `collectNarrowPhasePairsDirect()` (confirming the test catches it).
4. **Layout & disassembly report:** Report exact `sizeof` table (`Component == 56`, `Collider == 216`, `BoxCollider == 272`, `CircleCollider == 224`, `ColliderPair == 160`, `Bounds4 == 16`) and Release disassembly of `collectNarrowPhasePairsDirect` confirming branchless SSE2 `overlapsBounds4` and zero extra TBB mark barrier. Cloud runs establish correctness only; local hardware timing follows review.

## Delivery

Return `report.md`, `implementation.patch`, and `tests.patch` to `Platformator-Sync/from_gemini/p6-bp1-rev2/`. Verify both patches apply cleanly in order (`git apply --check --whitespace=error`) against a fresh checkout of `ac55114145b920d95a1a82c3ffff11441f91f40a`. No commits or pushes.
