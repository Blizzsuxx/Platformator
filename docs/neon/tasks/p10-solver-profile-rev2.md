# P10 Rev2 — Solver Sub-Phase Attribution Profile on `ac551141`

```yaml
task_id: p10-solver-profile-rev2
branch: branch-for-testing-new-approach
base_commit: ac55114145b920d95a1a82c3ffff11441f91f40a
skills: [platformator-handoff, perf-prototype-protocol, mutation-test-pass]
deliverables: [report.md, implementation.patch, tests.patch]
```

Read `docs/neon/context/project.md`, `docs/neon/context/current-research.md`, and the original `docs/neon/tasks/p10-solver-profile.md` at the brief revision before checking out `base_commit` (`ac55114145b920d95a1a82c3ffff11441f91f40a`). Use an isolated clone. No commits or pushes.

## Goal and evidence

Our `p6-mg2-perspectives` strategic panel unanimously recommended unparking `P10` solver profiling next: 65k `clusters` already beat Box2D v3 (`5.377 ms` with `P5d-MC-fix2` vs. `5.978 ms`), whereas 22k `many_pyramids` takes **11.385 ms** (`3.94×` Box2D v3's `2.893 ms`), with `resolve_collisions` consuming **77.7% (~8.95 ms)**.

The earlier `p10-solver-profile` Drive handoff was incomplete (missing `report.md` and `tests.patch`) and predated `P5b-2`'s 8 new `grid_diagnostics` keys in `ac551141` (79 keys total). This task produces a complete, verified, diagnostic-only solver sub-phase instrumentation patch cleanly based on `ac551141`.

## Scope and constraints

Instrument `PhysicsManager::solveDynamics`, `resolveKinematicPairs`, and `solveConstraintIterations` (`engine/src/physics/physicssolver.cpp`, `physicssolver_colored.cpp`, `engine/src/benchmark/benchmark.{h,cpp}`) cleanly on `ac551141`, preserving **all 79 existing `grid_diagnostics` keys** (including `P5b-2`), schema version `7`, and all 16 standard counters:

1. **11 nonoverlapping caller-thread child timers (`uint64_t` ns/step, summed across calls in a step, emitted under `grid_diagnostics` ONLY when `PLATFORMATOR_BENCHMARK_PHASE_TIMINGS=ON`):**
   - `solver_kinematic_ns` (`resolveKinematicPairs`)
   - `solver_islands_ns` (reconcile + `splitDirtyIslands` + `wakeIslandEndpoints` + reconcile in `solveDynamics`)
   - `solver_map_ns` (`buf.reset` + bucket job packing / `mapSolverBody`)
   - `solver_prepare_ns` (`prepareSolverBatch` across all active colors)
   - `solver_integrate_vel_ns` (`integrateSolverVelocities` across substeps)
   - `solver_warm_start_ns` (`applyWarmStart` across substeps)
   - `solver_bias_ns` (`solve(withBias)` across substeps)
   - `solver_integrate_pos_ns` (`integrateSolverPositions` across substeps)
   - `solver_relax_ns` (`solve(withoutBias)` across substeps)
   - `solver_restitution_ns` (restitution pass when `restitution == true`)
   - `solver_writeback_ns` (`storeWideImpulses`/`storeConstraintImpulses` + awake body velocity publish)
2. **7 deterministic per-step counts (`uint64_t`, emitted under `grid_diagnostics` ONLY when `PLATFORMATOR_BENCHMARK_PHASE_TIMINGS=ON`):**
   - `solver_mapped_bodies` (`buf.states.size() - 1`)
   - `solver_active_colors` (active color bucket count)
   - `solver_color_passes` (total color batch dispatches across warm-start/bias/relax/restitution)
   - `solver_wide_blocks` (total AVX2 8-wide blocks prepared)
   - `solver_scalar_constraints` (total scalar constraints prepared)
   - `solver_overflow_contacts` (contacts in `OVERFLOW_COLOR`)
   - `solver_restitution_batches` (color batches with `batch.restitution == true`)
   - Total `grid_diagnostics` keys: `79 + 18 = 97` (strictly absent when `PHASE_TIMINGS=OFF`!).
3. **Zero timer-off codegen residue:**
   - Guard all counter accumulation variables and `PLATFORMATOR_GRID_DIAG_*` calls with `#if PLATFORMATOR_ENABLE_BENCHMARKS && PLATFORMATOR_BENCHMARK_PHASE_TIMINGS`.
   - Prove byte-for-byte identity (`cmp -s` + `sha256sum`) of Release `physicssolver.cpp.o` and `physicssolver_colored.cpp.o` with `PLATFORMATOR_BENCHMARK_PHASE_TIMINGS=OFF` against clean `ac551141`!
   - Do **not** put timers inside worker threads or per-constraint loops; caller-thread scopes only. Do **not** alter solver math, scheduling, ordering, or struct layouts.

## Verification

1. **Timer-off object parity:** Compile `physicssolver.cpp.o` and `physicssolver_colored.cpp.o` in Release (`BENCHMARKS=ON`, `PHASE_TIMINGS=OFF`) before and after `implementation.patch`, confirming exact `sha256sum` / `cmp -s` match.
2. **Dedicated contract tests (`tests.patch` -> `engine/tests/benchmark_contract_test.cpp` and `engine/benchmarks/tests/check_broad_phase.py`):**
   - Update `expectedKeys` (`79 -> 97`) and `check_broad_phase.py` (`GRID_DIAG_TIMES` / `GRID_DIAG_COUNTS`).
   - Verify `grid_diagnostics` is completely absent when `PHASE_TIMINGS=OFF`.
   - Verify ring-buffer wrap preserves chronological order for all 18 new solver keys.
   - Verify per-step invariants on:
     1. Contact-free step: all `solver_map_ns..solver_writeback_ns` and all 7 solver counts equal `0`.
     2. Contact-rich stacked-box step (exercising dynamic contacts + restitution): `sum(all 11 solver_*_ns) <= scopes_ns["resolve_collisions"] + 64`, `solver_mapped_bodies > 0`, `solver_active_colors > 0`, `solver_color_passes > 0`, `solver_wide_blocks * 8 + solver_scalar_constraints == mapped constraint count`, `solver_restitution_batches > 0` when restitution > 0 (and `0` when restitution == 0), and kinematic contact step exercises `solver_kinematic_ns`.
3. **Negative-control mutations (disposable, report kills):**
   - Double-count `solver_warm_start_ns` or nest `solver_bias_ns` outside `ResolveCollisions` so `sum(solver_*_ns)` exceeds `resolve_collisions` (confirming the contract test catches it).
   - Omit updating `solver_active_colors` or `solver_mapped_bodies` (confirming the contact-rich test catches it).
4. **Build & Test Matrix:** Run Release (`PHASE_TIMINGS=OFF` and `ON`) and Debug (`PHASE_TIMINGS=ON`) across `platformator_benchmark_contract_test`, `platformator_benchmark_sweep_test`, `platformator_benchmark_broad_phase`, and `ctest -L '^physics$'`. Cloud runs establish correctness and timer-off parity only; local `many_pyramids` attribution capture follows review.

## Delivery

Return `report.md`, `implementation.patch`, and `tests.patch` to `Platformator-Sync/from_gemini/p10-solver-profile-rev2/`. Verify both patches apply cleanly in order (`git apply --check --whitespace=error`) against a fresh checkout of `ac55114145b920d95a1a82c3ffff11441f91f40a`. No commits or pushes.
