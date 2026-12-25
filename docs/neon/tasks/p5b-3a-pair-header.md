# P5b-3a — Compact 32-Byte-Aligned `ColliderPair` Header (`p5b-3a-pair-header`)

```yaml
task_id: p5b-3a-pair-header
branch: branch-for-testing-new-approach
base_commit: latest_published
skills: [platformator-handoff, perf-prototype-protocol, mutation-test-pass]
deliverables: [report.md, implementation.patch, tests.patch]
```

Pull the latest revision on `branch-for-testing-new-approach` (must include `P10-1-det`; record the exact tested commit SHA in `report.md`). Use an isolated clone. **Fast cloud build:** unpack `docs/neon/prebuilt/debian12-x86_64-gcc12-deps-release.tar.gz` into `/tmp/deps-release` and pass `-DPLATFORMATOR_DEPS_PREFIX=/tmp/deps-release` (do not run ASan/UBSan/TSan on the cloud VM). No commits or pushes.

## Goal and evidence

In our clean post-Stopping-Point-A profile (`build/physics-reports/post-SPA-profile/report.md`), `pair_queue_ns` (`collectNarrowPhasePairs` + `publishNarrowPhasePairs`) is the #1 cross-workload cost outside `reduce_ns` and solver map/prepare:
- `broad_phase_dense` ordinary: `1.673 ms` (`37.01%` of ordinary step; `94.6%` in collect, 0 appended pairs)
- `broad_phase_clusters` ordinary: `0.959 ms` (`22.77%` of ordinary step; `77.4%` in collect)
- `many_pyramids`: `0.842 ms` (`13.43%` of step; `80.2%` in collect)

Today, the fields read during `collectNarrowPhasePairs()` (`objectA`, `objectB`, `narrowPhaseQueueIndex`, `hasCollision`, `geometryChangedMask`) span offsets `0..52` of a 160-byte `ColliderPair` with `alignof == 8`. Because `160 % 64 == 32`, odd pooled slots start at offset `+32` within a 64-byte cache line, splitting the pair-queue header across **two physical cache lines**.

## Architecture & Scope (Candidate A Only — Keep Isolated!)

Modify `engine/src/physics/colliderpair.h` (and any constructor initializer order in `colliderpair.cpp` / `colliderpair.h`) so `ColliderPair` becomes `class alignas(32) ColliderPair` with the exact zero-growth layout below on 64-bit targets:

| Offset | Field | Bytes |
|---:|---|---:|
| 0 | `objectA` | 8 |
| 8 | `objectB` | 8 |
| 16 | `narrowPhaseQueueIndex` | 4 |
| 20 | `witnessCount` | 4 |
| 24 | `solverColor` | 1 |
| 25 | `hasCollision` | 1 |
| 26 | `isActiveContact` | 1 |
| 27 | `hasDynamicResponse` | 1 |
| 28 | `geometryChangedMask` | 1 |
| 29 | Padding | 3 |
| 32 | `cachedRbA` | 8 |
| 40 | `cachedRbB` | 8 |
| 48 | `islandId` | 4 |
| 52 | `kinematicSolverIndex` | 4 |
| 56 | `collisionStorage` | 80 |
| 136–159 | Existing adjacency, island, and solver-color bookkeeping | 24 |

**Hard requirements:**
- `static_assert(sizeof(ColliderPair) == 160);`
- `static_assert(alignof(ColliderPair) == 32);`
- Compile-time `offsetof` / layout assertions (in `ColliderPair` or `GridUnwindTestAccess` / friend helper) proving:
  - Every pair-queue field (`objectA`, `objectB`, `narrowPhaseQueueIndex`, `witnessCount`, `solverColor`, `hasCollision`, `isActiveContact`, `hasDynamicResponse`, `geometryChangedMask`) resides strictly within bytes `[0, 32)` (single physical 64-byte cache line for every 32-byte-aligned slot!).
  - `collisionStorage` stays at offset `56` (no growth, no extra padding).
- Verify `ChunkedSlotPool<ColliderPair, ...>` (`engine/src/core/slotpool.h`) preserves 32-byte alignment for every allocated pooled `ColliderPair*` (including across multiple chunks and recycled slots!).
- **Keep strictly isolated:** Do **NOT** change `Collider::adjacentPairs`, collection algorithm, `pairQueueChunks`, publication, or narrow phase in this variant (`P5b-3b` and `P5b-3c` are separate experiments for clean attribution!).
- Zero public API change, zero `Collider` size growth (`sizeof(Collider) == 216`), zero behavioral change.

## Verification & Regression Tests (`tests.patch`)

Add focused tests (registered in `engine/tests/grid_pairs_test.cpp` `main()` table so `--filter P5b3a` works, or in a dedicated physics test):
1. **Pooled alignment & layout verification:** Allocate > 1,000 `ColliderPair` objects across multiple `ChunkedSlotPool` chunks (plus destroy/recycle cycles) and assert `(reinterpret_cast<uintptr_t>(pair) & 31u) == 0` for every pair, and that all pair-queue header bytes `[0, 32)` lie inside the same 64-byte physical cache line (`(addr >> 6) == ((addr + 31) >> 6)`).
2. **Pair-queue invariant regression (Astra Q1/Q2/Q3/Q5):**
   - Multi-worker (`1` vs `N` workers) `>= 2,048` movers with shared dynamic endpoints, cross-chunk pairs, nonempty existing pending prefix, deferred geometry, filter-only peers, and already-queued existing contacts receiving second-endpoint geometry edits -> exact raw `pendingNarrowPhasePairs` order, exact `narrowPhaseQueueIndex`, exact `geometryChangedMask`, and exact callback/solver-color parity.
   - Zero-candidate threshold check (`1,023 / 1,024 / 1,025` immediate entries, zero candidates, zero appended pairs).
3. **Disposable negative controls (verify killed, then revert before generating patches):**
   - **NC1:** Temporarily drop `alignas(32)` -> verify the pooled alignment/single-cache-line test catches misaligned slots!
   - **NC2:** Temporarily skip `geometryChangedMask` update for already-queued contacts -> verify Q3 catches it!
4. **Cloud build & test checks** (using `/tmp/deps-release` unpacked from `docs/neon/prebuilt/debian12-x86_64-gcc12-deps-release.tar.gz`):
   - Debug `ctest -L '^physics$'` (14/14 pass, including `platformator_grid_unwind_test`).
   - Release `PHASE_TIMINGS=OFF` and `ON` benchmark contract tests (`3/3` pass each).
   - Report exact `sizeof`, `alignof`, and field offsets of `ColliderPair` on GCC 12.2, plus `git apply --check --whitespace=error` for `implementation.patch` and `tests.patch` on a fresh detached checkout.

*(Note for local timing later: because `cachedRbA/B` shift to offsets `32..47`, local 6-core timer-off comparison will explicitly include `many_pyramids` alongside `broad_phase_dense`, `broad_phase_clusters`, and `broad_phase_dynamic` to verify `solver_map_ns` does not regress.)*

## Delivery

Return `report.md`, `implementation.patch`, and `tests.patch` to `Platformator-Sync/from_gemini/p5b-3a-pair-header/` via `platformator-handoff`. No commits or pushes.
