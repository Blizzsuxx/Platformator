# P5d-Reduce-P — Parallel Pair-Delta Sort & Surviving-Pair Witness Reduction (`p5d-reduce-p`)

```yaml
task_id: p5d-reduce-p
branch: branch-for-testing-new-approach
base_commit: latest_published
skills: [platformator-handoff, perf-prototype-protocol, mutation-test-pass]
deliverables: [report.md, implementation.patch, tests.patch]
```

Pull the latest revision on `branch-for-testing-new-approach` (must include `p5d-sg-unwind-fix-rev2` and `P10-1-rev2`; record the exact tested commit SHA in `report.md`). Use an isolated clone. **Fast cloud build:** unpack `docs/neon/prebuilt/debian12-x86_64-gcc12-deps-release.tar.gz` into `/tmp/deps-release` and pass `-DPLATFORMATOR_DEPS_PREFIX=/tmp/deps-release` (do not run ASan/UBSan/TSan on the cloud VM). No commits or pushes.

## Goal and evidence

After `P5d-SG` and `P6-MG1-rev2`, serial `Grid::mergePairWitnessDeltas()` (`engine/src/physics/broadphase/grid.cpp:741–815`) is the single largest remaining broad-phase refresh bottleneck:
- **`broad_phase_dense` (65k, 33+ cells):** `reduce_ns = 12.892 ms` (**55.7%** of refresh step time!).
- **`broad_phase_clusters` (65k, Medium cells):** `reduce_ns = 2.387 ms` (**25.1%** of refresh: `apply = 1.510 ms`, `sort = 0.809 ms`, `gather = 0.067 ms`).
- Astra's raw-counter analysis showed **75% of cluster refresh steps have 0 candidate additions or removals** (`~92%` of nonzero witness groups only modify existing surviving pairs). Meanwhile `broad_phase_dense` has heavy candidate lifecycle churn (`>= 46,866` additions/removals per refresh), so separating read-only surviving-pair witness updates from candidate lifecycle mutations both unlocks parallelism immediately and cleanly attributes remaining lifecycle cost.

## Architecture & Design Requirements

Keep the existing serial path untouched below a configurable threshold (e.g. `deltas.size() < GRID_REDUCE_PARALLEL_THRESHOLD`, recommend testing `4096`, and require `tbb::this_task_arena::max_concurrency() > 1`) so zero-delta / small-delta steps (`broad_phase_dynamic`, `broad_phase_churn`, ordinary frames) pay **zero** parallel dispatch overhead!

When `deltas.size() >= GRID_REDUCE_PARALLEL_THRESHOLD` and multi-threaded:

1. **Gather:** Preserve existing `ReduceGatherNs` gather into `scratch.pairDeltas` (keep simple; check whether `deltas.reserve(total)` before inserting avoids reallocations!).
2. **Thresholded Parallel Sort (`ReduceSortNs`):**
   - Sort `deltas` using `tbb::parallel_sort(deltas.begin(), deltas.end())` with the **existing complete comparator** (`PairWitnessDelta::operator<`) so pair ordering is 100% identical to `std::sort`.
   - Confirm whether `PairWitnessDelta::operator<` is a strict weak ordering over `(colliderA, colliderB)` (and note that deltas for the same pair only sum integers, so relative order within equal `(colliderA, colliderB)` does not affect `sum`, while equal-pair grouping is contiguous and deterministic!).
3. **Parallel Group-Aligned Read-Only Lookup & Surviving-Pair Witness Update:**
   - Partition `[0, deltas.size())` into `chunkCount` balanced chunks (using existing balanced chunk helper / grain >= 512, capped to e.g. `32` chunks), then adjust each interior boundary `start` forward while `start < deltas.size() && deltas[start].colliderA == deltas[start - 1].colliderA && deltas[start].colliderB == deltas[start - 1].colliderB` so **no `(colliderA, colliderB)` pair ever spans two chunks**! (Skip empty chunks after boundary adjustment.)
   - Store reusable per-chunk `lifecycleDeltas` vectors inside `Grid::Scratch` (cleared at start of chunk and in `Grid::abortFlush()` / `Grid::clearAll()` — **zero steady-state heap allocations** and no false sharing via `alignas(64)` chunk scratch!).
   - Inside `tbb::parallel_for` over chunks (with **strictly read-only access** to `candidateCollisions`, `Collider::adjacentPairs`, and `pendingNarrowPhasePairs`):
     - Prefetch `PREFETCH_DIST = 8` ahead in `candidateCollisions`.
     - Group contiguous entries with identical `(colliderA, colliderB)` and sum their integer `delta`s (`sum`).
     - If `sum == 0`, skip (update thread-local diag counters only under `PHASE_TIMINGS`).
     - Probe `candidateCollisions.findSlot(first.colliderA, first.colliderB)` (read-only on the open-addressed table while no mutations occur!).
     - **Surviving existing pair fast path:** If found AND `found.pair->getWitnessCount() + sum > 0`:
       - Call `found.pair->addToWitnessCount(sum)` directly in place! (Disjoint `(colliderA, colliderB)` groups across chunks -> 100% data-race-free without atomics!)
     - **Deferred lifecycle path:** Otherwise — if `(!found && sum > 0)` (new candidate) OR `(found && found.pair->getWitnessCount() + sum <= 0)` (dying candidate):
       - Append `{first.colliderA, first.colliderB, sum}` to this chunk's local `lifecycleDeltas` vector!
       - *(If `!found && sum < 0`, preserve existing `applyPairWitnessDelta` no-op behavior!)*
