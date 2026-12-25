# P5d-RA — Witness Reduction Apply Tier A Optimizations

```yaml
task_id: p5d-reduce-tier-a
branch: branch-for-testing-new-approach
base_commit: 6fab3704e5ec775b4a478655c84477057f901be9
skills: [platformator-handoff, perf-prototype-protocol, mutation-test-pass]
deliverables: [report.md, implementation.patch, tests.patch]
```

Read `docs/neon/context/project.md` and `docs/neon/context/current-research.md` at the brief revision before checking out `base_commit`. Use an isolated clone. No commits or pushes.

## Goal and evidence

On 65,536 clustered circles, `reduce_ns` consumes **2.939 ms** on refresh steps, of which **2.234 ms (76%)** is spent serially in `reduce_apply_ns` (`Grid::mergePairWitnessDeltas`). `p5d-refresh-spike` identified four low-risk, high-leverage inefficiencies inside `mergePairWitnessDeltas` and `onCandidatePairRemoved`:

1. **`ColliderPair::witnessCount` sits on Cache Line 2 (offset 144)** past the 80-byte embedded `Collision` (`collisionStorage`), causing an extra cache-line fetch on every single witness increment/decrement even when `hasCollision == false`!
2. **Double hash-table probe on pair removal (`engine/src/physics/broadphase/grid.cpp`):** `mergePairWitnessDeltas` calls `candidateCollisions.find(key)` to get the pair, then calls `candidateCollisions.erase(key)` — probing the ~6 MiB open-addressed hash table a second time for the exact same key!
3. **Unconditional Rigidbody dereference on non-colliding pair removal:** `PhysicsManager::onCandidatePairRemoved(ColliderPair* pair)` unconditionally loads `pair->getObjectA()->getAttachedRigidbody()` and `pair->getObjectB()->getAttachedRigidbody()` (or checks solver membership) even when `!pair->hasCollision` (100% of cluster pairs have zero active contacts!).
4. **No software prefetch** across the sorted `mergedPairDeltas` array during hash-table lookups.

Projected gain: **−0.8 to −1.1 ms on 65k cluster refresh steps** with a compact (~40–80 LOC) diff and zero architectural risk.

## Scope and constraints

Implement all four Tier A improvements cleanly on `base_commit` (`6fab3704`), keeping public APIs intact (internal `ColliderPair` ABI change is permitted on `branch-for-testing-new-approach`):

1. **Move `witnessCount` to Cache Line 0 (`engine/src/physics/colliderpair.h`):**
   - Place `int32_t witnessCount = 0;` on Cache Line 0 alongside `objectA`, `objectB`, `narrowPhaseQueueIndex`, `hasCollision`, and `geometryChangedMask` (note `cachedRbA` / `cachedRbB` can move after `collisionStorage` if needed to keep `witnessCount` strictly inside bytes `0..63`, OR verify exact offsets with `offsetof` so `objectA`, `objectB`, `narrowPhaseQueueIndex`, `hasCollision`, `geometryChangedMask`, and `witnessCount` all sit in bytes `0..63` without growing `sizeof(ColliderPair)`!). Check whether moving `cachedRbA`/`cachedRbB` affects solver packing (`many_pyramids`) — report exact `offsetof` table and check if `cachedRbA`/`cachedRbB` can stay on CL0 or CL1 with `collisionStorage`!
   - **Check carefully:** Right now bytes 0..55 of `ColliderPair` have 53 used bytes + 3 padding bytes before `collisionStorage` at 56. Moving `islandContactIndex` or `kinematicSolverIndex` (4 B) or `solverColor` + padding allows `witnessCount` (4 B) to fit on Cache Line 0 (`offset < 64`) WITHOUT evicting `cachedRbA`/`cachedRbB` from Cache Line 0! Verify with `static_assert(offsetof(ColliderPair, witnessCount) + sizeof(int32_t) <= 64)`!
