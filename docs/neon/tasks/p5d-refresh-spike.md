# Investigate 65k synchronized refresh spikes in broad-phase

```yaml
task_id: p5d-refresh-spike
branch: branch-for-testing-new-approach
base_commit: 3ee3b126c5ccd6cbdf7485172d35ad71d87a9ef5
skills: [platformator-handoff, review-swarm, get-more-perspectives]
deliverables: [report.md]
```

Read the [project notes](../context/project.md), [current research](../context/current-research.md), [post-P4b-4e profile](../../physics/README.md#post-p4b-4e-profile) and [P5d history](../../physics/implementation.md#p5d-1--cached-cell-syncs) at the latest revision on `branch-for-testing-new-approach`. Save these instructions outside the disposable clone before switching to `base_commit`. Note that P5a-S (geometry scratch split) is being integrated on top of `3ee3b126`. Read-only investigation and design task; no patches or cloud timing.

## Question

After P4b-4e, P5b-1 and P5a-S, 65,536-body **ordinary** steps are fast (~3.7 ms in lanes, ~4.9 ms in clusters), but synchronized **refresh** steps still spike sharply — **~10.5 ms** in lanes (exceeding the 8.33 ms / 120 Hz budget) and **~15.9 ms** in clusters (`P5-profile-p4b4e`):

- **Lanes refresh delta (`+6.85 ms`)**: `structure_ns` = **4.10 ms** (60% of spike), `cells_ns` = **1.16 ms** (17%), `reclaim_ns` = **0.39 ms** (6%).
- **Clusters refresh delta (`+10.74 ms`)**: `cells_ns` = **4.92 ms** (46% of spike), `reduce_ns` = **2.94 ms** (27%, of which `reduce_apply_ns` = **2.23 ms**, `reduce_sort_ns` = **0.64 ms**), `structure_ns` = **2.31 ms** (22%).

Why are `structure_ns`, `cells_ns`, and `reduce_apply_ns` still so expensive, and what **real architectural improvements** (not synthetic benchmark-only tricks) can cut refresh spikes dramatically?

## Scope of Investigation

Audit the exact code on `3ee3b126` in `engine/src/physics/broadphase/{grid,gridcell,aabb,gridmaps,segmentedintervallist}.{h,cpp}` across four specific areas:

1. **Inside `structure_ns` (`stageColliderRemovals` + `applyStructuralChanges`: 4.10 ms lanes / 2.31 ms clusters)**
   - Break down every operation performed serially per collider across ~91k retained syncs + ~12k cell adds + ~12k cell removes on 43k dirty lane cells (or 6.4k dense cluster cells):
     - `FlatCellMap` lookups (`cells.find` / `cells.getOrCreate`), `ensureCellPendingOps`, `cellsWithOperations.push_back`, `scratch.cellPendingOps` growth/indexing, and `collidersToSync`/`collidersToAdd`/`collidersToRemove` vector appends.
     - Why P5d-1 and P5d-2 failed (recall: moving cached-sync collection into publication helped clusters slightly but regressed lanes due to extra publication traffic / indirect work).
   - **Can structural staging be parallelized cleanly?** Analyze spatial/hash-sharded staging (e.g., partitioning cell keys across `K` worker shards or parallelizing per-collider range diffing into shard-local buffers, then updating each shard's cells in parallel without global `FlatCellMap` locks, or a flat/open-addressed cell table design). Check exact failure boundaries, `activeCellBounds`, `cachedCells` pointer stability, and determinism!
2. **Inside `cells_ns` (`updateDirtyCells`: 4.92 ms clusters / 1.16 ms lanes)**
   - In clusters, 6,388 dense cells (average ~15.6 members, peak 28, ~90k sync ops + ~9k adds + ~9k removes) take **4.92 ms across 6 workers** (~29.5 CPU-ms total, or ~325 ns per sync op!).
   - Trace `GridCell::flushPendingOperations` -> `AABB::repair` -> `SegmentedIntervalList` (`localsortarray.h`, `aabb.cpp`, `segmentedintervallist.cpp`):
     - Why is each dense sync op taking ~325 ns? Audit pointer chasing (`ColliderBinding` 72 B, `Collider*` fat bounds/filter loads, `LocalSortArray` chunk walks, `X` and `Y` list repairs, `BatchScratch` hash/set lookups, P3e overlap re-checks, and TBB chunk load balancing across cells of occupancy 1–32).
     - Compare keeping `SegmentedIntervalList` for medium cells (5–32 members!) vs. a **flat sorted array (or unsorted SIMD sweep)** for medium cells up to e.g. 32–64 members! Note: in clusters, **100% of cells have ≤32 members (`occ_33_plus = 0`)**, yet every cell with ≥5 members allocates a full `AABB` + two `SegmentedIntervalList`s + `LocalSortArray` chunks (1,384 B base)!
3. **Inside `reduce_apply_ns` (`mergePairWitnessDeltas`: 2.23 ms clusters for ~20k unique pair deltas)**
   - ~20k unique pairs taking **2.23 ms** is **~110 ns per unique pair** serially!
   - Trace `applyPairWitnessDelta` (`FlatCandidatePairPool::find` / `findOrEmplace`, `ChunkedSlotPool<ColliderPair>`, `adjacentPairs` push/swap-remove, `queuePairIfNeeded`, `onCandidatePairRemoved`). Identify where those ~110 ns go and whether batching, compacting `ColliderPair`, or sharding/parallelizing witness updates can cut it cleanly.
4. **Refresh cadence & padding policy (algorithmic sanity check)**
   - Briefly evaluate whether the current fat-AABB padding rule (`engine/src/physics/collider.cpp`) has any legitimate general-purpose inefficiency (e.g., symmetric vs. velocity-biased hysteresis, or re-projecting unnecessarily on minor direction reversals), while explicitly rejecting fake jitter/randomization hacks that only game synchronized benchmarks.

## Deliverable

Return `report.md` via `platformator-handoff` to `Platformator-Sync/from_gemini/p5d-refresh-spike/`. Include:
1. Exact line-by-line cost attribution hypotheses for `structure_ns`, `cells_ns`, and `reduce_apply_ns` (plus what small diagnostic sub-timers, if any, would confirm them locally).
2. A concrete analysis of the **medium-cell (5–32 members) flat-array vs. SegmentedIntervalList** opportunity and **parallel sharded staging** feasibility.
3. A ranked action plan (top 2–3 highest-leverage, cleanest prototypes) with expected impact on both lanes (<8.33 ms refresh target) and clusters, invariants to preserve, and risk ratings.

Read-only investigation only — no patches, no cloud timing, no commits or pushes.
