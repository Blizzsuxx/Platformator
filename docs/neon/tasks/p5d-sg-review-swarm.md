# P5d-SG — Adversarial Read-Only Review Swarm Audit

```yaml
task_id: p5d-sg-review-swarm
branch: branch-for-testing-new-approach
base_commit: ac55114145b920d95a1a82c3ffff11441f91f40a
skills: [platformator-handoff, review-swarm]
deliverables: [report.md]
```

At the published brief revision read [project.md](../context/project.md) and [current-research.md](../context/current-research.md). Save [docs/neon/inputs/p5d-sharded-grid.patch](../inputs/p5d-sharded-grid.patch) outside the clone before checking out `base_commit` (`ac55114145b920d95a1a82c3ffff11441f91f40a`). Verify SHA-256 `755c7d296d26ea9d270c87e9f0c6a8a9c436136bbf95728ba17baa40d5aae1a1`, then `git apply --check --whitespace=error` and inspect the patched tree. **Strictly read-only audit — no builds, no compiles, no patches.** No commits or pushes.

## Assignment

Treat `p5d-sharded-grid.patch` as an unreviewed candidate before integrating `ShardedCellMap<32>` (and composing it with `MediumCell`). Perform an adversarial `review-swarm` audit covering:

1. **Concurrency & C++20 memory-model safety (`grid.cpp`, `grid.h`, `gridmaps.h`):**
   - Audit Step A (parallel retirement + structural diff fan-out) and Step B (parallel 32-shard commit):
     - Can the same `Collider*` EVER appear in both `pendingRetirements` and `structuralWork` (or twice in either list) in the same flush? If so, Step A or Step B would race on `gridCellRange`, `isRegisteredInGrid`, `cachedCellCount`, or `cachedCells[cacheSlot]`!
     - Trace `Collider::cachedCells[cacheSlot] = &cell` across Step A and Step B: when a collider migrates or rebuilds filters (removing old cells and adding new cells), can a removal from shard `s1` and an add in shard `s2` ever race on `cachedCells`, or leave a stale/dangling pointer in `cachedCells[0..cachedCellCount-1]` if a collider shrinks from 4 cells to 2 or becomes uncached (`>4`)?
     - Check `activeCellBounds` reduction across chunks and shards, `GridCell::pendingOpIndex` collisions across shards, `reclaimEmptyCells()` per-shard recycle budget (`maxRecycledPerShard = 128`), and `clearAll()` / teardown ordering!
2. **Exact serial-vs-parallel determinism & diagnostics:**
   - Verify whether every cell's `collidersToRemove`, `collidersToSync`, and `collidersToAdd` receive the exact same colliders in the exact same order as the serial baseline across `>= 512` structural ops, including retirement-before-readd, filter rebuilds, and partial refreshes!
   - Verify `Grid::updateDirtyCells()` parallel flattening across shards and all `PHASE_TIMINGS` / `WORK_PROBES` counters (`occupied_cell_count`, `dirty_cells`, `cell_add_ops`, `cell_remove_ops`, `cell_sync_ops`, `reclaimed_cells`, `touched_cells_*`, `touched_ops_*`).
   - Verify `physicsraycast.cpp` (`visitRayCellsDDA` and `visitRayCellsFallback`) with `ShardedCellMap<32>`: does raycast order, deduplication, or empty-grid behavior change at all?
3. **Hot-path & memory trade-offs:**
   - Audit `Grid` growth (`9,088 B`, `alignas(64)`) and `shardStagingChunks` memory/allocation overhead when `structuralOps == 512` vs. `65,536` (and check whether small/ordinary flushes pay zero overhead!).
   - Check `ShardedCellMap<32>::size()` and `empty()` cost (looping 32 shards vs. cached count), and check `shardIndex(key)` hash quality and bit independence from `FlatCellMap`'s probe mask.
   - Check how cleanly `ShardedCellMap<32>` composes with `MediumCell` (`P5d-MC-fix2`) in `updateDirtyCells()`!

## Evidence and delivery

Return `report.md` to `Platformator-Sync/from_gemini/p5d-sg-review-swarm/`. Include:
- A single **Go**, **Revise**, or **Pivot** verdict.
- Ranked findings (**P0 / P1 / P2**) with exact file paths, symbol names, and line numbers.
- The smallest concrete checks or fixes that would flip the verdict.
- Explicitly note the limitations of a read-only audit. No commits or pushes.
