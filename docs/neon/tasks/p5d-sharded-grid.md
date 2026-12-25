# P5d-SG — Parallel Hash-Sharded Cell Map (`ShardedCellMap<K=32>`) and Structural Staging

```yaml
task_id: p5d-sharded-grid
branch: branch-for-testing-new-approach
base_commit: ac551141e3c4c475f9f94f0463752467c4694923
skills: [platformator-handoff, perf-prototype-protocol, mutation-test-pass]
deliverables: [report.md, implementation.patch, tests.patch]
```

Read `docs/neon/context/project.md` and `docs/neon/context/current-research.md` at the brief revision before checking out `base_commit`. Use an isolated clone. No commits or pushes.

## Goal and evidence

In the post-P5c-2 diagnostic profile (`build/physics-reports/P5c2-p5b2-profile/`), 65k dynamic lane refresh steps take **11.320 ms** (exceeding the **8.33 ms / 120 Hz** budget), with **`structure_ns` alone consuming 4.452 ms (39.3% of the entire refresh step)** and `reclaim_ns` adding `0.414 ms`. On 65k clusters, `structure_ns` adds another **2.520 ms** on refresh steps.

`p5d-refresh-spike` identified why: `Grid::applyStructuralChanges` runs serially on 1 thread over 40k–46k scattered `GridCell` objects (~10–14 MiB working set across `FlatCellMap`, `GridCell`, and `cellPendingOps` vectors). Hash-sharding the spatial cell map into `K = 32` independent shards (`shard = (hash(key) >> 56) & 31`, or equivalent well-mixed top-bit split disjoint from the low-bit intra-shard probe mask!), fanning out per-collider cell diffs in parallel (when `structuralOps >= 512`), and committing each shard in parallel (`~1,340` lane cells/shard = L2-resident!) is projected to cut lane `structure_ns` from **4.45 ms → ~1.0–1.3 ms** and push **65k lane refreshes below 8.33 ms / 120 Hz**!

## Scope and constraints

Prototype `ShardedCellMap<K=32>` cleanly on `base_commit` (`ac551141`), keeping public APIs, `GridCell` (64 B), `AABB`, `ColliderPair`, and `Grid::queuePairsForNarrowPhase` unchanged:

