# P5d-1DSAP — Single-Axis (X-Only) SegmentedIntervalList with Dirty-Triggered Y Recheck

```yaml
task_id: p5d-1d-sap
branch: branch-for-testing-new-approach
base_commit: 6fab3704e5ec775b4a478655c84477057f901be9
skills: [platformator-handoff, perf-prototype-protocol, mutation-test-pass]
deliverables: [report.md, implementation.patch, tests.patch]
```

Read `docs/neon/context/project.md` and `docs/neon/context/current-research.md` at the brief revision before checking out `base_commit`. Use an isolated clone. No commits or pushes.

## Goal and evidence

Currently, dense `AABB` cells (`engine/src/physics/broadphase/aabb.{h,cpp}`) maintain **two** `SegmentedIntervalList`s (`intervalListX` as `AxisRole::Primary` and `intervalListY` as `AxisRole::Secondary`) and a 72-byte `ColliderBinding` holding both `xBinding` and `yBinding`. Every dense cell pays double `LocalSortArray` chunk allocations, double bulk sort/load on promotion, double endpoint removals, and double axis repairs on every sync.

Even after `MediumCell` handles `5..32`-member cells, `AABB` remains the backing store for `>32`-member dense cells (and is exercised heavily right now on all 65k cluster cells on `6fab3704`). This task prototypes **removing the Y `SegmentedIntervalList` completely**, keeping 1D Sweep-and-Prune on X only, and reconciling Y-only overlap transitions via `intervalListX`'s existing checkpointed `forEachOverlappingInterval()` whenever a synced collider's fat Y bounds change.

## Scope and constraints

Prototype 1D-X-only `AABB` cleanly on `base_commit` (`6fab3704`), keeping public APIs and `GridCell` unchanged:

1. **Remove `intervalListY` from `AABB` (`engine/src/physics/broadphase/aabb.{h,cpp}`, `engine/src/physics/broadphase/segmentedintervallist.{h,cpp}`):**
   - Delete `intervalListY` and `AxisRole::Secondary` (if unused elsewhere; inspect all callers of `SegmentedIntervalList` and `AxisRole` first!).
   - Shrink `AABB::ColliderBinding` from **72 bytes → 48 bytes** (or smaller if exact alignment allows): replace `yBinding` (32 B) with cached `float lastFatMinY, lastFatMaxY;` (8 B, initialized on `add` / `addBatch` / `promoteFromSmall`). Update the `static_assert(sizeof(ColliderBinding) == ...)` accordingly.