2. **Single-probe removal in `FlatPairMap` / `FlatHashMap` (`engine/src/core/flatmap.h` and `engine/src/physics/broadphase/grid.cpp`):**
   - Add a clean single-probe erase helper (e.g., `eraseSlot` / `eraseAt` / `findSlot` or `take(key)` — inspect `engine/src/core/flatmap.h` for the existing linear-probing / backward-shift delete implementation!) so `mergePairWitnessDeltas` probes the hash table **once** when a pair's witness count drops to `<= 0`, instead of calling `find(key)` followed by `erase(key)`.
   - Preserve exact backward-shift / tombstone invariants of `FlatHashMap` so subsequent lookups remain 100% valid.
3. **Fast-path `onCandidatePairRemoved` when `!pair->hasCollision` (`engine/src/physics/physicscontacts.cpp` or `physicsmanager.cpp`):**
   - Inspect `PhysicsManager::onCandidatePairRemoved(ColliderPair* pair)` in full.
   - Verify whether `!pair->getCollision()` (`!pair->hasCollision`) guarantees `!pair->isInSolver()`, no active contact, no wake needed, and no collision exit event needed (check every invariant with Debug `assert`s!).
   - If so, return immediately when `!pair->getCollision()` without dereferencing `objectA`, `objectB`, or their `Rigidbody` pointers!
4. **Software prefetch in `mergePairWitnessDeltas` (`engine/src/physics/broadphase/grid.cpp`):**
   - Prefetch the hash bucket of `mergedPairDeltas[i + PREFETCH_DIST]` (e.g., `PREFETCH_DIST = 4` or `8`, using a small read-only `prefetch(key)` helper on `FlatHashMap` guarded with `#if defined(__GNUC__) || defined(__clang__) __builtin_prefetch(...)`) before processing delta `i`. Keep it safe when the map is empty (`capacity == 0`).
5. Do **not** touch `GridCell`, `AABB`, `GridProxySoA`, or `ShardedCellMap`.

## Verification

1. **Correctness:** Build Debug and Release (`PLATFORMATOR_ENABLE_BENCHMARKS=ON`, `PHASE_TIMINGS=OFF` and `ON`). Run all physics tests (`ctest -L '^physics$'`), including `platformator_grid_pairs_test`, `platformator_collider_pair_cleanup_test`, `platformator_physics_bookkeeping_test`, `platformator_physics_narrow_phase_test`, `platformator_benchmark_contract_test`, and `platformator_benchmark_broad_phase`.
2. **Dedicated regression tests (`tests.patch`):**
   - Unit test the new `FlatHashMap` single-probe erase helper under heavy hash collisions and backward-shift chains (inserting colliding keys, erasing middle/head/tail of probe chains, verifying all remaining keys remain findable and erased keys return `nullptr`, plus empty-map `prefetch` safety).
   - Verify `onCandidatePairRemoved` both when `!hasCollision` (zero contacts) and when `hasCollision` is true (active dynamic-dynamic and kinematic-dynamic contacts: verifying exit event, island/solver removal, and partner wake-up!).
3. **Negative-control mutations (disposable, report kills):**
   - Break backward-shift deletion in the new single-probe `FlatHashMap` erase helper (confirming the hash-collision test catches it).
   - Skip `onCandidatePairRemoved` unconditionally even when `hasCollision == true` (confirming contact exit / solver cleanup tests catch it).
4. **Layout & assembly report:** Report full `offsetof` table for `ColliderPair` before and after, `sizeof(ColliderPair)`, and Release disassembly confirming single hash probe in `mergePairWitnessDeltas` and early return in `onCandidatePairRemoved`. State explicitly that cloud runs establish correctness only; local timing follows review.

## Delivery

Return `report.md`, `implementation.patch`, and `tests.patch` to `Platformator-Sync/from_gemini/p5d-reduce-tier-a/`. Verify both patches apply cleanly in order (`git apply --check --whitespace=error`) against a fresh checkout of `6fab3704`. No commits or pushes.
