# Measure solver sub-phases inside collision resolution

```yaml
task_id: p10-solver-profile
branch: branch-for-testing-new-approach
base_commit: 3ee3b126c5ccd6cbdf7485172d35ad71d87a9ef5
skills: [platformator-handoff, perf-prototype-protocol]
deliverables: [report.md, implementation.patch, tests.patch]
```

Read the [project notes](../context/project.md), [current research](../context/current-research.md) and [profile](../../physics/README.md#post-p4b-4e-profile) at the published brief revision. Save these instructions outside the disposable clone before switching to the pinned commit. No prerequisite patches. Local P5a-S timing and the independent P5b-2 queue-diagnostics task are underway separately.

## Question

On the post-P4b-4e diagnostic profile, `many_pyramids` (22,000 dynamic bodies, 20 static floors, 47,377–49,578 active contacts) spends **7.638 ms (77.67%)** of each 9.834 ms step inside `scope.resolve_collisions` (`PhysicsManager::solveDynamics` and `resolveKinematicPairs`), compared with roughly 2.9 ms for Box2D on the same machine. Determine how that time splits across island/participation setup, serial solver-body mapping and job extraction, batch preparation (AVX2 lane packing and scalar constraint setup), each substep pass (velocity integration, warm start, bias solve, position integration, velocity relaxation), restitution, and impulse store plus velocity writeback. Leave all optimization decisions open until local diagnostic numbers are collected.

## Scope

Prepare a diagnostic-only patch to [physicssolver.cpp](../../../engine/src/physics/physicssolver.cpp), [physicssolver_colored.cpp](../../../engine/src/physics/physicssolver_colored.cpp) and the existing benchmark recorder in `engine/src/benchmark/benchmark.{h,cpp}`. Preserve the outer `resolve_collisions` scope (`PLATFORMATOR_BENCH_PHASE(ResolveCollisions)`), schema 7, the 16 standard counters and all existing `grid_diagnostics` keys.

Add nonoverlapping caller-thread child timers (in nanoseconds, aggregated across the step and across all substeps, active only when `PLATFORMATOR_BENCHMARK_PHASE_TIMINGS` is enabled) covering:

1. `solver_kinematic_ns`: `resolveKinematicPairs()` work when `kinematicSolverPairs` is non-empty.
2. `solver_islands_ns`: `reconcileBodyParticipationChanges()`, `splitDirtyIslands()`, `wakeIslandEndpoints()` and the second `reconcileBodyParticipationChanges()` in `solveDynamics()`.
3. `solver_map_ns`: `buf.reset(...)` and the serial bucket scan extracting `SolverContactPair` jobs and calling `mapSolverBody(...)`.
4. `solver_prepare_ns`: `prepareSolverBatch(...)` across active color batches (including dispatch and join).
5. `solver_integrate_vel_ns`: `integrateSolverVelocities(...)` summed across substeps.
6. `solver_warm_start_ns`: warm-start `pass(...)` summed across substeps.
7. `solver_bias_ns`: `solve(withBias)` summed across substeps.
8. `solver_integrate_pos_ns`: `integrateSolverPositions(...)` summed across substeps.
9. `solver_relax_ns`: `solve(withoutBias)` summed across substeps.
10. `solver_restitution_ns`: optional restitution `pass(...)` when `restitution` is true.
11. `solver_writeback_ns`: `storeWideImpulses` / `storeConstraintImpulses` across batches plus the serial `awakeDynamicBodies` velocity writeback loop.

Add exact per-step structural counters (aggregated per step under the same `PLATFORMATOR_BENCHMARK_PHASE_TIMINGS` guard):

- `solver_mapped_bodies` (`buf.states.size() - 1` when `count > 0`)
- `solver_active_colors` (`count`, excluding empty buckets)
- `solver_color_passes` (total non-empty color-bucket invocations across warm-start, bias, relax and restitution passes — measures TBB dispatch/barrier volume)
- `solver_wide_blocks` (sum of `batch.wide.size()` across active colors)
- `solver_scalar_constraints` (sum of `batch.scalar.size()` across active colors)
- `solver_overflow_contacts` (`batches[ConstraintGraph::OVERFLOW_COLOR].jobs.size()`)
- `solver_restitution_batches` (number of active color batches with `batch.restitution == true`)

Time only whole outer calls on the caller thread (including TBB dispatch and join). Never place timers or counter writes inside TBB worker loops or per-constraint inner loops. Keep solver math, coloring, AVX2 kernels, memory layouts, scheduling and timer-off code untouched. No new public API, no timer-off fields and no changes to `grid.cpp`.

## Verification

1. Update [benchmark_contract_test.cpp](../../../engine/tests/benchmark_contract_test.cpp) to verify:
   - Absence of the new diagnostic keys when `PLATFORMATOR_BENCHMARK_PHASE_TIMINGS` is off.
   - Presence, chronological lengths and deterministic counts when phase timings are on, exercising both a contact-free step (all solver counts zero) and a multi-contact dynamic stack (nonzero mapped bodies, active colors, wide or scalar constraints and bounded child-timer sums vs. `resolve_collisions` allowing for timer rounding).
   - Avoid fragile positive-duration or speedup assertions.
2. Build Release with `PLATFORMATOR_BENCHMARK_PHASE_TIMINGS` both `OFF` and `ON`. Run `platformator_benchmark_contract_test`, `platformator_benchmark_broad_phase` and `platformator_benchmark_sweep_test`, plus Debug physics solver/bookkeeping/regression tests (`platformator_regression_tests`, `platformator_physics_bookkeeping_test`, `platformator_physics_support_test`, `platformator_contact_events_test`).
3. Inspect optimized Release timer-off objects (`physicssolver.cpp.o` and `physicssolver_colored.cpp.o`) against clean `3ee3b126` to verify zero instrumentation residue when phase timings are off. Report any codegen differences and any unavailable checks.

## Delivery

Use `platformator-handoff` to return raw files to `Platformator-Sync/from_gemini/p10-solver-profile/`. Include tested revision, toolchain, commands, changed files, exact key names and units, test outcomes, timer-off object comparison and remaining attribution limits (such as per-color vs. overflow split inside `pass()`) in `report.md`. Keep `implementation.patch` and `tests.patch` separate, verify both in order on a fresh copy of `3ee3b126` with `git apply --check --whitespace=error` and confirm exact match with tested files. No builds, binaries, timing campaigns, commits or pushes.
