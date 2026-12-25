# P5d-SG-unwind-fix-rev2 — Interlock Hardening & Regression Evidence Fixes

```yaml
task_id: p5d-sg-unwind-fix-rev2
branch: branch-for-testing-new-approach
base_commit: latest_published
skills: [platformator-handoff, mutation-test-pass]
deliverables: [report.md, implementation.patch, tests.patch]
```

Pull the latest revision on `branch-for-testing-new-approach` (record the exact tested commit SHA in `report.md`) and read `docs/neon/context/project.md` and `docs/neon/context/current-research.md`. Use an isolated clone. No commits or pushes.

## Starting Base (Keep the v1 Implementation Architecture!)

Astra's independent read-only audit of `p5d-sg-unwind-fix` (v1) confirmed that the core grid transaction boundary (`Grid::abortFlush()`, retirement retention, Medium-cell transfer sweep, `pendingOpIndex` ordering, `FlatCellMap` push-before-erase, `KnownUniqueRangeGuard`, `anyFallback` original-order merge, `queueAddCollider` `ShapeOrRotation`, and `BUILD_TESTING=OFF` failpoint elimination) is sound.

Start directly from the preserved v1 patches published in Git:
1. Apply `docs/neon/inputs/p5d-sg-unwind-fix-impl.patch` (production changes) and `docs/neon/inputs/p5d-sg-unwind-fix-tests.patch` (failpoints + `grid_unwind_test.cpp` + `grid_pairs_test.cpp`) cleanly onto the latest published revision.
2. Apply the targeted fixes below, then export fresh standalone `implementation.patch` and `tests.patch` against the latest published base commit (so `implementation.patch` followed by `tests.patch` apply cleanly in order with `git apply --check --whitespace=error`).

## Required Fixes (Astra Audit Findings)

### 1. P1.1 — Close the Interactive Loop & Internal Commit-Entry Interlock Bypass (Blocker)
- In `engine/src/core/gamemanager.cpp` (`GameManager::loop()`, lines ~272–302) and `runSimulationStep()` / `commitMutationsAndSceneChanges()`:
  - `loop()` currently checks `assertIdleMainThread()` only on entry. If a `runWithOwnerService()` callback (or `afterSimulationStep` callback) performs an immediate mutation whose grid transaction fails (setting `phase = Phase::Failed`), catches the exception, and returns `true`, `loop()` continues into `runSimulationStep()`, whose `PhaseGuard` unconditionally overwrites `Phase::Failed` with `Phase::Simulation` — allowing `synchronizeTransformsAndBroadPhase()` to skip `applyImmediateChanges()` (queues were emptied by `abortFlush()`) and enter narrow phase with corrupt/partially written state (e.g., null entries in `pendingNarrowPhasePairs`).
  - **Fix:**
    1. Revalidate `phase != Phase::Failed` (and `!physicsManager->hasFailedTransaction()`) **after** `ownerService` and `afterSimulationStep` callbacks inside `loop()`, before any further simulation step, paused update, or rendering (throw `std::logic_error` via `assertCanMutate()` / `throwCannotMutate()`, or fail closed cleanly without entering simulation).
    2. Reject `Phase::Failed` entry at the start of `runSimulationStep()`, `commitMutationsAndSceneChanges()`, and `commitSceneTransition()` (including any previously queued scene request!) so `PhaseGuard` can never overwrite `Phase::Failed` with `Phase::Simulation` or `Phase::MutationCommit` on normal paths (only `clearObjects()` / teardown may perform recovery).
    3. Also guard `PhaseGuard` construction or check `phase == Phase::Failed` before constructing `PhaseGuard` on all non-recovery entry points.
- **P2 (`clearObjects()` thread check):** In `engine/src/core/gamemanagerscene.cpp`, check `std::this_thread::get_id() != mainThread` **before** reading `phase == Phase::Failed` to avoid an unsynchronized read of `phase` from non-main threads.
- **New regression (`U7c` / interactive loop catch-and-continue):** Exercise `runWithOwnerService()` catching an injected immediate grid failure and returning `true` to request continuation. Assert `loop()` throws `std::logic_error`, **zero** further simulation callbacks execute, and **zero** premature entity retirements occur until explicit `clearObjects()` recovery.

### 2. P1.2 — Fix U4 to Exercise Real Medium-Cell Demotion Transfer (`mc.count == 0`)
- In v1, U4 left 2 survivors in each Medium cell (`SMALL_CAPACITY == 4`, removing 4 of 6 members), so `GridCell::flushMediumOperations()` never hit `mc.count == 0` and never returned a `MediumCell*` through the transfer slot.
- **Fix U4 (`engine/tests/grid_unwind_test.cpp`):**
  - Populate Medium cells (5–32 members, e.g., 10 members), then **remove ALL members (`mc.count == 0`)** from the selected Medium cells in the same flush while leaving other dirty cells pending.
  - Assert that at least one transfer slot is **non-null** (confirming actual Medium-cell demotion transfer occurred!) when the failpoint throws, with subsequent cells still unprocessed.
  - Exercise both **serial** and **sharded** paths, asserting zero leaked `MediumCell`s (`activeMediumCellCount == 0`) after `abortFlush()` and clean recovery/reuse after `clearObjects()`.

