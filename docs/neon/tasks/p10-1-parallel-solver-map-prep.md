# P10-1 — Parallel Solver Map, Within-Color Parallel Prepare & Parallel Writeback

```yaml
task_id: p10-1-parallel-solver-map-prep
branch: branch-for-testing-new-approach
base_commit: latest_published_with_p10
skills: [platformator-handoff, perf-prototype-protocol, mutation-test-pass]
deliverables: [report.md, implementation.patch, tests.patch]
```

Pull the latest revision on `branch-for-testing-new-approach` (which includes `P5d-SG+fixes` and `P10` solver sub-phase instrumentation — record the exact tested commit SHA in `report.md`) and read `docs/neon/context/project.md` and `docs/neon/context/current-research.md`. Use an isolated clone. No commits or pushes.

## Evidence & Motivation

Local `P10` hardware attribution (`build/physics-reports/P10-profile/report.md`, `many_pyramids`, 22,000 bodies, 6 workers, `11.848 ms` complete step, `9.540 ms` `resolve_collisions`, `0.02%` residual) revealed that **84.2% of the solver (`8.036 ms` / 67.8% of the entire step)** is spent in setup/teardown rather than constraint iterations (`1.463 ms` total):

- **`solver_map_ns`: `5.703 ms` (`59.78%` of solver / `48.14%` of entire step!)** — 100% single-threaded serial loop over all ~52,612 `ColliderPair*` pointers across 9 active colors (`extractSolverContactPair` + lazy `mapSolverBody`).
- **`solver_prepare_ns`: `1.929 ms` (`20.22%` of solver)** — `forEachBatch` parallelizes only by color bucket (`count = 9`), leaving Color 0 / Color 1 (~50%+ of contacts) serialized on 1–2 cores while other cores go idle.
- **`solver_writeback_ns`: `0.404 ms` (`4.23%` of solver)** — `forEachBatch` wide-impulse writeback suffers the same Color 0 imbalance, followed by a 100% serial 22,000-body velocity writeback loop.

## Scope & Design Requirements

Optimize `solver_map_ns`, `solver_prepare_ns`, and `solver_writeback_ns` inside `engine/src/physics/physicssolver_colored.cpp`, `engine/src/physics/physicssolvertypes.h`, and `engine/src/physics/physicssolver.cpp` (and `physicsmanager.h` if helper declarations are needed) **without changing solver math, constraint ordering semantics, public API/ABI, or schema version (`7`, 97 `grid_diagnostics` keys)**:

1. **Parallel `solver_map_ns` (direct active-slot mapping + flat parallel pair extraction):**
   - Retain the existing serial lazy-map path when `!allowParallel` (`graph.contactCount < 256 || !hasParallelPhysicsWorkers()`) OR when the active body list is very sparse relative to contacts (e.g., `totalActiveBodies > 4 * graph.contactCount`, avoiding O(N) body scans when 65k bodies have only a few hundred contacts).
   - On the parallel path (`allowParallel && totalActiveBodies <= 4 * graph.contactCount`):
     - Build compact prefix offsets over non-empty `graph.buckets[c]` (`bucketOffsets`, `totalPairs`) and pre-size each active `batches[c].jobs` to `pairs.size()` (after `batch.clear()`).
     - Prepare scratch buffers: `participating` (`std::vector<uint8_t>` of size `totalActiveBodies`, zeroed — reuse on `PhysicsScratch` to avoid per-step heap alloc!), `buf.localIndices` (`totalActiveBodies`), `buf.states` (`totalActiveBodies + 1`), `buf.forces` (`totalActiveBodies + 1`), and `buf.prep` (`totalActiveBodies + 1` when `WithCache`), with slot `0` initialized as the static sentinel (`STATIC_SOLVER_BODY_SLOT`).
     - **Step 1a — Flat parallel pair extraction (`tbb::parallel_for` over `tbb::blocked_range<size_t>(0, totalPairs)`):** Resolve `(bucketIdx, localIdx)` via `std::upper_bound` **once per range** and advance linearly. For each pair, call `extractSolverContactPair(pair, contact)`:
       - If valid: compute direct slot indices (`0` if static/sleeping, `1 + rb->activeBodyIndex` if awake dynamic, `1 + awakeDynamicBodies.size() + rb->activeBodyIndex` if moving kinematic), write `batch.jobs[localIdx]`, and mark `std::atomic_ref<uint8_t>(participating[slot - 1]).store(1u, std::memory_order_relaxed)` for each non-zero slot.
       - If invalid: set `batch.jobs[localIdx].collision = nullptr` and mark bucket `anyInvalid = true` (per-bucket relaxed flag).
     - Compact any bucket with `anyInvalid` serially (zero work when `!anyInvalid`), then populate `colors[0..count-1]` of non-empty batches.
     - **Step 1b — Flat parallel body-buffer population (`tbb::parallel_for` / `parallelOrSerialRange` over `0..totalActiveBodies`):**
       - If `participating[i] != 0`: write `buf.localIndices[i] = static_cast<uint32_t>(i + 1)`, populate `buf.states[i + 1]`, `buf.forces[i + 1]`, and (if `WithCache`) `buf.prep[i + 1]` from `awakeDynamicBodies[i]` (or `movingKinematicBodies[i - awakeDynamicCount]`), and count per-chunk mapped bodies.
       - Else (`participating[i] == 0`): write `buf.localIndices[i] = UNMAPPED_SOLVER_BODY`, and zero-initialize `buf.states[i + 1] = SolverBodyState{}` and `buf.forces[i + 1] = SolverBodyForce{}` so `integrateSolverVelocities`/`integrateSolverPositions` remain safe and branch-free while `buf.stateFor(i)` still returns `nullptr` for unmapped bodies!
     - **Diagnostic parity:** Track exact `mappedBodyCount` (sum of `participating[i]`) and report `PLATFORMATOR_GRID_DIAG_ADD(SolverMappedBodies, mappedBodyCount)` so `solver_mapped_bodies` matches the serial path even when some awake bodies have 0 contacts!