1. **Sharded cell storage (`engine/src/physics/broadphase/gridmaps.h`, `grid.{h,cpp}`):**
   - Replace `FlatCellMap cells` with `ShardedCellMap<32>` (32 independent `FlatCellMap` shards, each owning its own `ChunkedSlotPool<GridCell>` and hash table so shards share **zero** mutable state and preserve stable `GridCell*` addresses for `Collider::cachedCells`!).
   - **Critical hash-bit rule:** Use independent hash bits for shard selection vs. intra-shard table indexing (e.g., mix `(x, y)` with a 64-bit bijective hash, take top 5 bits `(h >> 59) & 31` for shard ID, and use lower bits for the shard's power-of-2 open-addressed table) so shard clustering cannot degrade probe lengths.
   - Keep `find(key)`, `findOrCreate(key, owner)`, `erase(key)`, `size()`, `empty()`, `clear()`, and `forEach(fn)` working seamlessly for raycasts, AABB queries, diagnostics, and tests! (Make `forEach` deterministic by iterating shards `0..31` in order.)
2. **Parallel structural fan-out & shard commit (`Grid::applyStructuralChanges`):**
   - Keep the **serial fast path** when `!PhysicsManager::hasParallelPhysicsWorkers()` or total structural ops (retirements + structural items) `< 512` (so small worlds and 1-worker runs pay zero dispatch overhead and stay simple).
   - **Parallel path (`>= 512` structural ops, `hasParallelPhysicsWorkers()`):**
     - **Step A (Parallel diff & shard bucket fan-out):** Divide structural items (and retirements, preserving exact retirement-first ordering!) across chunks in `tbb::parallel_for`. Each chunk writes compact `{GridCellKey key, Collider* collider, OpKind kind}` (or `{GridCell* cachedCell, ...}` where valid!) into chunk-local per-shard staging buffers (`chunkBuffers[chunkIdx][shard]`) AND updates collider-local state (`gridCellRange`, `isRegisteredInGrid`, `cachedCellCount`, `cachedCells` — **WAIT:** be careful about `cachedCells` when creating brand-new cells! If a collider touches a brand-new cell that doesn't exist yet, either fill `cachedCells` during Step B or via a small fixup list — never race on a collider's `cachedCells` across two shards!).
     - **CRITICAL CONCURRENCY CHECK on `Collider::cachedCells`!**
       A single collider can span 2 or 4 cells that hash into **different shards**! Therefore, **two shard workers MUST NEVER write to the same `Collider::cachedCells[slot]` concurrently!**
       Solve this cleanly (choose the cleanest race-free pattern and prove it in `report.md`):
       - **Pattern 1 (Recommended — 2-line fixup or slot-indexed write):** In Step A (per-collider, disjoint across colliders!), compute `newRange` and `slotCount = width * height <= 4`, set `collider->cachedCellCount = (fits ? slotCount : 0)` and emit `{key, collider, op, cacheSlot}` (`cacheSlot` in `0..3` or `0xFF` if uncached) to each target shard. Because each `(collider, cacheSlot)` pair is unique to ONE cell key (and therefore ONE shard!), writing `collider->cachedCells[cacheSlot] = cell` from that shard's worker writes to a **disjoint 8-byte slot** — wait: on x86-64 writing different `GridCell*` array elements `cachedCells[0]` and `cachedCells[1]` is data-race-free in C++20 (`[intro.memory]` distinct array elements are separate memory locations!), AND `cachedCellCount` was ALREADY written in Step A before the barrier! Verify this under **ThreadSanitizer / careful audit** (or even simpler: if a collider has `slotCount <= 4`, store `{collider, cacheSlot, cell}` in a small per-shard vector and scatter, OR write `cachedCells[cacheSlot]` directly since array elements are distinct C++ memory locations with zero torn writes and zero bitfield sharing!). Document the exact C++20 memory-model proof in `report.md`!
     - **Step B (Parallel per-shard commit):** Run `tbb::parallel_for(0..32)` over the 32 shards. Each shard worker drains all chunks `0..chunkCount-1` for its shard **in deterministic chunk order** (retirements first, then additions/removals/syncs!), calls `shard.findOrCreate(key, owner)` / `shard.find(key)`, appends to shard-local `cellsWithOperations` and `cellPendingOps` (using per-shard `pendingOpIndex`!), and records any potentially-empty cells in a shard-local vector.
     - **Step C (Cell flush & parallel shard reclamation):**
       - `updateDirtyCells()` can iterate across the flat merged list (or directly across shard dirty-cell ranges!) in `tbb::parallel_for` with zero changes to `GridCell::flushPendingOperations`!
       - `reclaimEmptyCells()` runs `tbb::parallel_for(0..32)` over shards with potentially-empty cells, erasing empty cells strictly inside their owning shard!
3. **Determinism & exact parity:**
   - **Every per-cell operation list (`collidersToRemove`, `collidersToSync`, `collidersToAdd`) MUST receive the exact same colliders in the exact same order** as the serial baseline, so `GridCell` / `AABB` / `PairDelta` / `CandidatePair` / `PendingNarrowPhasePairs` / collision events / body states match `ac551141` **identically** (1-worker vs. multi-worker AND vs. stock)!
   - Preserve exact `Grid` diagnostic counters (`occupied_cell_count`, `dirty_cells`, `cell_add_ops`, `cell_remove_ops`, `cell_sync_ops`, `reclaimed_cells`, etc.).
   - Keep `GridCell` untouched at 64 bytes so this patch merges cleanly with `P5d-MC` (`MediumCell`) later!

## Verification

1. **Correctness:** Build Debug and Release (`PLATFORMATOR_BUILD_BENCHMARKS=ON`, `PHASE_TIMINGS=OFF` and `ON`). Run all 13 Debug physics tests (`ctest -L '^physics$'`), `platformator_benchmark_contract_test`, `platformator_benchmark_broad_phase`, and `platformator_benchmark_sweep_test`.
2. **Dedicated regression tests (`tests.patch`):**
   - Multi-shard boundary stress test (`>= 1,024` colliders spanning 1, 2, 4, and >4 cells crossing shard boundaries with simultaneous additions, migrations, filter rebuilds, unchanged-range syncs, and retirements) verifying exact **1-worker vs. multi-worker parity** on occupied cell counts, candidate pairs, witnesses, `cachedCells` pointers (every cached pointer matches `cells.find(key)`!), and raycasts.
   - Cell reclamation & key reuse across all 32 shards (populate >1,024 colliders across all 32 shards, retire/move them to trigger parallel `reclaimEmptyCells()`, then repopulate the same keys and verify zero dangling `cachedCells` or stale `pendingOpIndex`).
   - Failed projection / exception safety (out-of-range projection in `prepareGeometryRange` must still abort before any shard is mutated!).
3. **Negative-control mutations (disposable, report kills):**
   - Skip writing `cachedCells[cacheSlot]` for newly created cells during Step B (confirming `cachedCells` / subsequent migration test catches it).
   - Process chunk buffers out of order or after additions instead of retirements-first inside a shard (confirming retirement/re-add or order parity test catches it).
4. **Report:** Document the hash-sharding function and shard balance across 65k lanes and clusters, the C++20 data-race-freedom proof for `cachedCells` and shard ownership, exact struct sizes, and test/mutation logs. State explicitly that cloud runs establish correctness only; local hardware timing follows review.

## Delivery

Return `report.md`, `implementation.patch`, and `tests.patch` to `Platformator-Sync/from_gemini/p5d-sharded-grid/`. Verify both patches apply cleanly in order (`git apply --check --whitespace=error`) against a fresh checkout of `ac551141`. No commits or pushes.