4. **Deterministic Serial Lifecycle Drain:**
   - After the `tbb::parallel_for` barrier completes, iterate chunks `0..chunkCount-1` in ascending order and call `applyPairWitnessDelta(entry.colliderA, entry.colliderB, entry.delta)` for each entry in `chunk.lifecycleDeltas`!
   - Because chunks are sorted in ascending `(colliderA, colliderB)` order and each chunk preserves sorted order, every `registerCandidatePair`, `unregisterCandidatePair`, `candidateCollisions` insert/erase, `adjacentPairs` mutation, and `pendingNarrowPhasePairs` push/remove executes in the **100% exact same deterministic order** as the serial baseline!
5. **Preserve Unwind Safety (`p5d-sg-unwind-fix-rev2`):**
   - `mergePairWitnessDeltas()` executes inside `Grid::applyImmediateChanges()`'s outer `try { ... } catch (...) { abortFlush(); throw; }`.
   - Ensure `Grid::abortFlush()` and `Grid::clearAll()` clear the new `scratch.reduceChunks` / lifecycle buffers without allocating.
   - Verify no regression in `platformator_grid_unwind_test` (`U1`–`U7c`).
6. **Clean `PHASE_TIMINGS`-Only Sub-Attribution (Optional, Strictly Guarded):**
   - Under `#if PLATFORMATOR_ENABLE_BENCHMARKS && PLATFORMATOR_BENCHMARK_PHASE_TIMINGS`, keep all existing `DeltaRaw*`, `DeltaUniquePairs`, `DeltaGroups*`, `CandidatePairs*` counters bit-identical between 1 and N workers (aggregate per-chunk counters serially after the barrier — never mutate shared counters concurrently!).
   - Also split `ReduceApplyNs` into two optional child sub-timers (`ReduceExistingNs` for the parallel lookup/surviving-pair pass and `ReduceLifecycleNs` for the serial lifecycle drain) ONLY if cleanly wired with zero `PHASE_TIMINGS=OFF` symbols (update contract test if added, or keep `ReduceApplyNs` parent intact and record child timings cleanly).

## Verification & Mutation Testing (`tests.patch`)

Put new regression tests in a dedicated test executable or cleanly named entries in `engine/tests/grid_pairs_test.cpp` (registered in `main()`'s filter table so `--filter ReduceP` works!):
1. **1-worker vs. N-worker exact parity above `GRID_REDUCE_PARALLEL_THRESHOLD`:**
   - Pure surviving-pair witness updates (`>= 6000` deltas, 0 additions/removals).
   - Mixed surviving + additions + removals + net-zero cancelling deltas (`+1` and `-1` across cells for the same pair spanning chunk boundaries!).
   - Verify bit-exact `candidateCollisions` membership, `witnessCount` per pair, `adjacentPairs` order, `pendingNarrowPhasePairs` raw order, and `onCollisionEnter`/`Exit` callback order between 1 worker and multi-worker!
2. **Boundary-straddling pair stress:** Construct a deterministic delta stream where identical `(colliderA, colliderB)` pairs straddle every interior chunk boundary (e.g., 16+ identical deltas around `deltas.size() * k / chunkCount`), verifying no double-counting, no split lifecycle calls, and exact parity with serial.
3. **Disposable negative controls (verify killed, then revert before generating patches!):**
   - **NC1 (Boundary alignment bug):** Disable advancing chunk `start` across equal `(colliderA, colliderB)` pairs -> verify boundary-straddling test fails!
   - **NC2 (Out-of-order lifecycle drain):** Drain `reduceChunks` in reverse chunk order (`chunkCount - 1` down to `0`) -> verify raw `pendingNarrowPhasePairs` / `adjacentPairs` order parity test fails!
   - **NC3 (Unwind scratch cleanup):** Skip clearing `reduceChunks` in `abortFlush()` -> verify unwind check catches stale scratch!
4. **Cloud build & test checks** (using `/tmp/deps-release` unpacked from `docs/neon/prebuilt/debian12-x86_64-gcc12-deps-release.tar.gz`):
   - Debug `ctest -L '^physics$'` (14/14 pass, including `platformator_grid_unwind_test`).
   - Release `PHASE_TIMINGS=OFF` and `ON` benchmark contract tests (`3/3` pass each), and verify `nm -C` shows **0** new diagnostic/timer symbols in Release `PHASE_TIMINGS=OFF` `grid.cpp.o`.
   - Separate `implementation.patch` and `tests.patch`, verifying clean sequential `git apply --check --whitespace=error` on a fresh detached checkout of the base commit.

## Delivery

Return `report.md`, `implementation.patch`, and `tests.patch` to `Platformator-Sync/from_gemini/p5d-reduce-p/` via `platformator-handoff`. No commits or pushes.