2. **Within-color parallel `solver_prepare_ns`:**
   - Break the Color 0 / Color 1 single-thread bottleneck in `prepareSolverBatch`:
     - Keep `ConstraintGraph::OVERFLOW_COLOR` strictly serial (`BatchMode::Scalar`, preserving exact constraint order).
     - For parallel wide-eligible colors (`allowParallel && mode == BatchMode::AllowWide && batch.jobs.size() >= 256`), split `batch.jobs` across flat `(color, chunk)` tasks (e.g., target chunk size ~256–512 jobs so 6 workers saturate cleanly while keeping tail scalar splits minimal).
     - Each chunk packs into reusable per-task / per-chunk scratch buffers (`wide`, `cold`, `scalar`, `restitution`), then writes/copies into `batch.wide`, `batch.cold`, `batch.scalar` using deterministic chunk-order prefix sums (or parallel scatter into pre-resized `batch.wide`/`batch.cold` once chunk counts are summed!).
     - Preserve exact contact math: because all contacts within a single color bucket touch strictly disjoint bodies, deterministic chunk ordering preserves deterministic 1-worker / 6-worker physics behavior.
     - Avoid per-step heap allocations by keeping reusable chunk scratch vectors inside `PhysicsScratch`.

3. **Parallel `solver_writeback_ns`:**
   - Replace the 1-thread-per-color `forEachBatch` wide-impulse writeback with flat parallel dispatch over `(color, wideRange)` chunks (and scalar writeback).
   - Parallelize the awake dynamic body velocity writeback loop (`0..awakeDynamicBodies.size()`) with `parallelOrSerialRange(0, awakeDynamicBodies.size(), 512, 256, allowParallel, ...)`.

4. **Strict invariants & zero timer-off bloat:**
   - Keep `PHASE_TIMINGS=OFF` free of diagnostic branches/counters (verify via `objdump` / clean guards).
   - Keep all 97 `grid_diagnostics` keys intact, including `sum(11 solver_*_ns) <= resolve_collisions + 64`.
   - Zero data races under C++20 memory model (`std::atomic_ref<uint8_t>` for `participating` and `anyInvalid` flags; disjoint output indices everywhere else).

## Verification

1. **Build & Test Matrix:**
   - Debug (`PHASE_TIMINGS=ON`) and Release (`PHASE_TIMINGS=OFF` and `ON`): all 13 `ctest -L '^physics$'`, `platformator_benchmark_contract_test`, `platformator_benchmark_sweep_test`, and `platformator_benchmark_broad_phase`.
2. **Dedicated regression tests (`tests.patch` -> `engine/tests/`):**
   - **Partial-participation test:** >= 512 awake dynamic bodies where ~300 have active contacts (triggering the parallel map path) and ~200 are free-falling with 0 contacts. Assert `solver_mapped_bodies` equals the exact participating count (not `totalActiveBodies`), free bodies integrate gravity identically to 1-worker execution, and contact bodies match 1-worker vs 6-worker.
   - **Mixed dynamic + moving kinematic + static contacts (`>= 512` contacts):** Exercises all 3 direct slot classes (`0`, dynamic, moving kinematic) under 1 and 6 workers and asserts exact parity.
   - **Invalid/empty-contact entry compaction test:** Exercises the `anyInvalid` compaction path inside a parallel bucket (or verifies exact parity when pairs become invalid before solve).
   - **Large single-color stack (`>= 1024` contacts in Color 0) + `many_pyramids` short parity check:** Asserts 1-worker vs 6-worker and baseline vs patched `many_pyramids` counter/invariant parity (report exact max position/velocity diff if any wide-vs-scalar tail rounding exists!).
3. **Negative-control mutations (disposable, report kills):**
   - **M1:** Report `buf.states.size() - 1` instead of `mappedBodyCount` for `SolverMappedBodies` (confirm partial-participation test kills it).
   - **M2:** Omit `buf.localIndices[i] = UNMAPPED_SOLVER_BODY` for unmapped bodies (confirm partial-participation free-body test kills it).
   - **M3:** Drop the `movingKinematic` offset `awakeDynamicBodies.size()` in direct slot computation (confirm mixed dynamic+kinematic test kills it).
4. **Report:** Include tested base commit SHA, struct layout/scratch footprint summary, cloud `PHASE_TIMINGS=ON` sanity breakdown on `many_pyramids` (explicitly noting cloud numbers are sanity-only and local hardware timing follows review), `many_pyramids` parity comparison, test matrix, and mutation kills.

## Delivery

Return `report.md`, `implementation.patch`, and `tests.patch` to `Platformator-Sync/from_gemini/p10-1-parallel-solver-map-prep/`. Verify both patches apply cleanly in order (`git apply --check --whitespace=error`) against a fresh checkout of the tested base commit. No commits or pushes.
