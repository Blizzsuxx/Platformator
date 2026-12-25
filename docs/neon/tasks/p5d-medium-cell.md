# P5d-MC — Pooled Flat MediumCell (5–32 Members) with AVX2 Bitset Sweep

```yaml
task_id: p5d-medium-cell
branch: branch-for-testing-new-approach
base_commit: 6fab3704e5ec775b4a478655c84477057f901be9
skills: [platformator-handoff, perf-prototype-protocol, mutation-test-pass]
deliverables: [report.md, implementation.patch, tests.patch]
```

Read `docs/neon/context/project.md` and `docs/neon/context/current-research.md` at the brief revision before checking out `base_commit`. Use an isolated clone. No commits or pushes.

## Goal and evidence

On 65,536 clustered circles, full-refresh steps spike to **15.893 ms**, with `cells_ns` alone consuming **4.916 ms** on refresh steps. `p5d-refresh-spike` proved that **100% of occupied cluster cells have 5–28 members (`occ_33_plus = 0`)**, yet every cell with `>= 5` members currently promotes immediately to a full `AABB` containing two `SegmentedIntervalList`s, `LocalSortArray` chunks, `ChunkedSlotPool<ColliderBinding>`, `FlatPointerMap`, and `FlatHashSet` — totaling **~4.5–6.0 KiB across ~10 heap allocations per cell (~30–38 MiB across 6,388 cluster cells)**!

Introducing a pooled `MediumCell` tier for **5–32 members** (keeping `GridCell` at **64 bytes**) reduces cluster cell memory from **30–38 MiB → ~2.5 MiB**, eliminates intra-cell transient `(+1, -1)` witness churn completely, and evaluates all-pairs fat-bound overlap via stack-local SoA bounds + AVX2 8-wide comparisons (with a clean scalar fallback). Projected gain: **−4.1 to −4.4 ms on 65k cluster refresh steps** (~−0.7 ms full-step average), with zero regression on `<= 4`-member lane cells.

## Scope and constraints

Prototype `MediumCell` cleanly on `base_commit` (`6fab3704`), keeping public APIs intact and **keeping `sizeof(GridCell) == 64` bytes**:

1. **Three-tier `GridCell` storage (`engine/src/physics/broadphase/gridcell.{h,cpp}`, `engine/src/physics/broadphase/grid.{h,cpp}`):**
   - **Small (`0..4` members):** Existing inline `smallMembers[4]` + `smallOverlapMask` (`GridCell` stays 64 B!).
   - **Medium (`5..32` members):** Pooled `MediumCell` allocated from a `Grid`-owned `ChunkedSlotPool<MediumCell, 32, 256>` (or equivalent stable pool). Store a tagged pointer or single pointer + 2-bit storage mode (`Small`, `Medium`, `Dense`) in the existing `denseAabb` slot (plus existing padding byte) so `sizeof(GridCell)` remains **64 bytes**!
     - `MediumCell` layout (~392–400 B):
       - `std::array<Collider*, 32> members{};` (256 B)
       - `std::array<uint32_t, 32> overlapMask{};` (128 B — bit `j` in `overlapMask[i]` is `1` iff `(i, j)` is currently a witnessed overlapping eligible pair; symmetric or upper-triangular)
       - `uint8_t count = 0;`
     - Release `MediumCell` back to the `Grid` pool when the cell becomes empty (`releaseDenseStorage` / reclamation) or promotes to `Dense`.
   - **Dense (`> 32` members):** Existing `std::unique_ptr<AABB>` (`SegmentedIntervalList`), promoted cleanly from `MediumCell` when `survivors + additions > 32`!
