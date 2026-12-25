# P10-2a — Post-P10-1 Solver Map & Prepare Sub-Phase Attribution (`p10-2a-solver-diag`)

```yaml
task_id: p10-2a-solver-diag
branch: branch-for-testing-new-approach
base_commit: latest_published
skills: [platformator-handoff, perf-prototype-protocol]
deliverables: [report.md, implementation.patch, micro_diag.patch]
```

Pull the latest revision on `branch-for-testing-new-approach` (must include integrated `P10-1-rev2` + `review-swarm` fixes; record the exact tested commit SHA in `report.md`). Use an isolated clone. **Fast cloud build:** unpack `docs/neon/prebuilt/debian12-x86_64-gcc12-deps-release.tar.gz` into `/tmp/deps-release` and pass `-DPLATFORMATOR_DEPS_PREFIX=/tmp/deps-release` (do not run ASan/UBSan/TSan on the cloud VM). No commits or pushes.

## Goal and evidence

After `P10-1-rev2`, `many_pyramids` (22k bodies, 6 cores, 120 Hz) dropped from `9.78 → 5.33 ms` (−45.56%), with `solver_map_ns = 0.949 ms` and `solver_prepare_ns = 0.978 ms`. Before implementing Astra's `P10-2` dense solver contact descriptors (`SolverContactDescriptor` + graph-owned endpoint snapshots), Astra required mandatory **P10-2a diagnostic attribution** to establish how much of the remaining `1.93 ms` is genuinely endpoint validation/slot resolution vs. setup, compaction, gather, packing, and tail merge.

## Scope and requirements

### Deliverable 1 — `implementation.patch` (Clean `PHASE_TIMINGS`-only caller-thread sub-timers)
Add caller-thread wall-clock sub-timers nested inside existing `SolverMapNs` and `SolverPrepareNs` in `engine/src/physics/physicssolver_colored.cpp`, `engine/src/benchmark/benchmark.h`, and the benchmark recorder/schema files (`benchmark_runner.cpp`, `benchmark_contract_test.cpp`, `benchmark.cpp`, etc. — check all places where `SolverMapNs` / `SolverPrepareNs` are wired):

| Diagnostic key | Parent timer | Measured work |
|---|---|---|
| `solver_map_setup_ns` | `solver_map_ns` | Buffer sizing, `solverParticipating` clearing, `bucketOffsets` construction |
| `solver_map_extract_ns` | `solver_map_ns` | Parallel (or serial) contact extraction, slot lookup, job construction, and participation marking |
| `solver_map_compact_ns` | `solver_map_ns` | `bucketAnyInvalid` lockstep compaction and active-color publication |
| `solver_map_gather_ns` | `solver_map_ns` | Body `states`, `forces`, and `prep` cache population (Step 1b) |
| `solver_prepare_pack_ns` | `solver_prepare_ns` | Task/prefix-sum setup + parallel scalar/wide classification and packing (`runPrepareTask`) |
| `solver_prepare_merge_ns` | `solver_prepare_ns` | Split-color tail merging and final publication |

**Strict contracts for `implementation.patch`:**
- **Zero timer-off overhead:** Every new timer must compile completely out when `PLATFORMATOR_BENCHMARK_PHASE_TIMINGS=OFF` (verify via `nm -C` on Release `PHASE_TIMINGS=OFF` `physicssolver_colored.cpp.o` — zero new diagnostic/timer symbols, byte-identical `.text` vs. baseline or confirm zero diff in `physicssolver_colored.cpp.o`!).
- **Strict nesting:** On the calling thread, `solver_map_setup_ns + solver_map_extract_ns + solver_map_compact_ns + solver_map_gather_ns <= solver_map_ns` (tiny residual) and `solver_prepare_pack_ns + solver_prepare_merge_ns <= solver_prepare_ns`. Never sum concurrent worker durations into caller-thread wall timers.
- **Keep contract tests & schema consistent:** Update `platformator_benchmark_contract_test` (and any Python reader/sweep tests if they assert exact `grid_diagnostics` key sets) so both `PHASE_TIMINGS=OFF` and `PHASE_TIMINGS=ON` pass `3/3` benchmark tests cleanly.
- **Zero physics/behavioral changes.**

### Deliverable 2 — `micro_diag.patch` (Separate diagnostic-only extraction micro-attribution on top of `implementation.patch`)
Keep this **strictly separate** from `implementation.patch` (never for production merge!). On top of `implementation.patch`, add a `PHASE_TIMINGS`-only split extraction measurement inside parallel Step 1a using fixed chunks and reusable per-chunk scratch to separate the 4 sub-steps of `solver_map_extract_ns`:
1. **Collision presence, endpoint validation & orientation** (`pair->getCollision()`, active/retired/registered checks, reference/incident orientation)
2. **Active-slot resolution** (`body->getActiveBodyIndex()`, static/sleeping/awake/kinematic slot mapping)
3. **Job construction** (writing `SolverPreStepJob` and `jobKinds`)
4. **Participation marking** (`std::atomic_ref<uint8_t>` read-before-write on `solverParticipating`)

Record per-chunk accumulated worker durations in separate `*_worker_ns` fields (never summed into caller-thread `solver_map_ns`!), and measure/report the perturbation introduced by splitting the fused extraction loop (compare `solver_map_extract_ns` with `implementation.patch` alone vs. `+ micro_diag.patch`). Also report unique participating endpoints vs. total endpoint visits (`2 * contactCount`) on `many_pyramids`.

## Verification (Cloud — No Sanitizers Needed)

1. Unpack `docs/neon/prebuilt/debian12-x86_64-gcc12-deps-release.tar.gz` into `/tmp/deps-release` and build with `-DPLATFORMATOR_DEPS_PREFIX=/tmp/deps-release -DPLATFORMATOR_BUILD_EDITOR=OFF -DPLATFORMATOR_INSTALL=OFF`.
2. With `implementation.patch` only:
   - Debug `ctest -L '^physics$'` (14/14 pass).
   - Release `PHASE_TIMINGS=OFF` (`BUILD_TESTING=OFF`): verify `physicssolver_colored.cpp.o` has **0** new timer/diagnostic symbols (and compare `.text` size/hash against clean baseline).
   - Release `PHASE_TIMINGS=OFF` and `PHASE_TIMINGS=ON` (`BUILD_TESTING=ON`, `PLATFORMATOR_BUILD_BENCHMARKS=ON`): run `ctest -R '^platformator_benchmark_(contract_test|broad_phase|sweep_test)$'` (3/3 pass each).
   - Run a short `many_pyramids` capture (`PHASE_TIMINGS=ON`) to verify strict nesting (`sum(children) <= parent`, tiny residual) and report cloud numbers (labeled as cloud 2-vCPU sanity data, not local hardware timing).
3. With `implementation.patch` + `micro_diag.patch`:
   - Verify Debug `platformator_grid_pairs_test --filter P10` passes (bit-exact behavior).
   - Run a short `many_pyramids` capture (`PHASE_TIMINGS=ON`), report the 4 extraction sub-step shares, endpoint visit ratio, and fused-vs-split perturbation.
4. Verify clean sequential `git apply --check --whitespace=error` on a fresh detached checkout of the base commit for `implementation.patch` and `implementation.patch` + `micro_diag.patch`.

## Delivery

Return `report.md`, `implementation.patch`, and `micro_diag.patch` to `Platformator-Sync/from_gemini/p10-2a-solver-diag/` via `platformator-handoff`. No commits or pushes.