2. **Exact 2D overlap reconciliation in `AABB::repair(Collider* element)`:**
   - Step 1: Run `intervalListX.repair(binding->xBinding, newMinX, newMaxX)` as today. Every X-endpoint swap calls `axisOverlapBegin` / `axisOverlapEnd`, which already tests full 2D `pairEligible(A, B)` (fat X + fat Y + directional collision masks) and preserves P3e's temporary-separation suppression!
   - Step 2 (Y-change recheck): Check if `newMinY != binding->lastFatMinY || newMaxY != binding->lastFatMaxY`.
     - If **unchanged** (pure horizontal motion): skip Step 2 completely!
     - If **changed**: update `binding->lastFatMinY = newMinY; binding->lastFatMaxY = newMaxY;` and call `intervalListX.forEachOverlappingInterval(newMinX, newMaxX, [&](Collider* other) { ... })`:
       - Skip `other == element`.
       - Compute `const bool eligible = pairEligible(element, other);` (checks published 2D fat bounds + filters).
       - Check `const PairKey key(element, other);` against `pairsWithBothAxisOverlapping`:
         - If `eligible` and not in `pairsWithBothAxisOverlapping`: insert + `recordDelta(element, other, +1)`.
         - If `!eligible` and in `pairsWithBothAxisOverlapping`: erase + `recordDelta(element, other, -1)`.
   - **Audit EVERY multi-mover batch edge case rigorously** (document the proof in `report.md`!):
     - Pure Y motion while already overlapping on X (start overlap and end overlap).
     - Narrow collider completely nested inside a wide collider on X (`B.minX < A.minX < A.maxX < B.maxX`) where `A` moves in Y only, or `B` moves in Y only — verify `forEachOverlappingInterval` checkpoints catch `B` even when `B` starts in an earlier `LocalSortArray` chunk!
     - Simultaneous X+Y motion of both `A` and `B` in the same cell flush (both orderings: `repair(A)` before `repair(B)` and `repair(B)` before `repair(A)`), including P3e transient-separation cases where `A.newX` separates from `B.oldX` while overlapping `B.newX` and changing Y!
     - `promoteFromSmall`: ensure `lastFatMinY` / `lastFatMaxY` are initialized from the collider's **old** (or pre-repair) fat bounds — wait: think carefully! During `promoteFromSmall`, `survivors` already had their published fat bounds updated before promotion, so `synced` survivors in `promoteFromSmall` MUST reconcile any Y-only changes against pre-promotion `oldPairs`! Verify `promoteFromSmall` handles a survivor whose X never swapped during promotion while its Y changed!
     - `add` / `addBatch` / `remove` / `removeBatch`: verify `intervalListX` handles all additions and removals cleanly (including P3e and multi-chunk removals).
     - Check whether `forEachOverlappingInterval` can visit a duplicate collider (e.g., if an interval's `min` is in `chunks[low]` AND it appeared in `chunks[low-1]->getCheckpoints()` — verify `SegmentedIntervalList` invariant guarantees disjointness!) and verify `forEachOverlappingInterval` handles inclusive endpoint equality (`maxCoord == endpoint.position`, `minCoord == lastEndpoint.position`).
3. Do **not** modify `GridCell` tiers, `ColliderPair`, or `Grid` outside what `AABB` / `SegmentedIntervalList` need.

## Verification

1. **Correctness:** Build Debug and Release (`PLATFORMATOR_ENABLE_BENCHMARKS=ON`, `PHASE_TIMINGS=OFF` and `ON`). Run all physics tests (`ctest -L '^physics$'`), especially `platformator_grid_pairs_test` (dynamic oracle!), `platformator_regression_tests`, `platformator_raycast_test`, `platformator_collider_pair_cleanup_test`, and `platformator_benchmark_broad_phase`.
2. **Dedicated regression tests (`tests.patch`):**
   - Pure Y-only motion entering and leaving overlap while stationary on X inside a dense `AABB` cell (both >32 members and multi-chunk >64 members spanning multiple `LocalSortArray` chunks!).
   - Wide-collider / narrow-collider nesting across multiple `LocalSortArray` chunks: `B` starts in chunk 0 and ends in chunk 3 while `A` sits in chunk 2; move `A` in Y only (enter + exit) AND move `B` in Y only (enter + exit), checking exact witnesses against the brute-force oracle.
   - Simultaneous dual-mover diagonal & opposing X+Y batches (both repair orders) + `promoteFromSmall` with a Y-only-changed survivor.
   - Vertical stack stress test (e.g., 64 bodies sharing identical X coordinates moving vertically) confirming exact pair & witness parity and noting the `O(N)` X-overlap cost trade-off in `report.md`.
3. **Negative-control mutations (disposable, report kills):**
   - Omit the Step 2 Y-change recheck in `AABB::repair` (confirming the pure-Y dense test catches it immediately).
   - Omit checkpoint traversal in `forEachOverlappingInterval` (confirming the multi-chunk wide/narrow Y-only test catches it).
4. **Analysis in `report.md`:** Report exact `sizeof(AABB)`, `sizeof(ColliderBinding)`, heap allocations saved per dense cell, worst-case trade-off (vertical stacks sharing X vs. scattered/horizontal dense cells), and recommendation on pairing `P5d-1DSAP` with `MediumCell` (for `>32`-member cells). State explicitly that cloud runs establish correctness only; local timing follows review.

## Delivery

Return `report.md`, `implementation.patch`, and `tests.patch` to `Platformator-Sync/from_gemini/p5d-1d-sap/`. Verify both patches apply cleanly in order (`git apply --check --whitespace=error`) against a fresh checkout of `6fab3704`. No commits or pushes.
