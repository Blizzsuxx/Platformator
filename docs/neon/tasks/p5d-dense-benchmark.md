# P5d-Dense-Bench — Add `broad_phase_dense` (`>32` Members/Cell `Dense`-Tier Benchmark)

```yaml
task_id: p5d-dense-benchmark
branch: branch-for-testing-new-approach
base_commit: b03c9b82
skills: [platformator-handoff, perf-prototype-protocol, mutation-test-pass]
deliverables: [report.md, implementation.patch, tests.patch]
```

Read `docs/neon/context/project.md` and `docs/neon/context/current-research.md` at the brief revision before checking out `base_commit` (`b03c9b82`, which includes `P5d-MC-fix2` `MediumCell` 5–32 and `P5d-RA`). Use an isolated clone. No commits or pushes.

## Motivation

With `P5d-MC-fix2` (`MediumCell` covering `5..32` members/cell) integrated:
- `broad_phase_dynamic` and `broad_phase_churn` peak at **4 members/cell** (`100% Small`).
- `broad_phase_clusters` peaks at **28 members/cell** (`MediumCell`, **0 `Dense` cells**).

As a result, the **`Dense` cell tier (`AABB` / `SegmentedIntervalList`, `>32` members/cell)** currently has **no dedicated benchmark coverage**, leaving `Dense`-tier optimizations (such as `P5d-1DSAP`, removing `intervalListY`) unmeasured on real dense workloads.

## Scope and Design Requirements

Add a new dynamic broad-phase benchmark workload named **`broad_phase_dense`** across the shared generator, Platformator runner, Box2D 3.2.0 runner, and contract/oracle tests — **without altering any existing workload's layout, motion, counters, or schema version (keep schema version `7`)**.

1. **Shared generator (`engine/src/benchmark/broadphaseworkload.h`):**
   - Add `inline constexpr std::string_view dense = "broad_phase_dense";` and include it in `matches(...)`.
   - Extend `broad_workload::Body` with `float dy = 0.0f;` (default-initialized to `0.0f` so all 5 existing workloads stay 100% bit-identical!).
   - Design `broad_phase_dense` at arbitrary `n` (tested at small contract sizes like `n = 128` / `n = 512` up to `n = 65,536`):
     - Group bodies into dense tiles of **64 circles per tile** (e.g., an `8 × 8` staggered lattice inside each tile, scaled so adjacent circles remain strictly separated with **`active_contacts == 0`** across all steps while packing **≥ 48–64 members inside each automatically sized `GridCell`**, ensuring steady-state **`StorageMode::Dense` (`>32` members/cell)** occupancy!).
     - Remember how `Grid::initialCellSize()` works (`engine/src/physics/broadphase/grid.cpp`): it computes `max(13, ceil(medianExtent * 7.1))`! Verify empirically on `b03c9b82` that the chosen circle diameter and tile pitch produce automatic cell sizes where **the majority of occupied cells (and ≥ 90% of memberships at 65,536 bodies) live in `StorageMode::Dense` (`>32` members/cell)**, with **zero physical contacts (`active_contacts == 0`)** throughout warmup and measurement!
     - Give bodies **bounded periodic 2D motion (`dx` AND `dy`)** — e.g., opposing horizontal speeds across rows AND gentle vertical oscillation/phase shifts across columns — so `broad_phase_dense` genuinely exercises **both X-axis and Y-axis interval repair**, dense candidate overlap changes, and periodic fat-bound refreshes (not just X-only drift!).
2. **Runners (`engine/src/benchmark/benchmark_scenarios.cpp`, `engine/src/benchmark/benchmark_runner.cpp`, `engine/benchmarks/box2d/bench_box2d.cpp`, `engine/benchmarks/README.md`):**
   - Apply both `body.dx` and `body.dy` when setting per-step velocities in Platformator (`benchmark_scenarios.cpp`) and Box2D (`bench_box2d.cpp`) for dynamic broad-phase workloads (`dy == 0` for the 5 existing workloads).
   - Register `broad_phase_dense` in `benchmark_runner.cpp` usage/dispatch and `bench_box2d.cpp` (if scenario names are listed/validated there), and document it briefly in `engine/benchmarks/README.md`.
   - Keep all existing workloads (`broad_phase_dynamic`, `broad_phase_clusters`, `broad_phase_clusters_mixed`, `broad_phase_sizes`, `broad_phase_churn`) **100% bit-identical**!
3. **Tests (`tests.patch` -> `engine/tests/grid_pairs_test.cpp`, `engine/tests/benchmark_contract_test.cpp`, `engine/benchmarks/tests/check_broad_phase.py`):**
   - In `engine/tests/grid_pairs_test.cpp`: add a dynamic oracle test running `broad_phase_dense` (`n = 128` or `256`, 1 and 6 workers) asserting exact candidate-pair / witness parity with brute force, **`active_contacts == 0`**, and confirming **actual `Dense` cell (`>32` members) promotion** occurs!
   - In `engine/tests/benchmark_contract_test.cpp` and `engine/benchmarks/tests/check_broad_phase.py`: add `broad_phase_dense` contract verification (confirming `active_contacts == 0`, `candidate_pairs > 0`, and under `PHASE_TIMINGS=ON` that `cells_already_dense > 0` / `cells_promoted > 0`, proving `Dense` tier is actively exercised!).

## Verification

1. **Zero drift on existing scenarios:** Capture a short run (e.g., `n = 1024`, 32 warmup + 32 measured steps) of `broad_phase_dynamic`, `broad_phase_clusters`, and `broad_phase_churn` before vs. after `implementation.patch` and confirm **exact counter and boundary-state parity**.
2. **Dense-tier verification on `broad_phase_dense`:** Run `broad_phase_dense` at both small (`n = 512`) and large (`n = 16,384` or `65,536`, short step count in cloud) with `PHASE_TIMINGS=ON` and report:
   - Automatic `cellSize`, mean/peak occupied cells, peak members/cell, `%` of dirty cells in `Dense` (`cells_already_dense`), mean `candidate_pairs`, and confirm **`active_contacts == 0`** on every step!
   - Verify both X and Y positions change across steps (non-zero `dx` and `dy`).
3. **Build & Test Matrix:**
   - Debug (`PHASE_TIMINGS=ON`) and Release (`PHASE_TIMINGS=OFF` and `ON`): all 13 `ctest -L '^physics$'`, `platformator_benchmark_contract_test`, `platformator_benchmark_sweep_test`, and `platformator_benchmark_broad_phase`.
   - If Box2D builds in the cloud environment, confirm `bench_box2d` builds cleanly and accepts `broad_phase_dense` with `contacts == 0`.
4. **Negative-control mutation (disposable, report kill):**
   - Temporarily inflate `broad_phase_dense` tile pitch so peak occupancy drops to `<= 32` (`MediumCell` only) and confirm the new `broad_phase_dense` test **kills** the mutation (fails because no `Dense` cell was exercised).

## Delivery

Return `report.md`, `implementation.patch`, and `tests.patch` to `Platformator-Sync/from_gemini/p5d-dense-benchmark/`. Verify both patches apply cleanly in order (`git apply --check --whitespace=error`) against a fresh checkout of `b03c9b82`. No commits or pushes.
