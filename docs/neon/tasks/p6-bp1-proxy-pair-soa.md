# P6-BP1 — Core Proxy SoA, Dense Candidate Pair SoA, and Hybrid Direct Parallel Pair Queue

```yaml
task_id: p6-bp1-proxy-pair-soa
branch: branch-for-testing-new-approach
base_commit: 6fab3704e5ec775b4a478655c84477057f901be9
skills: [platformator-handoff, perf-prototype-protocol, mutation-test-pass]
deliverables: [report.md, implementation.patch, tests.patch]
```

Read `docs/neon/context/project.md` and `docs/neon/context/current-research.md` at the brief revision before checking out `base_commit`. Use an isolated clone. No commits or pushes.

## Goal and evidence

In the post-P4b-4e profile, `pair_queue_ns` takes **1.212 ms (23.4% of ordinary step time)** on 65k clusters (86k–92k candidate pairs, 0 contacts) and **0.748 ms (70.6% of broad-phase time)** on 22k `many_pyramids` (58k candidate pairs). `p6-broadphase-soa` showed why:

1. `collectNarrowPhasePairs()` currently visits each moving candidate pair **twice** (once from each endpoint's heap-allocated `Collider::adjacentPairs` vector) and chases scattered `ColliderPair` (~14 MiB), `BoxCollider`/`CircleCollider` (~17 MiB), and `adjacentPairs` (~3 MiB) memory (~34 MiB total).
2. A persistent `GridProxySoA` using **packed 16-byte `Bounds4 {minX, maxX, minY, maxY}`** (1 cache line per random proxy gather — **do NOT split tight bounds into 4 separate float arrays**, which causes 4× L3/DRAM misses on random gathers) plus a dense swap-removed `CandidatePairSoA` shrinks the pair-queue scan working set to ~1.85 MiB and visits each candidate pair **once** in parallel.

Projected gain: **−0.80 to −0.95 ms on 65k clusters (−11–14% total)** and **−0.40 to −0.50 ms on 22k `many_pyramids` (−4–5% total)**, while preserving the existing sparse-motion adjacency path when only a small fraction of colliders move.

## Scope and constraints

Prototype `P6-BP1` cleanly on `base_commit` (`6fab3704`), keeping public APIs intact (internal ABI/private-member changes are allowed on `branch-for-testing-new-approach`):

1. **`GridProxySoA` (owned by `Grid`, `engine/src/physics/broadphase/grid.{h,cpp}` and `engine/include/platformator/collider.h`):**
   - Assign each collider registered in `Grid` a persistent dense `uint32_t proxyIndex` (`INVALID_PROXY_INDEX = UINT32_MAX`, swap-removed on `Grid::removeCollider` / clear / teardown, repairing the swapped collider's `proxyIndex` AND every `CandidatePairSoA` entry referencing the moved collider via its `adjacentPairs`!).
   - Store:
     - `struct alignas(16) Bounds4 { float minX, maxX, minY, maxY; };`
     - `std::vector<Bounds4> tightBounds;` (16 B per proxy — updated directly inside `publishGeometryRange` and direct `syncFromCache` whenever tight bounds publish).
     - `std::vector<Collider*> colliders;` (back-pointer for swap-remove repair).
     - `std::vector<uint8_t> immediateGeomFlag;` (1 B per proxy — set to `1` for colliders in `colliderChanges.immediate()` with `GEOMETRY_DIRTY`, cleared when consuming the immediate queue).
   - Keep `Collider`'s existing tight bounds fields synchronized as well so narrow phase, raycasts, and external callers remain unchanged in this patch.
2. **`CandidatePairSoA` (owned by `Grid`, `engine/src/physics/colliderpair.h` and `engine/src/physics/broadphase/grid.{h,cpp}`):**
   - Store dense swap-removed parallel arrays indexed by `uint32_t ColliderPair::denseIndex`:
     - `std::vector<uint32_t> proxyA;`
     - `std::vector<uint32_t> proxyB;`
     - `std::vector<uint8_t> hasCollision;` (mirror `ColliderPair::hasCollision` on every contact creation/clear/exit so the pair-queue scan never dereferences `ColliderPair*` for non-overlapping, non-colliding pairs!).
     - `std::vector<ColliderPair*> pairs;`
   - Maintain `denseIndex` on pair creation (`mergePairWitnessDeltas`), swap-removal (`removeCandidatePair` / teardown / clear), and `proxyIndex` swap-removal (update `proxyA[denseIndex]` or `proxyB[denseIndex]` for each pair in the swapped collider's `adjacentPairs`).
   - Add a Debug-only invariant checker verifying `CandidatePairSoA` matches `candidateCollisions`, `proxyA/B` match `objectA/B->proxyIndex`, `hasCollision` matches `pair->hasCollision`, and `tightBounds[proxyIndex]` matches `collider`'s published tight bounds.
3. **Hybrid direct parallel pair-queue scan (`Grid::queuePairsForNarrowPhase()`):**
   - Keep the existing `opCount == 0` return and P5b-1 `candidateCollisions.empty()` serial shortcut unchanged.
   - Define a clear hybrid rule: use the direct `CandidatePairSoA` scan when `candidateCount >= GRID_PAIR_QUEUE_PARALLEL_THRESHOLD && PhysicsManager::hasParallelPhysicsWorkers() && opCount * 4 >= candidateCount` (also document and verify a clean serial or parallel threshold so small worlds / 1-worker runs stay deterministic). Otherwise keep the existing adjacency-based path (`queueNarrowPhasePairsSerial` / `collectNarrowPhasePairs` + `publishNarrowPhasePairs`) so sparse motion (e.g., 50 movers in 10k sleeping pairs) stays `O(movers)`.
   - **Determinism & exact parity:** The direct scan must produce the **exact same** set of queued pairs, `geometryChangedMask` (`ENDPOINT_BIT_A` / `ENDPOINT_BIT_B`), `narrowPhaseQueueIndex`, and deterministic order (matching `pendingNarrowPhasePairs` / collision event order) — or explicitly verify whether `pendingNarrowPhasePairs` order affects any downstream test/benchmark invariant and preserve exact parity with baseline counters, solver states, and event ordering!
   - Remember: a pair `(A, B)` must be queued if and only if `!pair->getIsQueuedForNarrowPhase()` AND `(flagA || flagB)` AND `(hasCollision[k] || overlaps(tightBounds[pA], tightBounds[pB]))`, setting `geometryChangedMask` to include `ENDPOINT_BIT_A` if `flagA` and `ENDPOINT_BIT_B` if `flagB` (note: check what existing `collectNarrowPhasePairs` does when a pair is ALREADY queued from `mergePairWitnessDeltas` — it still ORs `geometryChangedMask`! Handle pre-existing `isQueued` pairs identically!).
   - **SIMD on `Bounds4`:** Implement `overlapsBounds4(const Bounds4&, const Bounds4&)` with branchless 128-bit SSE2 (`_mm_load_ps` on the 16-byte aligned `Bounds4` entries + shuffle/compare/`_mm_movemask_ps`, guarded cleanly with a scalar fallback; verify in Release disassembly that GCC emits packed vector loads/compares with zero branches instead of scalar `ucomiss` jumps). Do **not** split `Bounds4` into 4 separate float arrays with AVX2 `vgatherdps` (that trades 2 cache-line loads/pair for 8 and microcoded gathers on Zen 3+).
   - Clear `immediateGeomFlag[c->proxyIndex] = 0` and `ColliderChangeQueue::markConsumed(c)` for all immediate entries after the scan.
   - Do **not** change `GridCell` layout, `AABB`, `ColliderChangeQueue` representation, or `Collision` storage (those are separate tasks). Keep `P5b-1` intact.

## Verification

1. **Correctness:** Build Debug and Release (`PLATFORMATOR_ENABLE_BENCHMARKS=ON`, `PHASE_TIMINGS=OFF` and `ON`). Run all physics tests (`ctest -L '^physics$'`), including `platformator_grid_pairs_test`, `platformator_collider_pair_cleanup_test`, `platformator_physics_bookkeeping_test`, `platformator_physics_narrow_phase_test`, `platformator_benchmark_contract_test`, `platformator_benchmark_broad_phase`, and `platformator_benchmark_sweep_test`.
2. **Dedicated regression tests (`tests.patch`):**
   - Exercise `GridProxySoA` + `CandidatePairSoA` swap-removal under heavy churn (removing middle colliders with active candidates, verifying surviving pairs keep valid `proxyA/B` and detect subsequent overlap/separation).
   - Exercise the hybrid threshold boundary: sparse motion (`opCount * 4 < candidateCount`) vs. dense motion (`opCount * 4 >= candidateCount`) above `GRID_PAIR_QUEUE_PARALLEL_THRESHOLD`, including:
     - Single-endpoint move (only A moves, only B moves) and dual-endpoint move (both A and B move) checking exact `geometryChangedMask`.
     - Existing active contact separating cleanly (`hasCollision == 1`, tight bounds disjoint → still queued for `onCollisionExit`!).
     - Pre-existing pending pair created in the same flush by `mergePairWitnessDeltas` (already queued, must still accumulate `geometryChangedMask` without duplicate queueing).
     - Exact 1-worker vs. multi-worker parity on contacts, events, and final body states.
3. **Negative-control mutations (disposable, report kills):**
   - Omit updating `CandidatePairSoA::proxyA/B` when swap-removing a collider from `GridProxySoA`.
   - Omit mirroring `hasCollision` in `CandidatePairSoA` (leaving it `0` so separating contacts stop queueing).
   - Omit setting `geometryChangedMask` on an already-queued pair during the direct scan.
4. **Layout & assembly report:** Report exact `sizeof` for modified structs, confirm 16 B `Bounds4` layout, and verify the direct-scan hot loop avoids dereferencing `Collider*` and `ColliderPair*` when `flagA | flagB == 0` or `(!hasCollision && !overlaps)`. State explicitly that cloud runs establish correctness only; local hardware timing follows review.

## Delivery

Return `report.md`, `implementation.patch`, and `tests.patch` to `Platformator-Sync/from_gemini/p6-bp1-proxy-pair-soa/`. Verify both patches apply cleanly in order (`git apply --check --whitespace=error`) against a fresh checkout of `6fab3704`. No commits or pushes.