2. **MediumCell flush semantics (`flushPendingOperations`):**
   - Handle all transitions cleanly and deterministically:
     - `Small -> Medium` (`survivors + additions` in `5..32`): transfer `smallMembers` & `smallOverlapMask` bit-for-bit into `MediumCell`, apply removals/syncs/additions, compute exact net `PairDelta`s (`+1` / `-1`).
     - `Medium -> Medium` (stays in `1..32`; or demote/release when empty `0`):
       1. Process `collidersToRemove`: emit `-1` for every set bit in the removed member's `overlapMask` (clearing partner bits), swap-remove from `members` and `overlapMask` (carefully swapping both row and column bits — or compacting cleanly with zero stale bits!).
       2. Process `collidersToAdd`: append new members (`overlapMask[newIdx] = 0`).
       3. Gather stack-local 32-element aligned SoA arrays (`alignas(32) float minX[32], maxX[32], minY[32], maxY[32]; uint32_t group[32], mask[32];`) once per dirty `MediumCell`.
       4. Mark a `uint32_t dirtyMask` covering all synced and newly added indices. For every dirty index `i` (handling pairs where both `i` and `j` are dirty once!), compute the new 32-bit eligible overlap mask against `0..count-1` using **AVX2 8-wide comparisons** (guarded by `#if PLATFORMATOR_HAS_RUNTIME_AVX2` + `cpuSupportsAVX2()`, with an identical scalar fallback):
          - Fat-bound overlap: `(minX[i] <= maxX[j]) & (maxX[i] >= minX[j]) & (minY[i] <= maxY[j]) & (maxY[i] >= minY[j])`
          - Bidirectional collision filters: `((group[i] & mask[j]) != 0) & ((group[j] & mask[i]) != 0)`
          - Exclude self (`j != i`).
       5. Diff `added = newMask & ~oldMask` and `removed = oldMask & ~newMask` via `std::countr_zero` / bit iteration; emit exact net `(+1, -1)` `PairDelta`s and update `overlapMask[i]` and partner bits!
     - `Medium -> Dense` (`survivors + additions > 32`): promote `MediumCell` to `AABB` using the exact same `promoteFromSmall` contract (passing surviving members, synced members, existing witnessed `PairKey`s from `overlapMask`, and additions), then release the `MediumCell` back to the pool!
     - **Thread safety:** `MediumCell` allocation/promotion/release must **never** mutate a shared `Grid` pool concurrently from cell workers! Either allocate/recycle `MediumCell`s serially during `stageCellStructure` / `reclaimEmptyCells` (or use per-worker pool/free-lists or pre-assigned medium cells before `parallel_for`). Prove data-race freedom explicitly!
3. **Queries & diagnostics:**
   - Implement `MediumCell::containsOverlappingPair`, `forEachRegisteredCollider`, and `forEachOverlappingAABB` (preserving exact dense primary-axis visit order `(fatMinX, handle.slot, pointer)` so raycasts and AABB queries match baseline deterministically!).
   - Keep `Grid`'s occupancy/diagnostic counters accurate (`getColliderCount()`, `isEmpty()`, etc.).
   - Do **not** modify `ColliderPair`, `GridProxySoA`, `FlatCellMap` sharding, or `SegmentedIntervalList`.

## Verification

1. **Correctness:** Build Debug and Release (`PLATFORMATOR_ENABLE_BENCHMARKS=ON`, `PHASE_TIMINGS=OFF` and `ON`). Run all physics tests (`ctest -L '^physics$'`), including `platformator_grid_pairs_test` (oracle!), `platformator_raycast_test`, `platformator_collider_pair_cleanup_test`, `platformator_physics_bookkeeping_test`, `platformator_benchmark_contract_test`, and `platformator_benchmark_broad_phase`.
2. **Dedicated regression tests (`tests.patch`):**
   - Verify all tier transitions against the dynamic brute-force pair & witness oracle:
     - `Small (4) -> Medium (5..32) -> Empty (0)` (including recycling the cell key)
     - `Small (4) -> Medium (20) -> Dense (35)` (promotion across 32 boundary, preserving existing pairs, syncing survivors, and retiring members in the same flush!)
     - `Small (4) -> Dense (40)` directly in one flush (batch of 36 additions)
     - `Medium` swap-remove of middle/first/last members with active overlaps, verifying row/column bit maintenance leaves zero ghost pairs or lost witnesses
     - AVX2 vs. scalar mask parity check (testing boundary values `<=` / `>=`, grazing equality, directional collision masks, and bit indices 0..31 including bit 31!)
     - Raycast & `forEachOverlappingAABB` tie-breaking order parity across `Small`, `Medium`, and `Dense` cells!
3. **Negative-control mutations (disposable, report kills):**
   - Corrupt column-bit swap during `MediumCell` swap-remove.
   - Use `<` instead of `<=` on inclusive fat-bound overlap in the AVX2/scalar sweep.
   - Drop pre-existing `MediumCell` pairs when promoting `Medium -> Dense`.
4. **Layout & memory report:** Assert `static_assert(sizeof(GridCell) == 64)` and report `sizeof(MediumCell)`, worker concurrency proof, and AVX2 disassembly check. State explicitly that cloud runs establish correctness only; local timing follows review.

## Delivery

Return `report.md`, `implementation.patch`, and `tests.patch` to `Platformator-Sync/from_gemini/p5d-medium-cell/`. Verify both patches apply cleanly in order (`git apply --check --whitespace=error`) against a fresh checkout of `6fab3704`. No commits or pushes.