### 3. P1.3 — Fix U7b to Prove Shared-Contact Solver Determinism Across Fast & Fallback Paths
- In v1, U7b placed fallback pair `A–B` and fast pair `C–D` 32 units apart (non-interacting), so solver coloring passed trivially.
- **Fix U7b (`engine/tests/grid_unwind_test.cpp`):**
  - Construct an interleaved **fast–fallback–fast** contact chain or star where a shared dynamic endpoint participates in multiple contacts spanning both isolated fast movers and parented/rotating fallback movers above the parallel threshold.
  - Assert explicitly that:
    1. A dynamic endpoint participates in contacts from both publication paths,
    2. At least **two distinct solver colors** are assigned (`>= 2` active colors / distinct `solverColor` values across the shared contacts),
    3. Raw `pendingNarrowPhasePairs` order, solver color assignments, and multi-step physical state (position, velocity, **and angular velocity**) match bit-for-bit between `workers=1` and `workers=6`.

### 4. P2 — Hardening Remaining Test & Evidence Gaps
- **U7a rollback verification:** Retain the rolled-back collider pointers and assert `!collider->getIsQueuedForSync()` (i.e. `gridQueueIndex == INVALID_INDEX`) after `KnownUniqueRangeGuard` rollback, AND include a fixture with a **nonempty preserved prefix** in `colliderChanges` verifying prefix entries remain queued and intact while only the reserved suffix is truncated and reset.
- **Expanded interlock coverage (`U1`/`U7a`):** Verify failed-state rejection and clean recovery across: failed idle commit, failed scene installation, failed scene preparation followed by failed cleanup, and rejected `requestScene()` / queued scene transitions while failed.
- **Dynamic worker detection (`grid_unwind_test.cpp` `main()`):** Do not hardcode 6 workers; query `tbb::this_task_arena::max_concurrency()` and explicitly report/skip parallel-only subcases if fewer workers are available.
- **NC1 (genuine premature-retirement kill):** Demonstrate a disposable NC1 mutation that specifically re-enables premature retirement destruction on the failed path (without simply breaking unrelated `simulateFrame()` interlock checks) and confirm the **retirement destruction counter** in U1 kills it!
- **NC5 (destroyed-cell replay):** Exceed the 128-cell per-shard recycle allowance in U5/NC5 so at least some reclaimed cells are genuinely **destroyed** (not merely recycled) before the throw, confirming NC5 catches replaying destroyed pointers (under Debug / ASan).
- **Correct CMake flag in `report.md`:** Use the real CMake option `-DPLATFORMATOR_BENCHMARK_PHASE_TIMINGS=OFF` and `-DPLATFORMATOR_BENCHMARK_PHASE_TIMINGS=ON` (not `PLATFORMATOR_ENABLE_PHASE_TIMINGS`) and verify Release `BUILD_TESTING=OFF` `PLATFORMATOR_BENCHMARK_PHASE_TIMINGS=OFF` codegen (`0` failpoint symbols, out-of-line `.cold` catch handler, no extra hot-path work).

## Verification Matrix

1. **Debug (`BUILD_TESTING=ON`, `PLATFORMATOR_BENCHMARK_PHASE_TIMINGS=ON`):** all 14 `ctest -L '^physics$'` (including `platformator_grid_unwind_test` U1–U7c).
2. **Release (`PLATFORMATOR_BENCHMARK_PHASE_TIMINGS=OFF` and `ON`):** `platformator_grid_unwind_test` + all 6 `ctest -L '^benchmark$'`.
3. **Release production codegen (`-DBUILD_TESTING=OFF -DPLATFORMATOR_BENCHMARK_PHASE_TIMINGS=OFF -DPLATFORMATOR_BUILD_BENCHMARKS=ON`):** confirm `0` failpoint symbols in `libplatformator.a` / `platformator_benchmark_runner` and out-of-line `.cold` catch handler in `grid.cpp.o`.
4. **ASan + UBSan:** `platformator_grid_pairs_test` and `platformator_grid_unwind_test` (all U1–U7c).
5. **TSan (`setarch "$(uname -m)" -R` if needed for ASLR):** `platformator_grid_unwind_test` (`exit=0`, zero races).
6. **Negative Controls (7/7 killed, all reverted cleanly):** report exact injected mutation and exact kill output for NC1–NC7 (with corrected NC1 retirement-counter kill and NC5 >128-cell destroyed-storage coverage).

## Delivery

Return `report.md`, `implementation.patch`, and `tests.patch` to `Platformator-Sync/from_gemini/p5d-sg-unwind-fix-rev2/`. Verify both patches apply cleanly in order (`git apply --check --whitespace=error`) against a fresh checkout of the tested base commit. No commits or pushes.
