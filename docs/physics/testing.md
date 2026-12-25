# Testing and review guide

Run from the Platformator root on Linux. Check the [current assignment](implementation.md#current-assignment) first.

## Boundaries

Follow [AGENTS.md](../../AGENTS.md). Use **one 50 MiB, 600 second budget per capture**, covering all processes, logs and output under the chosen report root. Stop on the first failure or budget breach. Report the partial path, failed command and diagnosis. Do not retry, enlarge the matrix, repeatedly rebuild or create a replacement directory. Keep builds in `build/` or `bin/` outside reports. Retain commands, identities, a short report and raw timings. Exclude binaries, libraries, source archives, build trees, images and per-frame sprite identities.

Use targeted tests for correctness. Run one focused comparison for a performance change. No thesis rerun, PMU campaign or third-party engine build is needed. A different workload or worker count is a separately selected follow-up. The old schema 6 CSV files cannot be used with the schema 7 reader.

## Correctness

Inspect the existing build configuration and reuse compatible builds. These examples use Bash, two build jobs and a dedicated Debug directory. Configure once if needed.

```bash
set -euo pipefail
git status --short --branch
git rev-parse HEAD
cmake --preset test -B build/physics-test -DPLATFORMATOR_BUILD_EDITOR=OFF
cmake --build build/physics-test --parallel 2 --target \
  platformator_grid_pairs_test platformator_collider_pair_cleanup_test \
  platformator_physics_bookkeeping_test platformator_physics_layer_test \
  platformator_contact_events_test platformator_raycast_test \
  platformator_queued_deletion_safety_test platformator_transform_hierarchy_test \
  platformator_physics_support_test platformator_physics_geometry_test \
  platformator_runtime_work_test platformator_render_culling_worker_test \
  platformator_regression_tests
ctest --test-dir build/physics-test -L '^physics$' --no-tests=error --output-on-failure
```

These are the 13 tests carrying the physics label at the reviewed revision. If adding a new test, build its target too. Register it via [engine/tests/CMakeLists.txt](../../engine/tests/CMakeLists.txt). An exit marked skipped does not establish a pass. Use the worker controls inside the fixtures. CTest parallelism schedules processes and does not set the engine worker cap.

| Change | Required evidence |
|---|---|
| P0 instrumentation | Benchmark contracts in both Release modes below. Check the new field and unchanged ordinary JSON. Use Debug grid and raycast tests if touching grid control flow. |
| P1, P2, P3 | Physics tests above, including new dynamic oracle. Check publication failure, filter edits, cross-cell witnesses, ray ties and recycling. |
| P4a movement diagnostics | Debug physics suite and both Release modes. Check movement, transform hierarchy, queue bookkeeping and sprite visibility. |
| P4b or P6 lifetime changes | Also build the full Debug test preset and select `ctest --test-dir build/physics-test -L '^(reference|lifecycle|template|scene)$' --no-tests=error --output-on-failure`. Include failed attachment, teardown and scene replacement. |
| P5 or P7 | Physics tests plus explicit vertex, contact persistence, warm-start and sleep checks as relevant. |
| P8 or P9 | Check the affected example and its gameplay outcomes. [Swarm Relay](../../examples/swarm_relay/README.md) has a hidden-window smoke mode. Keep demo measurements separate from synthetic lanes. |

For the new tests, set `tbb::global_control::max_allowed_parallelism` in separate fixture scopes, with a fresh runtime for each worker limit. Check available concurrency before claiming six-worker coverage. Useful references are [test_support.h](../../engine/tests/test_support.h), [the publication failure fixture](../../engine/tests/raycast_test.cpp) and [physics bookkeeping](../../engine/tests/physics_bookkeeping_test.cpp).

### Fast local sanitizer and test builds

`cmake/PlatformatorSanitizers.cmake` scopes sanitizer flags *after* `PlatformatorDependencies.cmake` by default (`PLATFORMATOR_SANITIZE_VENDORED=OFF`), and `PLATFORMATOR_DEPS_PREFIX` lets every local/scratch build reuse one-time prebuilt offline vendored dependencies:

- Prebuild vendored dependencies once locally: `./scripts/build_deps.sh` (`build/deps-release`) and `./scripts/build_deps.sh --tsan` (`build/deps-tsan`, which builds `oneTBB` with `TBB_SANITIZE=thread` and writes a `.tsan` marker).
- Pass `-DPLATFORMATOR_DEPS_PREFIX="$PWD/build/deps-release"` for Debug, Release, benchmark, and `asan` preset builds, and `-DPLATFORMATOR_DEPS_PREFIX="$PWD/build/deps-tsan"` for `tsan` preset builds (CMake fails fast if `.tsan` mismatches).
- Always pass `-DPLATFORMATOR_BUILD_EDITOR=OFF` for physics builds.
- Use the `asan` and `tsan` presets in `CMakePresets.json` (`RelWithDebInfo`, `build/local-asan` and `build/local-tsan`) — same bug/race detection and stack traces with 5–10× faster runtime than `-O0` Debug.
- Under ASan/LSan on audio-enabled tests (such as `platformator_collider_pair_cleanup_test`), the known external FluidSynth dependency leak reports under `leak:SDL_LoadObject_REAL` when linking uninstrumented `build/deps-release` (and `leak:LoadModule_fluidsynth` when SDL3 is instrumented); include both lines in the temporary LSAN suppression file when running audio-enabled tests. Physics-only tests (`grid_pairs_test`, etc.) must pass unsuppressed.
- Use `platformator_grid_pairs_test --list` and `--filter <substring>` for fast targeted iteration, and put new multi-case regression suites in dedicated test executables (like `grid_unwind_test.cpp`) instead of growing `grid_pairs_test.cpp`.
- Under Linux kernels with high ASLR entropy where `libtsan` aborts on startup, launch TSan tests with `setarch "$(uname -m)" -R`.

## Release builds

Use this Bash helper to configure and build one runner per source/configuration. Existing compatible outputs can be reused. The contract and broad-phase CTest checks for P0 exercise the schema and headless/rendered correctness. The Python sweep test covers reader and CLI contracts. These are correctness tests, separate from the timed captures.

```bash
set -euo pipefail
prepare_physics_runner() {
  local tree="$1" phases="$2"
  cmake --preset benchmark -B "$tree" \
    -DPLATFORMATOR_BUILD_EDITOR=OFF -DPLATFORMATOR_BUILD_BOX2D_BENCHMARKS=OFF \
    -DPLATFORMATOR_BENCHMARK_PHASE_TIMINGS="$phases"
  cmake --build "$tree" --parallel 2 --target \
    platformator_benchmark_runner platformator_benchmark_contract_test
  ctest --test-dir "$tree" --no-tests=error --output-on-failure \
    -R '^platformator_benchmark_(contract_test|broad_phase|sweep_test)$'
}
```

- **P0** after adding the diagnostic code, run `prepare_physics_runner build/physics-diag ON` and `prepare_physics_runner build/physics-standard OFF`. Confirm absence of the optional section and zero disabled phase arrays in standard output. Capture only the diagnostic build for attribution.
- **A/B** for an optimization, run `prepare_physics_runner build/physics-before OFF` on the reviewed starting source **before edits**. Record its identity. After edits run `prepare_physics_runner build/physics-after OFF`. Do not invoke a build of the before tree after editing. CMake tracks the checkout and can regenerate its fingerprint and binary. Invoke the already built program directly. Keep both runners paired with their own build outputs.
- **Tests only** for P1 or P3a. No timed capture. For P3b, measure against the reviewed P3a state. P3c analyzes that capture offline.

## P5a-S timing

**Question.** Does the [reviewed geometry split](README.md#p5a-s-review) improve complete steps with the serial P5b-1 shortcut in both builds? Keep all work in isolated scratch under `build/`. Preserve the working tree, returned files and previous builds.

1. Use `3ee3b126c5ccd6cbdf7485172d35ad71d87a9ef5` for both arms. A is the unchanged baseline. The preserved `build/physics-p5b-1/release-B/platformator_benchmark_runner` is reusable after verifying executable SHA-256 `3cfba71da9e682afe0d40577c96f05402bada7762742a724bfc3e3af66d044bd` and all fingerprint inputs against the baseline. It reports dirty `fcfabb3b` with source hash `363feb7ca42753e18113d30de6a6ab5d69ef9f66e799c7b9219f2510b0f9dd65`. Record that provenance. Leave the preserved build untouched.
2. For B apply only `neon_gdrive/from_gemini/p5a-s/implementation.patch` (SHA-256 `1df2071a5af13c7282bf4b69755fbd0a179f8ecdc0d6160ce70425aaa2da14c3`) after a strict application check. Build the complete [Release runner](#release-builds) and run the three selected benchmark tests. The internal Grid layout changes, so all consumers need matching headers. Verify four changed source hashes and equal settings. The separate tests patch has already passed local Debug review. Keep diagnostics and probes off.
3. Preflight the reader, schedule and analysis offline. Follow [P4b-4d steps 2–4](#p4b-4d-stock-and-workload-controls) with A/B, default allocator and no mode selector. Use ABBA, BAAB, BAAB, ABBA with clusters, lanes, churn and many pyramids rotating each round. Compare all 16 counters, parameters and available boundary states with `build/physics-reports/P4b-4e/<scenario>-b0-s1-E.json` and across arms. Use the [profile](README.md#post-p4b-4e-profile) replacement schedule only after matching all four cycles in lanes and clusters. Keep churn and contacts unsplit.
4. Use only `build/physics-reports/P5a-S/` for this capture. Monitor one shared 600 s and 50 MiB budget across all 64 processes. Stop at first failure, mismatch or breach and retain the partial results. No retries, extra arms or integration. Return the diff summary, commands, identities, test outcomes, report path, mean and p95 block results, ordinary and refresh splits, order sensitivity and limitations. Look for repeatable complete-step gains without a material churn, refresh or contact penalty. Stop for review.

## P4b-3k loading and peak RSS

1. Repeat the [corrected replacement control](#p4b-3f-1-replacement-control) for A and G, using the verified archives from [P4b-3h](#p4b-3h-serialized-contact-control) and the clusters input and placement helper from P4b-3j. Preserve prior runs. Adapt only labels and arm selection from `build/physics-p4b-3f-1/p4b_3f_1_load.cpp` (SHA-256 `39040e1ad525fd5a79947c9799178723a66d2e480245ed0bfe3b7cc058a3060e`). Compile a common Release fixture object in `build/physics-p4b-3k/`, link each arm and verify optimized successful checks remain allocation-free between loads. Save exact commands and hashes.
2. Follow [P4b-3f steps 1–4](#p4b-3f-scene-loading-cost) with G replacing C throughout. Use **AGGA GAAG GAAG AGGA GAAG AGGA AGGA GAAG**, 32 fresh sequential processes and 96 load calls. Match identities by history against P4b-3f-1. If fresh loading is slower, use the [P4b-3j](README.md#p4b-3j-results) fresh cluster saving of 0.1571 ms/step in the illustrative break-even estimate.
3. One capture under `build/physics-reports/P4b-3k/` with a shared 600 s and 50 MiB limit. Stop on failure or breach without retries. No pooling with earlier results, additional workloads, production edits or adoption.

## P4b-3j contact-free confirmation

**Question.** Does [G](README.md#p4b-3g-results) retain the loaded clusters and lanes improvements seen with [original C](README.md#p4b-3e-results)? Use one matched A/G session. Earlier timings provide context only.

1. Reuse the A and G archives from [P4b-3h](#p4b-3h-serialized-contact-control), verifying their hashes. Verify both original scene files, placement helper and `build/physics-p4b-3e/p4b_3e_bench.cpp` against `build/physics-reports/P4b-3e/manifest.json`. Preserve them in place. In `build/physics-p4b-3j/` adapt the fixture labels and argument parsing for G. Compile one Release fixture object and link separately with A and G. Check the actual loader symbols, allocator and build flags. Both archives inherit C1a build metadata, so use archive and executable hashes to distinguish them. Keep compile, link and run commands. No engine builds, logger, preload or diagnostics.
2. Follow [P4b-3c steps 2–5](#p4b-3c-loaded-scene-timing) with the default allocator in both arms and **AGGA GAAG GAAG AGGA GAAG AGGA AGGA GAAG** per scene. Use the existing 16,384-body inputs, 192 warmup and 384 measured steps at 120 Hz, six workers and alternating scene order. Preflight real recorder configuration and analyzer. Compare all counters, full-width identities, registration and final geometry and witness digests to P4b-3e within each scene. Preserve the callback and timing boundaries.
3. Report all blocks including the reversal-step sensitivity, placement and any drift. Use `build/physics-reports/P4b-3j/` for 64 fresh sequential processes under one 600 s and 50 MiB budget. Stop on failure or breach without retries. No loading trial, extra captures, adoption or tracked edits.

## P4b-3h serialized contact control

**Question.** Does the [simplified loader G](README.md#p4b-3g-results) preserve physical behavior and avoid a material step-time regression when thousands of contacts are active? Use one fresh load of a serialized many-pyramids scene per process. The procedural runner bypasses the code under test.

1. Keep tracked files and previous artifacts intact. Use new scratch files in `build/physics-p4b-3h/`. Verify SHA-256 for A (`build/physics-p4b-3e/libplatformator-A.a`, `59a490b40308e88a97279c6ff9c1e1e1e43430f6c38b3e200bf375dc2c5cc11b`), G (`build/physics-p4b-3g-review/libplatformator-G.a`, `2a1c9d7477f1a2e31019be88068b86bf87b8fcec05a00004a4ebfec0aeff1cd5`) and runner support (`build/physics-p4l-c1a-after/libplatformator_benchmark_runner_support.a`, `5987ebe327a8f78a594e5797c2f849417e8dd56ad31679a7a72385522a2ebf10`). Use the same Release fixture object for both timed binaries. Default allocator, no preload, event logger, phase timings, work probes or engine rebuilds.
2. In a separate generator process use A and the [existing scenario builder](../../engine/src/benchmark/benchmark_scenarios.cpp) with `resolveScenario`, `buildScenario`, `BenchmarkScenario::ManyPyramids`, rendering off. Save once with `Runtime::saveScene` before stepping. Record the command, input size and hash. Verify loading restores the 22,000 dynamic boxes, 20 static floors, geometry, gravity, mass and friction. Account for the camera separately. Use the loader's natural grid width and report it. Call `platformator_detail::RuntimeAccess::physicsManager()->disableSleepingForBenchmark()` after loading in each process. Sleeping policy is runtime state.
3. Adapt `build/physics-p4b-3e/p4b_3e_bench.cpp`. Preflight both real recorder configurations and loaded state outside timing. Check the schedule and analyzer offline. Use repetitions 16 and zero-based index `2 * block + slot / 2` with integer division. Run **AGGA GAAG GAAG AGGA GAAG AGGA AGGA GAAG** as 32 sequential fresh processes, six effective workers on CPUs 0,2,4,6,8,10 on performance. Keep other builds and local inference idle. Use five warmup and 120 measured steps at 1/60 s. Time the complete `runtime.simulateFrame(dt)` via `BenchmarkStepTimer` and the recorder. Keep loading, checks and hashing outside timing.
4. Require all samples, 22,000 awake dynamics, active contacts, finite state and matching per-step counter series across A and G. Compare initial identities, registration and final physical state including poses, velocities and contact pairs with stable digests using full-width handles. Avoid addresses and unordered traversal dependencies. Use loaded A as reference. Procedural grid and contact counts can differ. Stop and diagnose any discrepancy.
5. Report median within-block G/A changes for process means and nearest-rank p95 (rank 114), absolute deltas, faster blocks, orientation, halves, ratio of means and leave-one-block-out sensitivity. Retain commands, hashes, host settings, checks, counters, raw timings and report under `build/physics-reports/P4b-3h/`. One shared 600 s and 50 MiB budget, accounting for the single generated input as well. Stop on failure or breach without retries. No extra captures or production changes.

## P4b-3f-1 replacement control

1. Preserve [P4b-3f](README.md#p4b-3f-results) and its scratch files. Copy only the fixture into a new scratch build location. Replace its literal-message checks with a local helper taking `const char*` that constructs an exception only on failure. Include the elapsed-time check and any other checks before the next load. Leave the shared test helper and engine untouched.
2. Before timing, verify that successful checks between loads no longer allocate. Inspect the optimized normal paths of both fixtures, including the loop in main, or use a separate untimed allocation-counting check. Exclude failure paths and the actual load. Keep instrumentation out of the timed executables. Preserve the normal verification scans and RSS reads.
3. Use the same archives, input, checks, cache priming, schedule and [analysis](#p4b-3f-scene-loading-cost). One independent capture in `build/physics-reports/P4b-3f-1/` with 32 processes, 600 s and 50 MiB total. Stop on failure or budget breach. Do not pool the sessions. Compare results by history, and label placement as measured after R2 only. Stop for review.

## P4b-3f scene loading cost

**Question.** What does [Variant C](README.md#p4b-3e-results) cost on the first load and when replacing a live scene? Use the 16,384-body serialized clusters input only. A and C share the default allocator and original reserve.

1. Verify both archives in `build/physics-p4b-3e/`, the input and helper against the P4b-3e manifest. Build one new headless scratch fixture against each archive with matching Release flags. No engine rebuild, event logger, allocator preload, inference or competing builds. Check the loader and pinned performance cores as in P4b-3e.
2. Read the input once in the controller before measurement to prime the filesystem cache. Run 32 sequential fresh processes in eight blocks, `ACCA CAAC CAAC ACCA CAAC ACCA ACCA CAAC`. In each process create one idle runtime. Call `Runtime::loadScene` with the same prebuilt path three times, with no intervening simulation or explicit unload. Time each complete synchronous call individually with a monotonic clock. S is the initial load, R1 and R2 include outgoing scene retirement. Keep checks, printing and memory sampling outside the timers. Record process peak RSS before loading and immediately after each call. Report cumulative high-water marks in KiB, not per-call allocation estimates.
3. Keep checks between calls allocation-free. Check the camera, 16,384 physics triples, width 213, expected pose, counts and stable order. Compare full-width slot and generation digests within each history across arms. Expect slot reuse to differ between histories. After R2 record placement and check canonical pairs and witnesses against the loaded P4b-3a checkpoint zero. Do not include verification memory in the recorded peaks.
4. Report S, R1 and R2 separately. Compare the mean of the two C calls with the two A calls per history per block, with absolute ms, percentages, medians, faster counts, halves and both orders. Report peak RSS ranges and paired differences. If C costs more to load, divide the fresh-load penalty by the P4b-3e median cluster savings of 0.1173 ms per step for an illustrative break-even estimate. Avoid extrapolating fresh simulation savings to replacements.
5. Keep raw records, identities, commands, host checks and a short report in `build/physics-reports/P4b-3f/`. One shared budget of 600 s and 50 MiB. Stop on failure or breach without retrying. No further captures or adoption.

## P4b-3e scene preallocation

**Question.** Does [grouped scene allocation](README.md#p4b-3b-results) improve complete simulation steps on its own? Use [P4b-3c](#p4b-3c-loaded-scene-timing) for both serialized inputs, fixture, schedule, correctness checks, timing and analysis with these changes.

1. A uses the original loader. C uses `build/physics-p4b-3b-review/option3-keep-reserve.patch` (SHA-256 `46ff5f77f3dc2037702e36f00e49f399b99373ea276481e29cdcbf2757e46553`). Both use the default allocator and original reserve. No jemalloc preload or event logger. Use new matched Release scratch builds with identical flags. Recompile scenebuilder.cpp, template.cpp and gamemanagerscene.cpp together per arm against the corresponding header. The unchanged C1a archive can supply the remaining objects. Preserve all tracked files and old builds. Do not reuse the local correctness objects.
2. Use the same fixture source in both arms. Replace J with C in the labels and schedule, update allocator metadata and verify the actual binary and loader for each arm. Verify full identities, final state and all counter series against P4b-3c. Compare placement after measurement. Keep exact commands and hashes.
3. One capture in `build/physics-reports/P4b-3e/`, 64 sequential fresh processes total, 600 s and 50 MiB combined. Stop on failure or budget breach without retrying. Report per-scene block mean and p95 changes and sensitivity as in P4b-3c. No adoption, tuning or extra workloads. Loading cost and peak memory remain separate questions.

## P4b-3d procedural control

**Question.** Does the [loaded lane benefit](README.md#p4b-3c-results) also appear with procedural creation at 16,384 bodies? Use lanes as primary and clusters as a control. This is a separate allocator comparison within the standard runner. Comparing differences across sessions cannot establish a cause.

1. Follow [P4b-2c](#p4b-2c-allocator-timing) for the preserved C1a executable, allocator environments, loader verification, host controls, offline preflight, block schedule, process order and analysis. Change only the report path, population and warmup. Use `build/physics-reports/P4b-3d/`, `--broad-count 16384 --warmup-frames 192 --measure-frames 384`, 120 Hz, six workers, 16 repetitions, 64 fresh sequential processes total. Keep clusters first in odd-numbered blocks. No rebuilds, scene files, new fixtures or other captures.
2. Verify build identity against P4b-2c. For each scenario check the first 384 samples of all 16 counter series from `build/physics-reports/P5c/<scenario>-0-B.json` as the procedural reference at the same warmup and population. This older build provides workload expectations only. Verify all new runs against each other within each scenario for settings, physical invariants, boundary states and counters. Expect 16,384 objects and awake bodies, no fallback camera and zero contacts. Do not compare against the loaded scene's cell counts.
3. Retain every block and report complete-step mean and nearest-rank p95 as in P4b-2c. Also report the mean excluding reversal steps as a sensitivity check using the [P4b-3c indices](README.md#p4b-3c-results). No inferred refresh splits or pooling with historical timings. One 600 s and 50 MiB budget. Stop on first failure or budget breach, preserve partial output and diagnose without retrying. Stop for review.

## P4b-3c loaded scene timing

**Question.** With the [P4b-3a placement tradeoff](README.md#p4b-3a-results), does jemalloc reduce complete simulation step time after a fresh scene load? Clusters are primary and lanes are the control. Keep the loader unchanged. This trial excludes loading time.

1. Use the two original 16,384-body inputs at the paths in `build/physics-reports/P4b-3a/manifest.json` under `scenes_generated`. Verify their hashes, the P4b-3a probe source, placement helper, C1a library and jemalloc. Preserve the files in place. Use new scratch files under `build/physics-p4b-review/`. Adapt the loaded setup from `p4b_3a_probe.cpp` and timer and recorder logic from `p4b_1_bench.recovered-1b3ba2cf.cpp` (SHA-256 `1b3ba2cfbdb0ee9f7fc3d7ea66d1407ad1c8cada371118834c5eee28c5f2cc8a`). Compile one standalone Release binary for both arms against the preserved C1a library with phase timings and work probes off. No engine builds.
2. Use [P4b-2c](#p4b-2c-allocator-timing) allocator isolation, loader checks and host controls. Preflight the actual recorder configuration without measurement and check the schedule and analyzer offline. Set repetitions to 16 and repetition index to twice the zero-based block plus the integer part of slot divided by two. Run **AJJA JAAJ JAAJ AJJA JAAJ AJJA AJJA JAAJ** per scene, clusters first in odd-numbered blocks and lanes first in even-numbered blocks counting from one. Use 64 sequential fresh processes, six effective workers on CPUs 0,2,4,6,8,10 on performance. Keep local inference and other builds idle.
3. Load the scene once, exactly as in P4b-3a. Keep widths 213 and 228. Use 120 Hz, 192 warmup steps and 384 measured steps to align with whole 96-step cycles. Continue the zero-based callback index across warmup. Time only the simulation call with its preconstructed callback including velocity reversals. Exclude input parsing, setup, checks, hashing, sorting, placement analysis, teardown and output. Collect placement after measurement.
4. Check IDs, slots, full 64-bit generations, fallback camera and collider order against the fresh scene expectation. Check expected positions and velocities, awake population and zero contacts at boundaries. Compare final geometry, canonical pairs and witnesses across runs within each scene. Require all 16 counter series to match within each scene and 384 positive samples per process. Check occupied cells and pair counts against P4b-3a checkpoints 1–96 repeated four times. Use the loaded scene as reference throughout. Do not infer refresh steps from procedural captures.
5. Keep all blocks. Report per-scene mean and nearest-rank p95 (rank 365), signed µs and percentage block changes, faster counts, order and half medians, ratio of means and leave-one-block-out sensitivity as in P4b-2c. Include placement ranges and preserve raw samples, counters, commands, identities, loader checks and host state under `build/physics-reports/P4b-3c/`. One 600 s and 50 MiB budget, stop on failure or breach without retries or replacement directories. Stop for review. No other captures, tuning or adoption.

**Cycle check.** The first five lane steps can retain different padded bounds after warmup. For a right-moving box the initial horizontal envelope relative to its starting center is [−18.5, 42.5], compared with [−17.5, 43.5] after 96 steps. Applying the [projection rule](../../engine/src/physics/collider.cpp) to the serialized positions gives the same cell ranges at width 228. The envelopes at steps 96, 192 and 576 coincide. For an independent final check, reuse the P4b-3a checkpoint encoding with 96 as the reference phase label when comparing the final state to checkpoint 96. Keep the actual completed step count of 576 in the run metadata.

## P4b-3a loaded scene placement

**Question.** Does jemalloc group each type more tightly when the real loader already defers grid registration? [P4b-2f](README.md#p4b-2f-results) shows why equal total page counts can conceal a large difference for a walk over one type.

1. Build a standalone untimed probe under `build/physics-p4b-review/` using the preserved C1a library, `compile.json`, `p4b_0_probe.cpp` as a reference and the unmodified `placement_stats.h`. Verify inputs against `build/physics-reports/P4b-0/manifest.json` and the allocator against [P4b-2a](#p4b-2a-placement-under-normal-creation). Preserve all existing files. No engine builds or tracked changes.
2. Use 16,384 bodies per scene to keep serialized inputs compact. In a separate generator process create compact scene files using engine serialization for the standard cluster and lane layouts, dynamic bodies, gravity off, zero friction and restitution, velocities from displacement divided by 1/120 s. Generate once per scene. Record hashes and reuse identical bytes for both arms. Keep transient scene inputs in scratch and count them against the budget. Run a small end-to-end smoke check before the full probe.
3. Four fresh probe processes, one per scene and allocator, CPUs 0,2,4,6,8,10 and six workers. Use the [P4b-2a](#p4b-2a-placement-under-normal-creation) allocator isolation and loader checks. Each process calls `Runtime::loadScene` once. Keep the natural width (213 clusters, 228 lanes), record registration order and identify the fallback camera separately. Count only the expected physics triples. Report whole-object pages per type and union, starting-page overlap, stride frequencies and offsets modulo 64 after loading.
4. Compare A and J by stable serialized identity within each scene. Verify file IDs, slot and generation, registration order, and 97 checkpoints from load through 96 steps at 120 Hz with the standard velocity reversals. Check layout motion, velocity, inverse inertia, tight and fat bounds, cell ranges, awake population, zero contacts and canonical candidate endpoints with witness counts. Use compact digests and totals. For checkpoint k, check positions against layout.body(i, k) and velocity against the displacement for step max(0, k − 1) divided by dt. The next reversal happens in the next step callback. Ignore process-specific runtime IDs. Do not compare witnesses against a width-200 procedural run.
5. Keep commands, hashes, compact results and report in `build/physics-reports/P4b-3a/`. Monitor 600 s and 50 MiB across the experiment. Stop on failure or budget breach, preserve partial output and diagnose without automatic retries or replacement directories. No timing, tuning or adoption. Report any mismatches by field and checkpoint. A large reduction in per-type pages with parity justifies considering a separate matched loaded-scene timing trial. This size cannot establish behavior at 65,536 bodies.

## P4b-4f pooled replacement

**Test-only handoff for Helium.** The current scratch verification patch tests an exception from replacing a ScriptComponent. That path uses ordinary heap ownership and already has coverage in `destruction_contract_test.cpp::slotsAndFailure`. Exercise the release point in the candidate's `GameObject::attachPooledComponent` directly through the public engine path.

1. Prepare isolated scratch under `build/physics-p4b-4f/` using [P4b-4e step 1](#p4b-4e-combined-candidate). Leave the original patches, scratch trees, builds, benchmark artifacts and user's working tree untouched. Reuse existing compatible P4b-4e libraries read-only if convenient. No timing, production edits for delivery, commits or pushes.
2. In `engine/tests/procedural_storage_design_test.cpp`, replace the redundant script replacement case with a live typed BoxCollider replacement. Establish one real contact with a scripted survivor, then replace the other collider while idle. Use a smaller replacement that no longer touches. Throw a distinctive exception from the survivor's `onCollisionExit` and catch exactly that exception around `addComponent<BoxCollider>`. Check that the callback ran once, observed the new slot and expired old reference, and that the new pooled collider remains registered and usable afterward. Run another step, check for duplicate exits and exercise subsequent removal and shutdown. Never use a saved raw pointer past its lifetime. See [exit dispatch](../../engine/src/physics/physicsmanager.cpp) and the [surviving listener fixture](../../engine/tests/queued_deletion_safety_test.cpp).
3. Keep construction rollback and the other independent scenarios. Remove redundant callback scaffolding only where the extended destruction tests cover the same assertions. Drop diagnostic layout printing and its private grid includes. No wider test rewrite, production test hooks or changes to the destruction contract.
4. Run the storage and destruction tests in Debug and ASan/UBSan with leak detection. Keep the physics-only storage test unsuppressed. For audio-enabled tests the isolated FluidSynth suppression is acceptable. In a disposable copy prove that moving the pooled `release()` until after `finishAttachment` causes a targeted failure. Diagnose the first failure and distinguish it from an unrelated crash. Keep the mutation out of the returned patch. If the proposed public path cannot reach the throw, report the exact blocker.
5. Return a **complete replacement** tests-only patch at `build/physics-handoffs/P4b-4f/verification.patch` against clean `9f2d677e` plus the P4b-4e implementation only. Include all four test files. Verify with `git apply --check --whitespace=error` and compare applied files with those tested. Save `report.md` alongside it with patch hash, diff summary, commands, evidence, mutation result and limitations. Stop for review.

## P4b-4e combined candidate

**Question.** Does the [merged implementation](README.md#p4b-4e-review) preserve correctness and the gains against stock? Work entirely in fresh scratch directories under `build/`. Keep all original patches, existing sources, runners and reports unchanged. No commits or pushes.

1. From clean `9f2d677e96fa93e3b5112756e0a8b8baccb163b0`, check and apply the following in order. Resolve inputs from the user's working tree before switching to scratch. Verify the hashes and use `git apply --check --whitespace=error` before each application. Do not apply any earlier prototype.
   - `docs/neon/inputs/p4b-4e.patch` — `9a0f97318254915cee7c4b1f967964bc841f163ece905af24edc74db91fcb14b`
   - `build/physics-handoffs/P4b-4e/verification.patch` — `55206d9738cfbcd9e9f5eb57f5eb6d2f2e110a7d9f3a9c4ac1ba16d4f1bad691`
2. Configure the test preset with the editor off and run the full Debug engine CTest suite. Confirm the new procedural storage test, extended destruction contract and actual worker coverage. Run focused ASan/UBSan tests for storage, destruction, queued deletion, callback mutation, scene transitions and templates. Use a separate build with `-DPLATFORMATOR_SANITIZER=address-undefined`. Report any skips or unavailable leak checks. Stop before timing on test failure, missing required coverage or unresolved sanitizer findings.
3. Build a clean benchmark Release candidate E from the same engine changes, testing off and the same flags and dependencies as S. Verify that only the intended implementation differs in engine sources. Use stock S preserved at `build/physics-p4b-4d-stock-build/platformator_benchmark_runner`. Verify S executable and source hashes against the P4b-4d manifest. No mode selector, no `P4B_MODE`, no allocator overrides or unrelated instrumentation.
4. Follow [P4b-4d](#p4b-4d-stock-and-workload-controls) steps 2–5 exactly with E replacing P, including the four rotated workloads, SEES / ESSE / ESSE / SEES, 64 processes, positive samples, stock references and per-step checks. Use only `build/physics-reports/P4b-4e/` for timing output. Preflight offline. No competing builds or local inference. Share 600 seconds and 50 MiB across the capture. Stop on first failure or budget breach without retries.
5. Return test commands and results, build identities, report path, block evidence and limitations. Flag any material churn or contact penalty. Use directly paired E/S results for the decision. Earlier P/S results are historical context. No automatic acceptance, additional captures or integration.

## P4b-4d stock and workload controls

**Decision.** Does the [P4b-4c](README.md#p4b-4c-results) candidate improve on unmodified code without a material churn or contact penalty? Run one focused comparison after setup. No engine edits in the user's tree, new optimizations, integration, commits or pushes.

1. **S** is a fresh clean Release build of `9f2d677e96fa93e3b5112756e0a8b8baccb163b0` in separate ignored scratch source and build directories. Match the P4b-4c toolchain, dependencies, flags and benchmark settings. **P** is the preserved `build/physics-p4b-4c-build/platformator_benchmark_runner` with `P4B_MODE=P`. Verify its runner and source identities against the P4b-4c manifest. Keep the same environment in S, which ignores the selector. Check P logs explicitly. No prototype changes or verification patch. Record both build identities and differences. Both use the default allocator. Preserve existing runners and reports.
2. Use headless Release, six effective workers on CPUs 0,2,4,6,8,10 with performance governor, probes and timers off. No competing builds or local inference. Use [P4b-2c](#p4b-2c-allocator-timing) settings and references for clusters and lanes, and [P4b-2e](#p4b-2e-allocator-controls) steps 2–3 for churn and many pyramids. Override their process schedules and allocator arms. The three broad-phase scenes use 65,536 bodies, 120 Hz and 144/384 steps. Many pyramids uses 60 Hz, 5/120 steps and no broad count.
3. Preflight offline. Run four blocks per scene, **SPPS PSSP PSSP SPPS**. In each round run one complete block of each scene, starting with clusters, lanes, churn, pyramids and rotating this order left one position per round. Use `--repetitions 8`, sharing a zero-based run index between adjacent S/P processes per scene. Total 64 fresh processes, 20,352 measured steps. Use a single `build/physics-reports/P4b-4d/` with 600 seconds and 50 MiB shared across scenes. Stop on failure, mismatch or budget breach. No automatic retry or expansion.
4. Use `read_run` and check raw settings, positive samples, mode, eligibility, all shared boundary states, physical invariants, 16 counter series and contact scene start against the references and between arms. Allow the documented build and run identity differences. If anything diverges, record the first differing field and step. Report all four blocks per scene for process mean and nearest-rank p95 (365 or 114), signed µs, percent change P/S, faster counts, adjacent pairs, order, half and leave-one-block-out sensitivity. Keep scene results separate.
5. Stop for review. Look for a repeatable clusters gain, lane stability and absence of a consistent material churn or contact penalty. Treat small mixed effects as unresolved. This compares the full candidate with stock. It does not isolate heap-mode overhead. Keep production adoption and any subsequent experiment separate.

## P4b-4c typed storage timing

**Question.** Does stable typed allocation improve complete physics steps under ordinary procedural creation? The [revision 2 review](README.md#p4b-4-revision-2) cleared a local experiment. Use clusters as primary and lanes as a control. No production edits, commits, pushes, dependency changes or system tuning.

1. In an isolated scratch tree under `build/` use engine revision `9f2d677e` and only `neon_gdrive/from_gemini/p4b-4a-rev2/prototype.patch` (SHA-256 `7a4d7872f659c2ee92a3572d89036d867451463ccb69a68e1c449f3bb649b4df`). Verify with `git apply --check`. Exclude the verification patch. Build one clean Release runner with tests, work probes, phase timing and diagnostics off. Do not reuse baseline engine objects.
2. In the scratch runner just after Runtime construction and before scenario creation, read a required one-character environment variable `P4B_MODE`. Set and check the internal GameManager mode explicitly for H (Heap) and P (TypedPool). Reject missing or unexpected values. Log the resolved mode outside the measured loop. Keep the stock scenario and step unchanged. Record the tiny selector diff, hashes, build flags, commands and per-process mode. Use the default allocator throughout. Neither mode represents stock code.
3. Follow [P4b-2c](#p4b-2c-allocator-timing) steps 2–5 with H replacing A and P replacing J. Use `build/physics-reports/P4b-4c/` only. No allocator preload or C1a executable requirement. Preserve the 65,536-body, six-worker, 144/384 schedule and 64 fresh processes. Preflight offline and check the actual mode in each log. Compare physical invariants and per-step counters across modes and against the corresponding C1a references. Keep build identities distinct from C1a. Check the performance governor and affinity before capture. Stop on failure or budget breach. One shared 600 s and 50 MiB limit. No automatic retry.
4. Report block and order stability, p95 and absolute differences for each scene. Interpret as a paired comparison of the two storage modes after setup. Creation time, retention, churn, stock-code overhead and contact workloads remain outside this trial. Stop for Astra review.

## P4b-2e allocator controls

**Question.** Does jemalloc help when the timed step replaces bodies, and does it introduce a penalty in the contact solver workload? Keep the [lane tradeoff](README.md#p4b-2c-results) visible in any recommendation.

1. Repeat the [P4b-2c](#p4b-2c-allocator-timing) runner, A/J allocator environments, loader verification, affinity, governor, eight-block order and adjacent run indices. One new capture in `build/physics-reports/P4b-2e/`, 64 sequential processes and 16,128 measured steps. Alternate scene order with churn first in odd-numbered blocks. Use the shared 600 s and 50 MiB limits, including logs and report. Stop on first failure or budget breach without retries. No concurrent builds, local inference, tuning or changes to the host.
2. **Churn.** Use `--scenario broad_phase_churn --broad-count 65536 --dt 0.008333333333333333 --warmup-frames 144 --measure-frames 384`. Compare with `build/physics-reports/P4L-C1a/broad_phase_churn-b0-s1-B.json`. Expect 655 additions and removals per step, 65,536 awake bodies and zero candidates and contacts. Keep churn unsplit.
3. **Contacts.** Use `--scenario many_pyramids --dt 0.016666666666666666 --warmup-frames 5 --measure-frames 120`. Omit `--broad-count`. Compare with `build/physics-reports/P4L-C1c/many_pyramids-b0-s1-B.json`, including `scene_start_state`. Expect 22,000 awake dynamic bodies, 20 static bodies, 58,000 candidates and 47,377–49,578 active contacts.
4. Both scenarios use `--workers 6 --repetitions 16 --run-index I --output PATH`. Preflight offline against both references. Require eligible timer-off runs, matching settings, machine, dependencies, all available boundary states, all 16 counter series and complete positive samples. Record the first differing field and step on mismatch. Use the same block statistics as P4b-2c with per-process p95 at rank 365 for churn and 114 for contacts. No inferred subsets. Retain every block and report each scenario independently. Stop for review before any further experiment.

## P4b-2c allocator timing

**Question.** Does jemalloc reduce complete-step time under ordinary procedural creation? Use clusters as primary and lanes as a control. [P4b-2a](README.md#p4b-2a-results) changed placement in both. This comparison measures the combined effect of replacing the process allocator. Keep the construction-order investigation separate.

1. Use `build/physics-p4l-c1a-after/platformator_benchmark_runner` for both arms. Verify the executable and source identities from `build/physics-reports/P4L-C1a/manifest.json` entry B. A uses the default allocator. J uses only the [verified jemalloc library](#p4b-2a-placement-under-normal-creation) via process-scoped `LD_PRELOAD=/usr/lib/libjemalloc.so.2`. Verify loading in both environments before timing. Retain the allocator label, environment difference and library hash in the wrapper manifest since the runner build hash is identical. No rebuilds, installs, tuning, system changes, local inference or competing builds.
2. Preflight the schedule, parser and block analysis offline against the C1a references and synthetic data. One capture in `build/physics-reports/P4b-2c/` with 600 s and 50 MiB shared across both scenes. Use `broad_phase_clusters` and `broad_phase_dynamic`, headless, 65,536 bodies, six workers, CPUs 0,2,4,6,8,10 on performance, 120 Hz, 144 warmup and 384 measured frames. Preserve timestamped commands, raw JSON, logs, host state and checks. Stop on first failure or budget breach without retrying.
3. Run **AJJA JAAJ JAAJ AJJA JAAJ AJJA AJJA JAAJ** per scene. Complete each four-process block before switching scenes. Run clusters first in odd-numbered blocks and lanes first in even-numbered blocks, counting from one. Use `--repetitions 16` and share each zero-based `--run-index` between adjacent A/J or J/A processes within a scene. Total 64 fresh sequential processes and 24,576 measured steps.
4. Validate with [read_run](../../engine/benchmarks/benchmark_data.py) and the raw JSON. Require six effective workers, eligible Release, work probes and phase timers off and 384 positive samples per run. Compare machine, settings, boundaries, dependencies, initial and final physical invariants and all 16 counter series with `build/physics-reports/P4L-C1a/<scenario>-b0-s1-B.json`. Account for different repetitions and indices. Infer ordinary and refresh subsets only if all counters match four repetitions of the corresponding `P5-profile-65k/<scenario>-0-D.json` cycle.
5. Compare the average of two J process means with the average of two A process means in each block. Report signed µs and `100 × (J/A − 1)`, block median, faster count, both order and half medians, ratio of means and leave-one-block-out sensitivity per scene. Repeat for per-process nearest-rank p95 (rank 365). Report inferred subset means separately. Keep every block. Advance to a separate churn and contact review only for a repeatable useful gain without a material regression. No automatic adoption or further captures.

## P4b-2a placement under normal creation

**Question.** Can ordinary arm A gain the grouping observed in [P4b-1](README.md#p4b-1-results) with the same object creation, IDs, attachment and grid registration sequence? The installed jemalloc 5.4.0 returned distinct sizes from `nallocx(size, 0)` for GameObject (256 → 256), Rigidbody (136 → 160), CircleCollider (224 → 224) and BoxCollider (272 → 320). Other allocations can share those size classes. The larger slots may also increase footprint.

1. Use the existing untimed `build/physics-p4b-review/p4b_0_probe`. Verify the executable, source, placement helper and C1a library against `build/physics-reports/P4b-0/manifest.json`. Verify the local `/usr/lib/libjemalloc.so.2` identity (SHA-256 `a3ba8139eebaa5bec5ff2185d2688a8552e8014a397ef130af523be09b239909`). Record allocator environment and establish which allocator each child loads. Keep the controller and shell unchanged. No installs, global configuration changes or tuning.
2. Use one fresh process per combination of clusters and lanes with the default allocator and jemalloc. Four processes total, `--arm A` throughout, CPUs 0,2,4,6,8,10, 65,536 bodies, 120 Hz, 96 steps. Pass `LD_PRELOAD=/usr/lib/libjemalloc.so.2` only to the two treatment children. The probe reports the six-worker limit only. Keep commands, hashes, compact raw results and a short report in `build/physics-reports/P4b-2a/`. Monitor the shared 600 s and 50 MiB bounds. Stop on failure without retrying.
3. Require width 200, matching identities, overall state and all 97 step summaries against the original A per scene. Compare whole-object pages per type, union, starting-page overlap, modal strides and frequencies, and mod-64 distributions with fresh A and historical P4b-0 C. Count all three types. The union omits grid storage, allocator overhead and other allocations.
4. Stop for review. A useful result would bring the three per-type footprints substantially closer to C in clusters without losing identity or physics parity. Any subsequent timing would use a separate decision and the preserved standard runner. A process-wide allocator affects grid, pair, library and scratch allocations too. Do not infer speed from placement or attribute a later speed difference to one object type.

## P4b-1 allocation order timing

**Question.** Does [changing placement](README.md#p4b-0-results) improve complete simulation steps after setup? Treat clusters as primary and lanes as a control. Set up once per fresh process. Exclude setup and teardown. This is a standalone experiment comparing arms within a single executable.

1. Create a separate C++ fixture under `build/physics-p4b-review/`. Preserve `p4b_0_probe.cpp`, the original placement helper and prior artifacts. Verify their hashes and the preserved C1a library against `build/physics-reports/P4b-0/manifest.json`. Use `compile.json` with the new source and output names. Keep the same setup, pre-sized bookkeeping and registration order for [A, B, C and D](README.md#p4b-allocation-order-probe). Use one binary for all four, Release, phase timers and work probes off. No engine rebuilds.
2. Mirror [the runner](../../engine/src/benchmark/benchmark_runner.cpp) with one preconstructed callback, step index starting at zero and continuing across warmup, and `BenchmarkStepTimer` around the simulation call including velocity reversals. Use 144 warmup steps, then configure [BenchmarkRecorder](../../engine/src/benchmark/benchmark.h) for 384 samples with the required metadata. Read `samples()` after measurement. Keep the fixture's own build identity separate from the library's. Do not include verification scans, placement analysis, hashing, sorting, logging or output in the measured loop. Collect placement statistics **after** measurement from the stable objects. Retain aggregate histograms and page and stride statistics per process.
3. Check width 200, pose, 65,536 awake bodies, collider order and zero contacts at the warmup and final boundaries. Compare final inverse inertia, fat bounds and sorted canonical pairs with witnesses across arms via compact digests. Verify B/C/D identity digests against P4b-0. Check every run's 384 positive complete-step samples and all 16 per-step counter series against `build/physics-reports/P4L-C1a/<scene>-b0-s1-B.json` with the same warmup and scene. Preflight the order, parser and analysis offline before capture.
4. One capture in `build/physics-reports/P4b-1/` with a shared 600 seconds and 50 MiB. Use 65,536 bodies, 120 Hz, headless, `performance`, CPUs 0,2,4,6,8,10 and six workers. Record and verify `PhysicsManager::parallelPhysicsWorkerCount()`. No concurrent inference or builds. Keep timestamped commands, host state, source and executable identities, compact raw samples, counters, logs and report. Stop on failure or budget breach without retries.
5. Run eight blocks per scene in order **ABDC BCAD CDBA DACB CDBA DACB ABDC BCAD**. Run block 1 of clusters then block 1 of lanes, block 2 of lanes then block 2 of clusters, and continue alternating scene order. Finish each four-process block before switching. Each arm appears once per slot in each half and every directed neighboring pair appears once within the four blocks of each half. Total 64 sequential processes, 24,576 measured steps.
6. Per scene and block compare B/A, D/B, C/D, D/A and C/A. Use signed differences in µs and `100 × (new / reference − 1)` for process means and nearest-rank p95s (sorted rank 365). Report every block, median changes, faster counts, ratios of means, first/second halves, earlier/later launch sensitivity and leave-one-block-out ranges. Report placement variation across runs. Keep all observations. These comparisons include changes to other allocations, alignment and pointer hashing. Stop for review. Advance only a repeatable, practically useful result. No allocator, batching or P5a-S implementation follows automatically.

## P4b-0 placement and parity

[Reviewed](README.md#p4b-0-results). Historical protocol follows.

1. Use the existing `build/physics-p4b-review/parity.cpp` and `compile.json` as references. Write a separate scratch fixture alongside them. Link the preserved C1a Release library and use the [four allocation orders](README.md#p4b-allocation-order-probe). Keep the existing files and all tracked files untouched. Verify the placement helper's synthetic tests under UBSan, including strides of ±32 across the signed 64-bit boundary, before using it.
2. Pre-size bookkeeping equally for all arms. Avoid growing identity arrays or allocating statistics containers between spawns. Take placement statistics only after setup, using scenario order and the actual concrete type sizes. Report per-type size, alignment, signed stride mode and frequency, distinct stride count, offset modulo 64 histogram, 4 KiB start pages and whole-object pages, pairwise and triple start-page co-location and whole-object union pages. No raw addresses in reports.
3. Run one fresh process per arm and scene, eight total. Use 65,536 bodies on lanes and clusters, six workers, 120 Hz, initialization and 96 steps. Keep width 200. Check expected poses, registration order, awake state, inverse inertia, fat bounds, occupancy and zero contacts. Compare candidate endpoints and witness counts in canonical scenario-index order. Compare IDs and slots across B, C and D only. Reuse per-step buffers and retain compact deterministic digests of explicit values for cross-process comparisons. Exclude pointers, padding and container iteration order.
4. Keep commands, identities, aggregate statistics and parity evidence in `build/physics-reports/P4b-0/`. Use the shared 600 second and 50 MiB limits, stop at the first failure and report it. No timing comparison or automatic follow-up. Interpret A to B, B to D and D to C separately.

## P5a-R-C churn control

[Completed with an inconclusive result](README.md#p5a-r-results). Retain C1a. Historical protocol follows.

The [initial comparison](README.md#p5a-r-results) completed successfully. Check whether the churn slowdown recurs in an independent session starting directly with churn. Preserve every earlier process and keep the two sessions separate.

| Variant | Existing timer-off runner under build/ | Executable SHA-256 | Source SHA-256 |
|---|---|---|---|
| A | `physics-p4l-c1a-after/platformator_benchmark_runner` | `e7500cfb3cb77a66bc54693af7f77168e710c15a241ce119ac05b7b30a79c4fe` | `beb81fa8332590e7f3ffaae7e12276f2eda45ad4b73b6b5c508a935b906e4588` |
| B | `physics-p5a-r-after/platformator_benchmark_runner` | `a8dc82c691af3fec342fe58827358191df1f89fc2b32ce8de51b5d144491c7fd` | `268530faf77e6f607b502c679dc0547a41c76c9471a4bbd7dd632bec0f5b79b2` |

1. Verify hashes, governor and affinity. Preflight on existing raw data. No rebuilds, concurrent inference or unrelated heavy jobs. Record host state before, between processes and after. Keep brief notes on any competing CPU consumers observed. Do not change system settings.
2. One capture under `build/physics-reports/P5a-R-C/`, 600 seconds and 50 MiB total. Use only `broad_phase_churn`, 65,536 bodies, six workers on CPUs 0,2,4,6,8,10 with `performance`, 120 Hz, 144 warmup and 384 measured steps. Use 16 repetitions with adjacent pairs sharing indices 0–15. Run 32 sequential processes in order **BAAB ABBA ABBA BAAB ABBA BAAB BAAB ABBA**. Each half balances both orientations. Follow the [initial validation](#p5a-r-validation) for all 12,288 timings, reference counters, states, provenance, settings and artifacts. Stop on failure. No retries or additional captures.
3. Compare complete steps. For each block calculate the signed difference in µs and `100 × (B/A − 1)` using the mean of each variant's two process means. Repeat for the two process p95s (sorted rank 365 of 384). For both metrics report block medians, orientation and half medians, positive counts, adjacent pair changes, ratio of means and leave-one-block-out range. Retain every observation. Separately report the same mean comparison for four consecutive 96-step windows per process to check the earlier late drift. These are descriptive windows, never independent runs or inferred refresh groups.
4. Stop for review. A repeated material slowdown in either mean or p95 across orders and halves weighs against adoption. If churn is clear, consider a contact control. If results remain inconclusive, prefer C1a. Keep the regression test in all cases.

## P5a-R validation

[Initial comparison complete](README.md#p5a-r-results). Historical protocol follows.

1. A is the preserved **B** runner from [C1c](#p4l-c1c-validation), `build/physics-p4l-c1a-after/platformator_benchmark_runner`. Verify its executable and source hashes against that row. Never rebuild A. The reviewed candidate has SHA-256 prefixes `3ef12532fddbbe78` for collider.cpp and `780bff840144a31a` for broadphase/grid.cpp.
2. Run the three [Release checks](#release-builds) in fresh `build/physics-p5a-r-after` (OFF) and `build/physics-p5a-r-diag` (ON) trees. Verify that optimized ordinary moves avoid the range copy and reload. Use only OFF for timings. Preflight the parser and analysis offline against `build/physics-reports/P4L-C1a/<scene>-b0-s1-B.json` for each scene and synthetic schedules.
3. One capture under `build/physics-reports/P5a-R/`. Use the [C1a workload settings](#p4l-c1a-validation), 65,536 bodies, six workers, CPUs 0,2,4,6,8,10 on `performance`, 120 Hz, 144 warmup and 384 measured steps. Use the [eight-block order](#p4l-r1c-validation) on `broad_phase_dynamic` with 16 repetitions. Use its first four blocks on each of `broad_phase_clusters` and `broad_phase_churn` with eight repetitions each. Adjacent A/B pairs share zero-based run indices within each scene. All 64 sequential processes share 600 seconds and 50 MiB. Stop on failure or budget breach. No retries, concurrent builds or local inference.
4. Check timing eligibility, build identities, machine, settings, dependencies and boundaries. Require 384 positive complete-step samples and match all 16 counter series and physical states with the C1a B reference. Retain commands, timestamped launch order, host state, raw JSON and logs. Report each scene separately with all block changes in µs and percent, faster counts, orientation medians, leave-one-block-out sensitivity, launch drift and descriptive p95. Infer ordinary and refresh splits only for verified lanes and clusters. Keep churn unsplit. A small order-dependent change remains unresolved. Stop for review.

## P4L-C1a validation

[Reviewed](README.md#p4l-c1a-results). Historical protocol follows. The baseline restoration is complete.

**Baseline.** Follow the [selective R1a removal](implementation.md#p4l-c1a-implementation). Before changing Collider, verify the preserved P4L-1 OFF runner and source hashes in [row A](#p4l-r1d-validation) against the executable and R1a A JSON. Do not rebuild A. Confirm that the engine sources match `257929d6` and keep the accepted GameObject fields. Inspect the actual diff if anything differs. Never overwrite unrelated work.

**Type checks.** Use temporary translation units under `build/` with the applicable compiler includes and `-fsyntax-only`. Before the change, demonstrate that a direct Collider subtype can call the public base constructor and a BoxCollider subtype can assign the circle tag. Afterward test these separately. Adapt the first probe to the new signature and verify failure for private access, and the second for assignment to a const member. A constructor definition in an abstract subclass suffices. Remove obsolete override declarations from the probes. Compile a valid subclass as a positive control. Checking constructibility of the abstract base alone proves nothing.

**Behavior.** Rebuild Debug tests in `build/physics-test` and run the [P4L-1 test labels](#p4l-1-validation). Confirm the grid oracle and the [mixed publication failure and recovery tests](../../engine/tests/raycast_test.cpp) at one and six workers. Add a focused case in an existing fixture that attaches a real BoxCollider subclass via `addComponent(Component*)` alongside a CircleCollider. Verify both published shapes after movement, rotation, offsets and nonuniform scale. Exercise scratch reuse across shape types. Reuse existing rejection coverage. Compile and run the [consumer](../../engine/tests/consumer/main.cpp) against matching headers and library with the fixture assets. The add-subdirectory CTest alone only configures the project.

**Release.** Run the [three Release checks](#release-builds) in fresh `build/physics-p4l-c1a-after` (OFF) and `build/physics-p4l-c1a-diag` (ON) trees. Use a local layout probe for Collider, BoxCollider and CircleCollider (expected 216, 272 and 224 bytes, tag at 116 on this host). Avoid platform-specific assertions in tracked tests. Compare the OFF objects against P4L-1. Check both hot functions for tag branches, removal of shape vptr loads and indirect calls, helper inlining, residual calls and code size. Resolve any correctness failure before timing. If shape dispatch is still indirect, stop and report.

**One timer-off capture.** Use `build/physics-reports/P4L-C1a/` with a shared 50 MiB and 600 second budget. Preflight the wrapper offline against the saved [R1a](#p4l-r1a-validation) A files, adapting repetitions and indices in memory. Stop on first failure, retain partial evidence and diagnose without retrying.

1. Follow [P4L-1 steps 4–5](#p4l-1-validation) for dynamic, clusters and churn. Keep 65,536 bodies, 120 Hz, 144 warmup, 384 measured, six workers and CPUs 0,2,4,6,8,10. Override the schedule to `ABBA BAAB BAAB ABBA` per scene, 16 sequential processes per scene and 48 total. Use `--repetitions 8` and adjacent pair indices 0–7 within each scene. A is P4L-1, B is C1a OFF. Record commands, identities, timestamps, host state, logs and raw JSON. No simultaneous builds.
2. Require matching boundaries, settings, hardware, dependencies and all 16 counter series against A and the R1a A reference for each scene. Require matching physical states and full, timing-eligible samples. Infer ordinary and refresh groups only with verified schedule alignment. Keep churn unsplit.
3. Report complete-step means, absolute deltas, p95 and all four [block changes](#p4l-r1d-validation) per scene, including orientation sensitivity. Treat this as screening. A gain that survives both orientations without a material regression elsewhere merits separate mixed-shape and contact controls. Mixed-size clusters use circles throughout. Do not use them as a box/circle dispatch test. No additional captures or phase attribution in this task.

## P4L-C1b design

**[Reviewed](README.md#mixed-shape-dispatch-review).** Use one scratch source for two builds under `build/physics-p4l-c1b/`, leaving the runner catalog and both production builds alone. Keep the same compiler flags, Release mode, worker cap, no probes and no phase timings. A needs the **pre-dispatch** Collider, BoxCollider and CircleCollider headers at `257929d6` before the current includes and its own generated headers, library and runtime paths. B needs the matching C1a set at `3476e433`. Check include traces and hashes. Equal object sizes do not establish ABI compatibility.

| Build | Preserved library | SHA-256 |
|---|---|---|
| A | `build/physics-p4l-1-after/libplatformator.a` | `9a0714d46c19a7853e018d6a390e491b125cf20cf7e5719693427883a7c29a07` |
| B | `build/physics-p4l-c1a-after/libplatformator.a` | `59a490b40308e88a97279c6ff9c1e1e1e43430f6c38b3e200bf375dc2c5cc11b` |

1. Use [lanes](../../engine/src/benchmark/broadphaseworkload.h) with 65,536 objects. Start with 32,768 zero bytes for 32 × 32 boxes followed by 32,768 one bytes for circles of radius 16. Use standard SplitMix64 starting at `0x50344c433162` with increment before mixing and unsigned 64-bit wrap. For i descending from 65,535 to 1, swap i with `next() % (i + 1)`. Verify 32,893 changes across adjacent slots, first 16 bits `0110101010000100`, last 16 `1111101000010011`. This fixed mask is local to the fixture.
2. Match [createBenchmarkBody](../../engine/src/benchmark/benchmark_scenarios.cpp) order. Attach the awake dynamic body without gravity, set the starting pose, velocity and zero angular velocity, friction and restitution, then attach the collider. Keep all orientations and scales at defaults. Initial cell size must be 200. Use a zero-based global step across 144 warmup and 384 measured calls at 120 Hz. Include the reversal callback inside each timed simulation call. Use the layout velocity at each positive multiple of 48. Preallocate timings and write output after the loop.
3. Validate the measured workload separately from timing. Check actual shapes, grid, awake count, positions and zero contacts and candidates. The 384-step window spans four whole periods, so the final pose alone would also pass if the measured scene froze. In an untimed verification run check interior steps in both directions against `layout.body(i, completedSteps)`, verify the occupied-cell sequence and count actual envelope replacements against the saved P5-profile-65k lane schedule. Avoid full-scene validation scans between timed samples.
4. For zero-based global call `g >= 144`, compare the observed counters with P5-profile-65k at index `(g - 144) % 96`. Its 48-call warmup differs by exactly one period. C1b calls 144, 186, 192 and 197 map to reference indices 0, 42, 48 and 53. Use the global call for motion and the measured index for comparison.

   Expected refresh indices within each measured period are 0, 6, 12, 18, 24, 30, 36, 42, 53, 59, 65, 71, 77, 83, 89 and 95. Reversals are 0 and 48. Verify alignment before splitting. Report the complete window first. Use balanced four-process blocks as in C1a, retain all samples and compare only like-for-like A and B. Report uncertainty across orders and blocks. Treat small noisy differences as unresolved. A separate [many pyramids](#p4l-r1a-validation) contact control can follow review.

5. Preflight the analysis offline. Use one capture under `build/physics-reports/P4L-C1b/` with 16 fresh sequential timed processes in order `ABBA BAAB BAAB ABBA`, six workers on CPUs 0,2,4,6,8,10. Apply one 600 second and 50 MiB budget including verification, logs and raw samples. Record build identities, commands, affinity, timestamps, load and governor. Stop on failure or budget breach without retrying. For each block report the change in mean complete-step time as `100 × (mean of two B process means / mean of two A process means − 1)`. Include absolute changes, all four block values, medians by orientation and descriptive p95.

## P4L-C1c validation

**[Reviewed](README.md#p4l-c1c-results).** Historical protocol follows. Reuse the following `platformator_benchmark_runner` executables for `many_pyramids` only. Verify hashes before launch and source identities in each JSON.

| Build | Runner SHA-256 | Source SHA-256 |
|---|---|---|
| A · `build/physics-p4l-1-after` | `7dca936998256b2ffcd4c6dc829cae3396cd12cfecf2dc843764786fe8dfaa00` | `c521a2cd1549b40c03fb87aaa26361c0af75ba7accb70b1907064547d6d35d93` |
| B · `build/physics-p4l-c1a-after` | `e7500cfb3cb77a66bc54693af7f77168e710c15a241ce119ac05b7b30a79c4fe` | `beb81fa8332590e7f3ffaae7e12276f2eda45ad4b73b6b5c508a935b906e4588` |

1. Preflight [read_run](../../engine/benchmarks/benchmark_data.py) and the analysis offline using `build/physics-reports/P4L-R1a/many_pyramids-0-A.json` and synthetic records. Check six physical cores 0,2,4,6,8,10, each on `performance`. Avoid concurrent builds and local inference. Leave host settings alone.
2. Use one capture in `build/physics-reports/P4L-C1c/` with the [R1c eight-block order](#p4l-r1c-validation). Pin each of 32 sequential processes to the six CPUs. Pass `--scenario many_pyramids --workers 6 --dt 0.016666666666666666 --warmup-frames 5 --measure-frames 120 --repetitions 16 --run-index I --output PATH`. Both runs of adjacent pair I share the index (0–15). Keep raw samples, logs, commands, timestamps and host state. Apply one 600 second and 50 MiB budget. Stop on failure without retries.
3. Require six effective workers, probes and phase timers off, timing eligibility and 120 positive complete-step samples. Check settings, hardware, dependencies and timing boundaries across builds. Match all 16 counter series and all three physical boundary states across runs and against the R1a A reference. Expect 22,000 awake dynamic bodies, 20 static bodies, 58,000 candidates and 47,377–49,578 active contacts over the measured steps.
4. Use mean complete-step time per process. For each block compute `100 × (mean of two B means / mean of two A means − 1)`. Report all eight differences in percent and µs, direction counts, median, orientation medians, leave-one-block-out sensitivity, launch drift and descriptive nearest-rank p95. Flag any repeatable contact slowdown and any order dependence. Stop for review before accepting or reverting dispatch.

## P4L-R1d validation

[Reviewed](README.md#p4l-r1d-results). Historical protocol follows.

**Smash only.** Reuse the two preserved [R1a](README.md#p4l-r1a-results) Release builds. Check these identities against the original capture and SHA-256 the executables before launch. Each executable is named `platformator_benchmark_runner`.

| Build | Runner SHA-256 | Source SHA-256 |
|---|---|---|
| A · `build/physics-p4l-1-after` | `7dca936998256b2ffcd4c6dc829cae3396cd12cfecf2dc843764786fe8dfaa00` | `c521a2cd1549b40c03fb87aaa26361c0af75ba7accb70b1907064547d6d35d93` |
| B · `build/physics-p4l-r1a-after` | `c7abacc96b6865f82cdcd266f91d054edfb0b2d08032ccd04e9ee1d3323c4975` | `e91b9bdb26361bb595736ab875ee58b85e0d9bb267465e9509d7a78f9b0d8f32` |

1. Preflight the wrapper and analysis offline using synthetic records or copies in memory. Use [read_run](../../engine/benchmarks/benchmark_data.py) with step samples. Check scenario-specific fields against the [runner](../../engine/src/benchmark/benchmark_runner.cpp). Do not run the Box2D comparison tool.
2. One capture at `build/physics-reports/P4L-R1d/`. Use the [R1c block schedule](#p4l-r1c-validation) and CPUs 0,2,4,6,8,10. Run 32 fresh sequential processes under one 50 MiB and 600 second budget. Record identities, commands, timestamps, affinity, load, governor, logs and raw JSON. Stop at first failure or budget breach, retain partial results and diagnose. No retries.
3. Pass `--scenario smash --workers 6 --dt 0.016666666666666666 --warmup-frames 70 --measure-frames 60 --repetitions 16 --run-index I --output PATH`. I is the zero-based adjacent pair index (0–15) shared by A and B. Use unique paths. Keep sleeping enabled, rendering off and phase timings and probes off. Require timing eligibility, six effective workers and 60 positive complete-step samples.
4. Match machine, dependencies, timing boundaries, resolved settings, all 16 per-step counter series and all physical boundary states across runs. Expect 9,601 dynamic bodies, zero static bodies and one awake projectile at `scene_start_state`. The [runner](../../engine/src/benchmark/benchmark_runner.cpp) records `initial_state` after warmup and `physical_invariants` after measurement. Report awake count at these boundaries, measured awake and active contact ranges, and enter and exit totals. These counters do not count solver graph operations.
5. The primary metric is the mean of 60 complete steps per process. Apply the R1c block comparison to those means. Report all eight changes, absolute differences, median, signs, orientation medians, leave-one-block-out range and descriptive p95. Compare adjacent launch positions. Keep the entire impact window and do not pool with other scenes. Assess whether both orientations support a penalty similar to [R1c](README.md#p4l-r1c-results). Report uncertainty and stop for the layout decision.

## P4L-R1c validation

[Reviewed](README.md#p4l-r1c-results). Historical protocol follows.

The [original capture](README.md#p4l-r1b-results) completed successfully but left a strong launch-order effect. Use one longer comparison with the same two executables from `build/physics-p4l-r1b/`. Verify SHA-256 before launch.

| Role | File | SHA-256 |
|---|---|---|
| A · P4L-1 | `sleep-bench-A` | `bc38215413a710437d8d29b0e524658b2f2581b3d35a7565c2d62cac71272787` |
| B · P4L-R1a | `sleep-bench-B` | `77f0d7579368da93ebb8ec01e090deec4286acbef9fe13225c65bacce177034d` |

1. Keep the [sleep control](#p4l-r1b-validation) geometry, validation, six-worker limit and timing boundaries. Use `--warmup-cycles 32 --measured-cycles 128 --raw-output <unique-path>`. Preflight the wrapper offline with synthetic 4,096-sample data. Update both the JSON expectations and the final log check. Match all 12 verification lines, the final state, run identity and sample count per process.
2. Use eight four-process blocks in this fixed order, `ABBA BAAB BAAB ABBA BAAB ABBA ABBA BAAB`. Run sequentially on the same CPUs 0,2,4,6,8,10, with no concurrent builds. Each build appears once in each half of each block, balancing a linear drift by launch position. Keep both orientations to check nonlinear drift. Record launch sequence, monotonic start and end times, load and governor. Do not cherry-pick runs or introduce selective pauses.
3. One capture under `build/physics-reports/P4L-R1c/`, sharing 50 MiB and 600 seconds across all 32 processes. Preserve the earlier capture separately. Stop on any failure including wrapper errors or a budget breach, retain partial output and diagnose. No retries.
4. Primary metric is mean complete-cycle time per process. Sum each group of 32 consecutive raw step durations, then average the 128 sums. Within each block calculate `100 × (mean of two B means / mean of two A means − 1)`. Report all eight changes, their median, range, direction counts, ABBA and BAAB medians and leave-one-block-out sensitivity. Treat blocks as the replication unit. Also show first versus second position within adjacent pairs and four successive 32-cycle windows per process as drift checks.
5. Report wake, quiet, sleep and idle as in P4L-R1b. Include absolute changes and descriptive p95s. Check whether any cycle or transition penalty recurs across both orientations. If order still determines the conclusion, mark it unresolved and stop for review. Do not pool captures or launch further runs.

## P4L-R1b validation

[Reviewed](README.md#p4l-r1b-results). Historical protocol follows.

**One standalone sleep control.** The [correctness fixture](README.md#p4l-r1a-results) and compiler argument arrays are in `build/physics-p4l-r-review/{sleep_check.cpp,compile-A.json,compile-B.json}`. The original fixture SHA-256 is `07324a867cf3eccfd81291705da18c083c7add1ec325fe0c43104b25c1398470`. Use a scratch copy in `build/physics-p4l-r1b/`. Each JSON file is an argv list. Change only the fixture source and executable output paths for the two builds. Keep the matching generated includes, flags, library and runtime paths. Verify the following identities first.

| Role | Release library | SHA-256 | Rigidbody header SHA-256 prefix |
|---|---|---|---|
| A · P4L-1 | `build/physics-p4l-1-after/libplatformator.a` | `9a0714d46c19a7853e018d6a390e491b125cf20cf7e5719693427883a7c29a07` | `e458f8540ac57126` |
| B · P4L-R1a | `build/physics-p4l-r1a-after/libplatformator.a` | `7bc5fbee77eef7d9be2298866ab3095ceac902568bc0dddae7b56d975fce4d6f` | `c3defa63342fd1ec` |

A uses the `baseline/include` overlay in the review directory, containing the committed Rigidbody header from `257929d6`. B uses the working header. Both use the accepted GameObject. Verify actual header selection via compiler trace or dependencies. Both Rigidbody sizes are 136, so size alone cannot identify the ABI. Preserve both engine builds.

1. Use a single fixture source for both binaries. Keep the 2,048 independent four-body chains, zero gravity, 16-unit boxes, 1/256 overlap, 120 Hz and six-worker limit. In each process run the three existing untimed verification cycles first. Check exact timers, sleep flags, 6,144 active contacts throughout and solver membership of 6,144 for steps 1–30 and zero for steps 31–32. Finish asleep. Do not reset timers manually.
2. Run four further warmup cycles then 32 measured cycles of 32 steps each. Every cycle starts asleep. Wake all bodies via the existing pre-physics callback on step 1. Time the complete simulation call including that callback with a steady clock. Use normal simulation for steps 2–32. Preallocate the 1,024 raw nanosecond samples. No logging, validation scans or extra state reads during measured cycles. Verify final sleeping state, reset timers, contact count and zero solver membership after timing.
3. One capture in `build/physics-reports/P4L-R1b/`, six process pairs AB BA BA AB AB BA on CPUs 0,2,4,6,8,10 if available. Share 50 MiB and 600 seconds across all 12 processes. Preflight the parser on synthetic data. Record commands, identities, affinity, load, verification and raw samples. Stop on any failure including wrapper errors, preserve results and diagnose. No retries.
4. Compare total cost per 32-step cycle and report wake/re-entry (1), quiet solve (2–30), sleep/removal (31) and sleeping idle (32) separately. Include absolute µs, paired mean and p95 changes, faster counts, ranges and AB/BA sensitivity. Calculate per process first. Tail estimates from 32 transitions are descriptive. Report idle costs in absolute units. These synchronous transitions stress the engine. They cannot estimate typical game frequency or isolate graph coloring from the rest of a step. Stop for review.

## P4L-R1a validation

[Reviewed](README.md#p4l-r1a-results). Historical protocol follows.

1. A is the accepted GameObject reorder at `build/physics-p4l-1-after/platformator_benchmark_runner` (formerly B in [P4L-2](#p4l-2-validation)). Verify executable SHA-256 `7dca936998256b2ffcd4c6dc829cae3396cd12cfecf2dc843764786fe8dfaa00` and source SHA-256 `c521a2cd1549b40c03fb87aaa26361c0af75ba7accb70b1907064547d6d35d93`. Preserve the tree. The accepted GameObject files may still be uncommitted. Verify `gameobject.h` and `gameobject.cpp` SHA-256 prefixes `34fc113c52dca594` and `aa11e3d146b2d7f0` before and after the trial.
2. Follow the [exact order](implementation.md#larger-experiments). Rebuild Debug consumers and run [P4L-1 step 3](#p4l-1-validation) using fresh Release directories `build/physics-p4l-r1a-after` (OFF) and `build/physics-p4l-r1a-diag` (ON). Check initializer order, one/six-worker bookkeeping, sleep thresholds, timers, island wake, solver determinism, graph changes, scene and template tests. Run `git diff --check`. Verify the Release layout outside tracked code. Expect size 136, alignment 8 and offsets in declaration order of 60, 64, 68, 76, 80, 88, 92, 93, 94, 95, 96, 104, 108, 112, 116, 120, 124, 128, 132. Inspect optimized `integrateDynamicBody` for whether the empty-index check precedes the load of `activeBodyIndex`. Report any differences from the model.
3. Before capture, test wrapper parsing and checks offline against P4L-1 B JSON for the three broad-phase scenes and P4L-2 B JSON for pyramids. Use explicit file paths. One timer-off capture in `build/physics-reports/P4L-R1a/`, A as above and B the new OFF runner. Use six physical cores (0,2,4,6,8,10 if available), six workers and six pairs per scene in AB BA BA AB AB BA order. All 48 processes share 50 MiB and 600 seconds. A wrapper failure also ends the capture. Retain and diagnose partial results, including any successful runner output. Stop for review even if only unstarted processes remain.
4. Repeat [P4L-1 steps 4–6](#p4l-1-validation) for the three 65,536-body workloads at 120 Hz, 144 warmup + 384 measured. Include just the [P4L-2 contact control](#p4l-2-validation) at 60 Hz, 5 warmup + 120 measured. Use this task's builds, output directory and shared limits. Match each scene's parameters, counters and boundary state between builds and against its accepted reference. Keep all raw samples and calculate process-level effects. No per-enqueue estimates or phase captures.
5. Report the paired medians, p95s, absolute differences, individual pairs and order sensitivity. Flag any repeatable contact penalty. A broad-phase win requires separate consideration of graph insertion and sleep transitions before adoption. Stop without rollback or tuning.

## P4L-2 validation

[Reviewed](README.md#p4l-2-results). Historical protocol follows.

Use the preserved timer-off builds from [P4L-1](README.md#p4l-1-results). Verify identities before capture. Do not rebuild either tree. Both use GNU 16.2.1 Release, work probes and phase timings off.

| Build | Runner SHA-256 | libplatformator.a SHA-256 |
|---|---|---|
| A · `build/physics-p5c-after` | `6dbd116efcfbc574edfeb5162db24a4a6644ef030bde56a46c08663902b1e98f` | `4c5162170ff6e073c8ff8dacb9a5aee5995d52742ca6628bb10cff30e41894aa` |
| B · `build/physics-p4l-1-after` | `7dca936998256b2ffcd4c6dc829cae3396cd12cfecf2dc843764786fe8dfaa00` | `9a0714d46c19a7853e018d6a390e491b125cf20cf7e5719693427883a7c29a07` |

**Hierarchy preparation.** The local scratch source is `build/physics-p4l-h-review/hierarchy_regression_control.cpp` (SHA-256 `688b962194692f2e1e5224ff565d94425ae671182085aafebb12b1c1fb0cc7ce`). In a new scratch build directory under `build/`, use one copy for both consumers. Add only raw sample output after measurement, in original order with units and sufficient precision. The two microsecond vectors are available before summary printing. Keep the workload, verification and timer boundaries intact. No CMake, production or tracked file edits.

- Use the matching compile and link settings for each tree's `platformator_benchmark_contract_test` from compile_commands.json and Ninja commands. Add `engine/tests` to the includes. Use C++20, Release, work probes off and the corresponding library paths. Avoid linking the benchmark test object itself.
- A needs `build/physics-p4l-h-review/p5c/include` **first** on its include path. Its `platformator/gameobject.h` matches `git show 1b92406b:engine/include/platformator/gameobject.h`. B uses the current project include path. Verify actual header selection and sizes (264 and 256 respectively) at compile time in scratch. Use separate outputs. Record source and binary hashes and exact commands.

**One paired capture.** Use `build/physics-reports/P4L-2/` with a shared 600 s and 50 MiB limit across all 36 processes. Pin to physical CPUs 0,2,4,6,8,10 if available, record host state and use six workers on the standard runners. For each row use six fresh process pairs, AB BA BA AB AB BA, where A/B always denote builds. Stop on first failure or budget breach, keep partial evidence and diagnose. No automatic retries.

| Control | Workload per process | Checks and metrics |
|---|---|---|
| [Hierarchy](#hierarchy-control-design) | `--warmup-pairs 64 --measured-pairs 512` at 120 Hz | Report root and sibling samples separately. Require 512 of each, successful final position validation and normal exit. The fixture has no worker argument. |
| Contact | `many_pyramids` at 60 Hz, 5 warmup + 120 measured | Check 22,000 awake dynamic bodies, 20 static bodies, active contacts, matching boundary state and counters. Compare complete steps. This longer window differs from the thesis. |
| Textured rendering | `render_culling --render-profile moving_sprites --sprite-count 16384` at 120 Hz, 90 warmup + 360 measured | Use [SDL_ENV](../../engine/benchmarks/benchmark_data.py). Check hidden 640 × 360 software renderer, VSync off, same texture hash, linear culling, 90-step sprite period and complete samples. Report simulation and render separately. |

Use the standard runner's `--scenario` argument and [read_run](../../engine/benchmarks/benchmark_data.py) for both engine scenarios. Verify timing eligibility, source identities against P4L-1, parameters, counters across builds and repetitions, and sample counts per scope. Render calls are outside the complete simulation step. For hierarchy record both batches per process before calculating paired changes. Report absolute process means and nearest-rank p95s, paired percentages, medians, faster counts, AB/BA sensitivity and ranges. Treat processes as the replication unit. Flag consistent slowdowns and order-sensitive results separately. Stop for review before adoption or rollback.

## P4L-1 validation

[Reviewed](README.md#p4l-1-results). Historical protocol follows.

1. Confirm the production files match `1b92406b` and verify the [P5c timer-off runner](#p5c-validation) before edits. Preserve its build tree, including the static library. Use the matching committed header for any later baseline consumer. Never link a consumer built with the new header against the old library or vice versa.
2. Apply the [field order](implementation.md#larger-experiments). Check the two-file production diff, initializer order, `git diff --check` and the Release layout with a temporary compiler probe outside tracked files. Expect size 256 and alignment 8 on this host, with worldDirty 33, worldPosition 48, position 64, children 72, parent 96, transformQueueIndex 104, components 112, collider slot 136, transformStamp 168, tag 192 and name 224.
3. Rebuild Debug consumers in `build/physics-test` and run CTest with `-L '^(physics|rendering|scene|template|lifecycle|reference)$' --no-tests=error --output-on-failure`. Confirm the hierarchy test and grid oracle at one and six workers where supported. Run the [Release checks](#release-builds) in fresh `build/physics-p4l-1-after` (OFF) and `build/physics-p4l-1-diag` (ON) trees. Resolve any correctness or ABI mismatch before timing.
4. One timer-off comparison in `build/physics-reports/P4L-1/`. A is the preserved P5c runner, B is the new OFF runner. Use the [paired method](#one-paired-capture-and-review) with **65,536** bodies each for `broad_phase_dynamic`, `broad_phase_clusters` and `broad_phase_churn`, six physical cores (0,2,4,6,8,10 if available), six workers, 120 Hz, **144 warmup + 384 measured**, six pairs per scene in order AB BA BA AB AB BA. Update every argument and reader expectation. All 36 processes share 50 MiB and 600 seconds. Check the wrapper's inputs before launch. Stop on the first failure or budget breach, preserving partial results.
5. Verify identities, matching settings, complete samples and identical per-step counters across A/B and repetitions within each scene. Expect 65,536 awake bodies and syncs, zero contacts, zero lane and churn candidates, and 655 adds and removals per churn step. Check lanes and clusters against four repetitions of the [65k diagnostic](#large-world-validation) counters before inferring ordinary and refresh steps. Leave churn unsplit.
6. Report complete-step means and p95s, all paired changes, medians, absolute times, ranges, ratios of means and AB/BA sensitivity. Include the inferred splits separately. Skip per-enqueue normalization. Advance to a separate control comparison only if at least one workload shows a repeatable complete-step gain and none shows a material regression. Flag mixed or order-dependent results for review. Preserve both builds and stop without rollback, diagnostic captures or extra runs.

The separate controls are covered by [P4L-2](#p4l-2-validation).

## P4L-0 validation

[Reviewed](README.md#p4l-0-results). Historical protocol follows.

1. Review the grid diff against `1b92406b`. The reviewed trial has Git blob prefixes `dded2eff` for grid.h and `3485e06a` for grid.cpp. Remove only the staging changes. Preserve any other edits. Keep `runCachedCellSyncBatchTest` including steps 4–5, updating comments that refer to the removed command representation. Rebuild all affected Debug physics targets on P5c and run the physics suite, including the one/six-worker oracle. Stop on unresolved failure.
2. Use a dedicated Release build under `build/`. Reuse the [runner](../../engine/src/benchmark/benchmark_runner.cpp) and real scenario creation path. Collect one snapshot after the last step, outside timed regions, before teardown. A temporary local hook is fine. Keep all public headers, benchmark schema, allocator and prior runners intact. Remove temporary edits afterward.
3. One capture at `build/physics-reports/P4L-0/`, three fresh processes total, one each for lanes, clusters and churn, 65,536 bodies, six physical cores, 120 Hz, 48 warmup and 96 measured steps. Use the shared 50 MiB and 600 second limits. Record configuration, identities, commands, standard run samples and compact summaries. No additional performance or PMU runs. Validate awake body counts and standard counters against the corresponding P5c thesis runs. Check churn's logical slot order separately from actual traversal order.
4. Report base addresses modulo 64 as histograms for GameObject, Rigidbody and the concrete collider, plus stride distributions and the fraction of object triples sharing a 4 KiB virtual page. Use integer addresses for deltas between unrelated allocations. Inspect awake-body order where accessible. Label scenario-slot order explicitly if used as a proxy. Count distinct 64-byte lines and 4 KiB virtual pages covering each modeled field span, including fields crossing boundaries. Give both per-object means and unique totals per pass. Avoid retaining raw addresses. Process-wide huge-page totals cannot establish object-specific backing.
5. Compare current GameObject with [both candidate layouts](README.md#field-layout-candidates). For translated isolated roots model position, world position, worldDirty, parent, queue index, children begin/end and the collider slot. Geometry uses world position and scale plus sine and cosine for boxes. For hypothetical ancestor traversal model parent, queue index and transform stamp. Keep this separate from actual flat workload activity. Report limitations, recommend one layout and stop for review. Check `git diff --check` and restoration of temporary files.

## Hierarchy control design

Use [the existing hierarchy test](../../engine/tests/transform_hierarchy_test.cpp) for collider publication and parenting correctness. For a separate transform control, build 1,024 identical trees of eight nodes in a chain including the root, with eight sibling leaves attached to the last node (16,384 objects). Omit components to isolate transform work. Settle setup, then alternate two batches via `simulateFrameWithCustomCallback`. Use exactly representable local increments and avoid position reads during a batch.

- Edit each root first and then one leaf per tree. Expect 17 dirty visits and 16 synchronized nodes per tree. [Ancestor filtering](../../engine/src/core/gamemanagermutations.cpp) finds the queued root and returns before writing clean stamps.
- Edit all eight leaves per tree with no queued ancestor. Expect eight dirty visits and eight synchronized nodes per tree. The first sibling walks and stamps the clean chain. Subsequent siblings can reuse the stamp.

Verify counts with work probes in a correctness build, plus independent expected world positions. Public position reads can resolve dirty caches. Visit totals alone cannot prove stamp reuse. Check that path separately in a scratch fixture if needed. Any later timing should cover the entire callback and simulation step with probes off, reporting each batch separately. Keep the control outside standard benchmark schemas.

## P5d-2 validation

[Rejected](README.md#p5d-2-results). Historical protocol follows.

1. Verify the [preserved P5c timer-off runner](#p5c-validation) before editing. Retain the corrected [cached-cell fixture](#p5d-1-review). Check interleaved cached syncs and range changes, consecutive range records, trailing syncs, all-sync and empty chunks, and reuse after a larger batch. Extend the existing test only where needed. Cover one and six workers, unchanged-range witnesses, exact ordered events, filter edits, retirement, reactivation and invalid projection recovery.
2. Rebuild affected Debug targets and run the full physics suite. Use the [Release checks](#release-builds) in fresh `build/physics-p5d-2-diag` and `build/physics-p5d-2-after` trees. Run `git diff --check`. Confirm the optimized sync loop reads the staged pointers without rereading collider state. Stop before timing on unresolved failure.
3. Repeat [P5d-1 validation steps 3–4](#p5d-1-validation) once with A = preserved P5c and B = P5d-2. Use only `build/physics-reports/P5d-2/`, with all 36 processes sharing 50 MiB and 600 seconds. No additional diagnostic capture. Stop on the first failure or budget breach and retain partial output.
4. Compare complete-step mean and p95, ordinary and refresh splits, both process orders and the mixed control. Keep the revision only if the cluster improvement repeats without material lane or mixed regression. If inconclusive, prefer P5c. Preserve the uncommitted trial and corrected test for review.

## P5d-1 review

[Completed](README.md#p5d-1-attribution). Historical protocol follows.

Correct only `runCachedCellSyncBatchTest` in [grid_pairs_test.cpp](../../engine/tests/grid_pairs_test.cpp). Keep the oracle and ordered comparison at one and six workers. The following geometry exercised the intended paths in an isolated Debug check.

| Fixture | Box dimensions | Shared center X | Fixed A center Y | B center Y before → after |
|---|---|---:|---:|---|
| Two-cell create | 10 × 10 | 200 | 50 | 66 → 58 |
| Two-cell drop | 10 × 10 | 200 | 90 | 98 → 106 |
| Four-cell create | 500 × 10 | 400 | 130 | 146 → 138 |
| Four-cell drop | 500 × 10 | 400 | 170 | 178 → 186 |

- Move along Y while spanning multiple columns. Restore both two-cell B endpoints to their initial positions in step 2. Check **moving** endpoints before and after for unchanged exact ranges, expected cell counts and changed fat bounds. Verify the expected 1, 2 and 4 witnesses on creation and before removal, absence afterward, and reversal in step 2. Keep the single-cell fixtures.
- Use 520 singletons starting at x = 1100 + 400i, y = 50. Keep the other groups. Place step 3 event pairs at x = 2100 + 400i and x + 13, y = 2700. Preserve the motion. Ensure the singleton count alone crosses `GRID_GEOMETRY_PREP_PARALLEL_THRESHOLD`. Scratch runs saw 774, 34 and 540 changes. Check step 3 moved ranges and verify exactly the expected 20 distinct `COLLISION_ENTER` pairs, reject unknown endpoints, and retain raw sequence order across worker counts. Follow `runParallelPairOwnershipOrderTest`. No permanent instrumentation. Rebuild Debug physics targets, run the physics suite and `git diff --check`. Stop on unresolved failure.
- After correctness passes, compare existing Release diagnostic binaries. A is the [P5c diagnostic runner](#large-world-validation). B is `build/physics-p5d-1-diag/platformator_benchmark_runner`, executable SHA-256 `816b6b43db6343b5eefce56134c76b6bba552573c5af17385bbb84e9e13b2345`, source SHA-256 `1b51a07354d23752c2d7999c8b2ef85a9d7ec46525b10ae94ba1b5be2cf101f3`. Verify both identities. Preserve all runner builds. Adapt the [focused capture](#focused-capture) to allow two phase-enabled diagnostic runners. Use one `build/physics-reports/P5d-1-diag/` directory, 65,536 bodies, lanes and clusters only, six physical cores, 120 Hz, 48 warmup and 96 measured, three pairs per scene (AB BA AB for lanes, BA AB BA for clusters). All 12 processes share 50 MiB and 600 seconds. Stop on first failure or breach and retain partial output.
- Match standard counters against each other and P5-profile-65k. Verify replacement schedules, dirty cells, membership operations, promotions and witness counts. Use actual refresh indices. Report paired absolute phase differences on ordinary and refresh steps, including publication, structure, their sum, cell processing, reduction, reclamation, pair queue, sleep and unaccounted broad-phase time. Include process ranges and reversal sensitivity. Keep nested scopes separate. Attribute only repeatable differences. Timer-off results govern acceptance. Stop for review.

## P5d-1 validation

[Reviewed](README.md#p5d-1-results). Historical protocol follows.

1. Before edits verify the [preserved timer-off P5c runner](#p5c-validation). Keep all previous builds intact. Start with focused Debug grid coverage on P5c. Reuse existing tests where sufficient. Exercise fat-bound replacements creating and removing witnesses while the cached cell range stays fixed, including multiple cells. Mix with migrations, additions, filter changes, uncached ranges and retirement or reactivation. Check ordered events, oracle results, stale scratch reuse and recovery after invalid projection. Use one and six workers where available and cross the parallel geometry threshold.
2. After [P5d-1](implementation.md#p5d-1--cached-cell-syncs), rebuild affected Debug targets, run the full physics suite including raycasts and P1, run [Release checks](#release-builds) in fresh `build/physics-p5d-1-diag` and `build/physics-p5d-1-after` and run `git diff --check`. Verify the cached branch in optimized code. Stop on correctness failure before measuring.
3. One timer-off comparison in `build/physics-reports/P5d-1/` with A = preserved P5c and B = P5d-1. Use the [paired method](#one-paired-capture-and-review) with these overrides. Run lanes and clusters at **65,536** bodies and `broad_phase_clusters_mixed` at **16,384** as the partial-refresh control. Six physical cores, six workers, 120 Hz, **144 warmup + 384 measured**, six pairs per scene in order AB BA BA AB AB BA. Update every argument and expectation per scene. All 36 processes share one 50 MiB and 600 second budget. Stop on the first failure, retain output and do not retry.
4. Validate identical standard counters per step across A/B and repetitions, full awake and sync counts, zero contacts and zero lane candidates. Check the 65k counters against the diagnostic schedules (144 warmup advances one extra 96-step cycle). Only infer ordinary and full-refresh groups if the alignment holds. Keep the mixed control separate. Report every paired mean and p95 change, absolute times, medians, ratios of means, ranges and order sensitivity. Give the 65k refresh and ordinary splits and complete-step results. Do not subtract diagnostic times from timer-off measurements. Prefer P5c if refresh improvements fail to repeat, the whole-step tradeoff is poor, or any workload regresses materially. Stop for review without additional captures or rollback.

## Large-world validation

[Reviewed](README.md#p5-profile-65k-results). Historical protocol follows.

1. Verify the preserved Release runner `build/physics-p5c-diag/platformator_benchmark_runner` before capturing. Executable SHA-256 `bfbe853a1e3471dce73fd1adc094ff94210d8ad07ffcba293493cc97c0d7c138`. The precommit build records dirty `f83785f5` with source SHA-256 `1d13297be8200524753e8472a4cafe9bedc8530d1ecbb42c85e7c247589da177`, matching the accepted P5c source. Leave the build untouched.
2. Adapt the [focused capture](#focused-capture) with `MODE=diagnostic`, `trees = {"D": "p5c-diag"}`, report `build/physics-reports/P5-profile-65k/` and **65,536** in every count argument and expectation. Use six physical cores (0,2,4,6,8,10 if available), six workers, 120 Hz, 48 warmup and 96 measured steps, three processes each for lanes and clusters. One shared 50 MiB and 600 second limit. Record load, affinity and governor. Preserve partial output and stop even on a failure before the first sample.
3. Compare per-step counters against the corresponding Platformator runs in `build/diplomski-compare-1b92406b/broad/raw/<scenario>/65536/`. Check phase timings enabled, 65,536 awake bodies, zero contacts, zero lane candidates and consistent counters. Use actual replacement counts to verify the [inferred schedules](README.md#thesis-rerun-at-1b92406b). Explain discrepancies before interpreting timings.
4. Report the [requested phase breakdown](implementation.md#large-world-profile) and one proposed next experiment. Keep timing conclusions separate from the timer-off rerun. No source changes, additional captures or rebuilds.

## P8a validation

[Reviewed](README.md#p8a-results). Historical protocol follows.

Use the [Swarm Relay smoke path](../../examples/swarm_relay/README.md) and the accepted local P5c sources. The [example build](../../examples/swarm_relay/CMakeLists.txt) can choose an installed SDK. Verify the actual engine input, using `-DCMAKE_DISABLE_FIND_PACKAGE_Platformator=ON` for a dedicated source build if appropriate. Keep temporary instrumentation in a dedicated build or restore only your own edits. No permanent API, CLI or benchmark schema change.

1. Use one Release diagnostic binary. Select widths before pilot attachment, leaving the default path untouched. Log the first automatic sizing batch and actual selected width. Use fresh processes, the same CPU affinity, hidden software renderer, fixed input and existing seed `0xb11d5u`. Keep the game in Playing mode. No live resizing.
2. Run default Wave 1 once to check startup. For a synthetic Wave 5 start, set the wave index after HUD reset and use it for initial drone activation. Verify 640 active drones, 84 sparks and one pilot immediately after reset. Preserve normal movement, contacts and respawns. This is a controlled late-wave setup, not a complete playthrough.
3. Compare Wave 5 in three rounds with width orders `default / 13 / 5`, `13 / 5 / default`, `5 / default / 13`. Use 192 fixed steps per process at 120 Hz, 48 warmup and 144 measured. The short window avoids a long inactive tail after game over. Check mode and activity. One capture in `build/physics-reports/P8a/`, ten processes total under one 50 MiB and 600 second budget. Stop on failure or breach.
4. Record active counts, occupied cells and typical and peak membership, dirty cells, cell adds, removals and syncs, candidates and contacts. Sample expensive occupancy statistics outside timed regions. Time physics separately from rendering, including structural processing and cell work where feasible. Preserve compact raw timings and report per-process means, p95s and absolute differences. Treat timings as exploratory.
5. Compare equivalent gameplay across widths using deterministic event and state summaries (logical IDs, poses, active flags, score, hull, charge and wave). Grid memberships and witness counts may legitimately differ. Investigate divergence before interpreting timings. Recommend whether to trial a startup option and which width merits a separate test. Stop for review.

## P5c validation

Accepted [P5c](README.md#p5c-results) timer-off baseline at `build/physics-p5c-after/platformator_benchmark_runner`. Source SHA-256 `1d13297be8200524753e8472a4cafe9bedc8530d1ecbb42c85e7c247589da177`, executable SHA-256 `6dbd116efcfbc574edfeb5162db24a4a6644ef030bde56a46c08663902b1e98f`. Historical protocol follows.

1. Before production edits, verify the [B1 timer-off runner](#p4a-2b-fix). Never rebuild its tree. Add focused coverage in [physics bookkeeping](../../engine/tests/physics_bookkeeping_test.cpp) and run it on B1. Use isolated gravity-free dynamic bodies at one and six workers where available. Verify an already-zero timer during repeated fast motion, a positive timer immediately before a linear or angular reset, exact quiet thresholds, renewed quiet accumulation through sleep and subsequent wake. Include a moving body below the threshold. Keep existing island, moving kinematic and membership tests.
2. Apply [P5c](implementation.md#p5c--sleep-timer-resets). Rebuild and run Debug physics and rendering and the [Release checks](#release-builds) in fresh `build/physics-p5c-diag` and `build/physics-p5c-after` trees. Run `git diff --check`. Inspect optimized code for the avoided call and store and any added loads or branches. No new counter or diagnostic capture.
3. Follow the [paired protocol](#one-paired-capture-and-review) with A = preserved B1 and B = timer-off P5c. Use one shared `build/physics-reports/P5c/` capture for lanes and clusters. Keep all 24 processes, original limits, six-pair order and per-step checks. Report absolute µs/step, paired mean and p95 changes, ratios of means, order sensitivity and ranges. Omit the older per-enqueue metric. Judge the full-step effect. Prefer B1 if inconclusive or materially slower on either workload. Stop for review.

## P5a-1 validation

Historical protocol for the rejected on-demand corner experiment.

1. Follow the [B1 restoration instructions](implementation.md#current-assignment) and verify [both B1 hashes](#p4a-2b-fix). Never rebuild the B1 runner. Add a test against the old corner formulas before changing box storage. Use independent expected values, including signed tangents, endpoint order, edge IDs and contact features. An edge computed from the same new helper as the expected corners is insufficient. Exercise rotation, scale, offset, large coordinates, repeated translation, deferred edits, rejected projection and retry. Reuse existing tests where applicable.
2. After [P5a-1](history.md#p5a-1-on-demand-box-corners), verify the public return type, all callers, actual object and staging sizes and generated code for the edge path. Build the affected Debug targets and run the physics and rendering suites with one and six worker fixture coverage. Run the [Release checks](#release-builds) in fresh `build/physics-p5a-1-diag` and `build/physics-p5a-1-after` trees and run `git diff --check`.
3. After correctness passes, use **one** timer-off capture in `build/physics-reports/P5a-1/` with A = preserved B1 and B = P5a-1. Follow the [paired protocol](#one-paired-capture-and-review) for affinity, warmup, samples, six-pair order, analysis and shared limits. Replace clusters with the box control below. Total 24 processes, 50 MiB and 600 seconds. Compare identical per-step counters and parameters across builds within each workload. Adapt runner arguments and reader expectations to each scene.

| Headless scenario | Population option | Required checks |
|---|---|---|
| `broad_phase_dynamic` | `--broad-count 16384` | 16,384 objects, awake bodies and syncs per step, zero candidates and contacts |
| `narrow_phase` | `--narrow-count 64` | 256 boxes in four groups. Verify active contacts and repeated geometry evaluations throughout measurement. Report their ranges. Lane-specific counter requirements and per-enqueue normalization do not apply. |

Report mean and p95 changes and sensitivity to ordering for each scene. Compare full-step costs. Watch for contact regressions, including tail time. Prefer B1 if lane gains are inconclusive or contact cost rises materially. Preserve the evidence and stop for review.

## Post-P5a-1 diagnostics

Completed as [P5-profile](README.md#why-try-p5c-first). Historical protocol only.

Use the existing Release runner `build/physics-p4a-2b-diag/platformator_benchmark_runner` with phase timings enabled. Verify the source SHA-256 `04e7971e705a6b3f11aafa080c2ad024ea67c57afd66e31f44d6fd156a160058` and executable SHA-256 `624df72ca3c20b1f6a44cdaf39fb4ecd931bfb4b9db260cee2a890123a3fcc5e`. This build predates the B1 commit and its source manifest matches the accepted timer-off build. Preserve all runners. Use existing instrumentation.

1. Adapt the [focused capture](#focused-capture) for diagnostic mode with the matching tree and a single new `build/physics-reports/P5-profile/` directory. Use lanes and clusters, six physical cores, 16,384 bodies, 120 Hz, 48 warmup and 96 measured steps, three processes each. Share the 50 MiB and 600 second budget across all six. Record affinity, load and governor.
2. Validate per-step counters within each scenario, including 16,384 awake bodies and syncs, zero contacts and zero lane candidates. Group by actual fat-bound replacements (none, some, all). Report counts, process ranges, pooled µs/step and shares of complete-step time for movement, movement publication, preparation, geometry publication, structure, cells, reduction, pair queue, narrow phase and sleep. Keep nested stages separate. Report `move_publish_ns` inside `move_ns`.
3. Rank one next experiment and state what the timers cannot distinguish. Use timer-off paired comparisons for performance decisions. Stop before editing production code.

## P4a-2c validation

Historical protocol for the rejected C1 experiment.

1. Verify and preserve the [B1 runner](#p4a-2b-fix) and P4a-2b report. Before changing production code, run the new [queue recovery tests](#queue-recovery-tests) against B1 in Debug. Use a direct physics step for the check before cleanup and a normal frame for the AfterStep and idle-registration scenario. Confirm integration caused the rejected projection. Keep the existing pre-solve failure fixture.
2. Apply the [C1 design](history.md#conditional-experiments-after-a1-review). Run the new tests again, the Debug physics and rendering suites, and the [Release checks](#release-builds) in fresh `build/physics-p4a-2c-diag` and `build/physics-p4a-2c-after` trees. Check the [pair-order fixture](#p4a-2b-fix) at one and six workers. Verify the fast append no longer writes to the collider in optimized code, the publication loop assigns absolute indices and ordinary insertion still indexes immediately. Compare timer-off and benchmark-disabled code where available. Run `git diff --check`.
3. After correctness passes, follow the [paired protocol](#one-paired-capture-and-review) once with A = preserved B1 and B = timer-off C1. Use `build/physics-reports/P4a-2c/` for the shared capture. Keep all 24 processes, the same counter checks, limits and reporting metrics. Evaluate full-step changes against the extra recovery and publication work. Treat an inconclusive result as a reason to prefer B1. Stop for review.

## P4a-2b-fix

Preserve `build/physics-p4a-2b-after/platformator_benchmark_runner` (source SHA-256 `04e7971e705a6b3f11aafa080c2ad024ea67c57afd66e31f44d6fd156a160058`, executable SHA-256 `3bdced63acfe56e7e0d3c84451e0a416aa6e20eb7fc325b45c8545b670d6fbdb`). No timed capture or runner rebuild.

**Accepted.** All 13 Debug physics tests passed, including the one- and six-worker comparison. Linking the revised test with a temporary copy of the grid that reversed the ownership comparison failed specifically at the raw Enter order assertion. No benchmark rerun was needed.

In the original [runParallelPairOwnershipOrderTest](../../engine/tests/grid_pairs_test.cpp), 16-unit boxes at separation 26 started without candidates. On closing, [registration](../../engine/src/physics/broadphase/grid.cpp) queued all 600 new pairs before parallel collection. [Event dispatch](../../engine/src/physics/physicsmanager.cpp) sorts callbacks by stage, family and endpoint slots. A temporary probe reversing the endpoint ownership comparison still passed the original fixture.

1. Exercise 600 existing fat-bound candidates with separated tight bounds. A verified setup uses center separation 18 and opposing velocities ±180 at 120 Hz. After settling, require 600 candidates, no active contacts and no pending pairs. Both endpoints move 1.5 units inside their padding. The parallel pass then takes the pending list from zero to 600 across 1,200 changes.
2. Use the internal physics manager for the closing step. Check exactly 600 distinct expected Enter pairs in `getPendingPhysicsEvents()` before `handlePendingPhysicsEvents(dt)`. Preserve sequence when mapping endpoints to logical IDs. Compare one and six workers, then separately verify callbacks and the dynamic oracle. With work probes enabled check the post-solve geometry pair count to catch duplicate evaluations. The temporary ownership reversal changed the raw order while leaving callbacks identical.
3. Run the Debug grid-pairs test and physics suite. Report actual worker coverage and stop. Keep changes in the fixture.

## P4a-2b validation

Before editing, verify and preserve A1 at `build/physics-p4a-2a-after/platformator_benchmark_runner`. Do not rebuild that tree. Its source SHA-256 is `f6517ec6184f94206926ed708b12e89f4c6aaae578f99ae336982baef7717516` and its executable SHA-256 is `725df0a68c94c7f20bd9af354a2dd02cf05a5df4134e2285d5cdf655fffec257`.

1. Correct the [mixed accounting fixture](../../engine/tests/benchmark_contract_test.cpp) first. Its `PreStepEdit::update` currently runs after physics. Use the existing `measureStep(runtime, hook)` to make both filter edits before physics, assert both colliders are queued in the hook and consumed after the step. The reviewed temporary probe observed 220 isolated + 2 fallback + 2 external = 224 successful enqueues at both one and six workers in both Release modes.
2. Run the [correctness and generated code checks](#correctness-and-generated-code) with fresh `build/physics-p4a-2b-diag` and `build/physics-p4a-2b-after` builds. Check ordered pair handling above the 1,024-change threshold with nonempty candidates, hierarchy deduplication and mixed visibility. Inspect optimized code to confirm immediate index writes and the removal of the targeted duplicate check. Check that accounting remains equivalent and that the production path benefits from the same code change.
3. Follow the [paired protocol](#one-paired-capture-and-review) once with A = preserved A1, B = timer-off B1, report `build/physics-reports/P4a-2b/`. Apply the same correctness checks, six-pair order, budgets and reporting metrics. Interpret this comparison as an insertion experiment. Report any remaining benchmark-specific code generation differences and stop for review.

## P4a-2a validation

How much does batching the benchmark recorder calls change complete-step time while the engine still enqueues and indexes each collider individually? Use the [P4a-2a scope](history.md#p4a-2a-benchmark-accounting). These settings supersede the three-pair example below for this assignment.

| Role | Build or report path | Identity or expected mode |
|---|---|---|
| A0, preserved P4a-1 | `build/physics-p4a-1-after/platformator_benchmark_runner` | Release, phase timings OFF. Never rebuild this tree for the comparison. |
| A1, contract checks | `build/physics-p4a-2a-diag` | Release, phase timings ON |
| A1, timed candidate | `build/physics-p4a-2a-after` | Release, phase timings OFF |
| Single shared capture | `build/physics-reports/P4a-2a/` | 24 processes total, 50 MiB and 600 seconds including logs and report |

Verify A0 against the manifest and the executable separately.

- Source SHA-256 `af93cb60e329ccf3cabf9eb7615af9bf2d3e31b7f44a363870914a15db1e677c`
- Executable SHA-256 `6ccf87b3c125991540662fb767a0ecb3d6394639ec57388326e8cb6da30b2eb0`

### Correctness and generated code

1. Build the affected Debug targets and run `ctest --test-dir build/physics-test -L '^(physics|rendering)$' --no-tests=error --output-on-failure`. Use the [Release helper](#release-builds) for both A1 modes and run `git diff --check`.
2. Check successful insertions, duplicate requests, unchanged and collider-free movers, serial and parallel batches, clean and dirty visibility, and mixed fallback. A translating parent with a rotation-only child should generate two child requests but only one successful child insertion. Check whole-frame totals including edits outside movement, resets and failure handling.
3. Distinguish `move_isolated_sync_requests` and `move_isolated_sync_enqueues` from whole-step `queued_sync_count`. The original P4a JSON predates the scope correction. Its `move_sync_requests` and `move_sync_enqueues` only counted isolated bodies, and `move_isolated_collider_syncs` duplicated requests. Keep those historical files intact.
4. Inspect timer-off assembly for intact enqueue operations, duplicate checks and immediate index writes, with recorder calls moved out of the isolated loop. Compare matching Release code with benchmarks compiled out where available. Report any changes in inlining or call structure that affect interpretation.

### One paired capture and review

- Compare A0 and A1 on `broad_phase_dynamic` and `broad_phase_clusters`, 16,384 bodies, six workers on six physical cores, 120 Hz, 192 warmup and 960 measured steps. Verify affinity, preferably CPUs `0,2,4,6,8,10`, and record load and governor. Use six pairs per workload in order `AB BA BA AB AB BA`, with A = A0 and B = A1.
- In the [focused capture](#focused-capture) procedure, update both the runner arguments and `read_run` expectations, including six repetitions and indices 0–5. Share one `CaptureLimits` across both workloads. `run()` returns `None` on success and raises on failure. Stop on failure or budget breach and retain partial output.
- Require matching settings, workload identities, complete timer-off samples and identical per-step counters within each workload. Verify `queued_sync_count == 16384` every step, 16,384 awake bodies, zero contacts and zero lane candidates. Preserve all pairs.
- Report all paired mean and p95 changes, medians, ratio of process means, ranges and AB versus BA sensitivity. Give absolute differences per step and per successful enqueue. The latter divides the step difference by 16,384 and includes compiler effects. A0 versus A1 estimates benchmark overhead only. Do not claim an engine speedup or subtract this result from historical timer-on stages to estimate remaining publication time. Recommend whether to use A1 as the next baseline and stop for review.

### Queue recovery tests

For later [queue experiments](history.md#conditional-experiments-after-a1-review), cover one and six workers where available. Exercise the movement (256 bodies), geometry (512 changes) and pair collection (1,024 changes with candidates) thresholds. Check ordered pending pairs, contact events, poses, counters, collider-free and unchanged bodies, centered circle rotation, mixed hierarchy and rendered visibility transitions.

For deferred indices, extend the [raycast failure fixture](../../engine/tests/raycast_test.cpp). Trigger an invalid projection through **integration** so preparation fails during post-solve refresh after movement publication. Check that queries see the previous geometry and queued survivors report membership. Cancel one collider, re-edit another, register an idle addition and verify the deferred prefix stays hidden. Correct the invalid pose and verify every surviving change publishes once on retry. Check recovery before AfterStep cleanup can mask a missing index repair.

## P4a validation

1. Run the [Debug physics suite](#correctness). Check one and six worker limits and demonstrate which movement path executed. Use enough bodies to exceed `BODY_INTEGRATION_PARALLEL_THRESHOLD` in the parallel fixture. Verify that disabled diagnostics add no arrays or instrumentation to normal builds.
2. Extend the [recorder contract](../../engine/tests/benchmark_contract_test.cpp) and [broad-phase checks](../../engine/benchmarks/tests/check_broad_phase.py). Verify aligned arrays, reset and wraparound, empty batches, mutually exclusive movement categories, and nested times within `move_ns`. Assert known counts for small fixtures. Timers can read zero. The serial path has no separate post-join publication. Use the [Release helper](#release-builds) with fresh `build/physics-p4a-diag ON` and `build/physics-p4a-standard OFF` trees. Keep prior runners intact.
3. After correctness passes, run **one diagnostic capture** in `build/physics-reports/P4a`. Use the [focused capture](#focused-capture) example with `MODE=diagnostic`, `trees = {"D": "p4a-diag"}`, the original lanes and clusters, 16,384 bodies, six workers, 48 warmup and 96 measured steps at 120 Hz, three processes per workload. Reuse the prior physical cores `0,2,4,6,8,10` if available. Apply the shared budget to all six processes together. No paired timing capture for P4a.
4. Check ordinary counters and existing diagnostic **counts** against the corresponding retained `P3e-diag` workload when available. The warmup and motion phase must match. Report process ranges and pooled wall times for ordinary and refresh steps, including the fraction of complete-step time and of movement spent publishing. Separate timer overhead and unmeasured work where possible. Explain any counter differences before interpreting the profile. Stop with the [review packet](#review-packet).

## P3e validation

1. **Before editing**, verify the preserved timer-off baseline `build/physics-p3d-standard/platformator_benchmark_runner` against its manifest and Release settings. The reviewed P3d source SHA-256 is `8e7627b0523ef806fd78a5618c9c614fd117efec05fab8be07e2167a8163e75a`. Leave this build untouched. If unavailable, prepare a separate baseline from the reviewed P3d state before editing and record its identity. Avoid accidentally measuring the older P2 or P3b trees.
2. **After implementation**, run the [Debug physics suite](#correctness), then use the [Release helper](#release-builds) for `build/physics-p3e-diag ON` and `build/physics-p3e-after OFF`. Check the new tests, both sets of contracts and `git diff --check` before measuring.
3. **Check the mechanism first.** Use the focused capture below once with `MODE=diagnostic`, `REPORT=build/physics-reports/P3e-diag` and `trees = {"D": "p3e-diag"}`. Compare against retained P3d JSON when available. Check ordinary counters, refresh schedule, per-step absolute net witness changes, positive and negative net group counts, candidate additions, removals and surviving witness changes. Explain any mismatch. Raw deltas, unique groups and zero-net groups may fall. Report totals per 96-step run, origins, cell and nested reduction times. If the mechanism fails, stop for review.
4. **Check performance separately.** If correctness passes and transient work falls, run one focused comparison with `MODE=paired`, `REPORT=build/physics-reports/P3e` and `trees = {"A": "p3d-standard", "B": "p3e-after"}`. Substitute the verified baseline if prepared separately. Override the example tree mapping in the invocation only. Verify A's output fingerprint. Use the same workloads and affinity in both captures. Prefer the prior six physical cores `0,2,4,6,8,10` if still available. Follow the limits above for each capture.
5. Report three paired mean and p95 changes, their medians and process ranges for lanes and clusters. Only infer timer-off refresh indices when diagnostic schedules and workload counters agree. Report the predicted 91,492 versus measured raw clustered deltas separately from full-step speed. End with KEEP, REJECT or INCONCLUSIVE and stop for review.

## Focused capture

The default below targets P0, P2, P3b or a lanes-focused P5. Use lanes and clustered circles at 16,384 bodies with six workers. Each process runs at 120 Hz for 48 warmup and 96 measured steps. Select six allowed physical cores with `lscpu -e=CPU,CORE,SOCKET` and `taskset -pc $$`. If unavailable, choose one allowed core and one worker before capture, label it as such and leave six-worker conclusions open.

The [sweeper](../../engine/benchmarks/sweep_scaling.py) requires at least five timing repetitions. For this focused three-round comparison use the native runner directly with [CaptureLimits](../../engine/benchmarks/capture_limits.py) and [read_run](../../engine/benchmarks/benchmark_data.py). Select a single mode. Use the same CPU affinity for every process. Enter an unused report name for this assignment. The example expects P0's optional field to be called `grid_diagnostics`.

```bash
# Set these once for the selected assignment. CPU numbers here are examples.
export CPU_LIST=0,2,4,6,8,10
export WORKERS=6
export MODE=diagnostic   # use paired for an optimization with both builds ready
export REPORT=build/physics-reports/P0
taskset -c "$CPU_LIST" python3 -B - <<'PY'
import json, os, statistics, sys, time
from pathlib import Path
sys.path.insert(0, "engine/benchmarks")
from benchmark_data import BUILD_SETTINGS, SDL_ENV, read_run
from capture_limits import CaptureLimits

mode = os.environ["MODE"]
workers = int(os.environ["WORKERS"])
cpus = sorted(os.sched_getaffinity(0))
if mode not in ("diagnostic", "paired") or workers not in (1, 6) or len(cpus) != workers:
    raise ValueError("Check mode, CPU affinity and worker count before capture")
diagnostic = mode == "diagnostic"
trees = {"D": "diag"} if diagnostic else {"A": "before", "B": "after"}
runners = {k: Path(f"build/physics-{v}/platformator_benchmark_runner").resolve()
           for k, v in trees.items()}
for path in runners.values():
    if not path.is_file():
        raise FileNotFoundError(path)
root = Path(os.environ["REPORT"])
root.mkdir(parents=True, exist_ok=False)
start = time.monotonic()
limits = CaptureLimits([root], max_mib=50, max_seconds=600)
builds = {}
with (root / "runs.jsonl").open("x") as log:
    def record(row):
        line = json.dumps(row) + "\n"
        limits.check(reserve_bytes=len(line.encode()))
        log.write(line)
        log.flush()

    for scene in ("broad_phase_dynamic", "broad_phase_clusters"):
        reference = None
        for index in range(3):
            order = "D" if diagnostic else ("AB", "BA", "AB")[index]
            for label in order:
                out = root / f"{scene}-{index}-{label}.json"
                cmd = [str(runners[label]), "--scenario", scene, "--broad-count", "16384",
                       "--workers", str(workers), "--dt", str(1/120), "--warmup-frames", "48",
                       "--measure-frames", "96", "--repetitions", "3", "--run-index", str(index),
                       "--output", str(out)]
                record(dict(cmd=cmd, cpus=cpus, mode=mode))
                with out.with_suffix(".log").open("xb") as stream:
                    limits.run(cmd, stdout=stream, env=os.environ | SDL_ENV)
                run = read_run(out, expected=dict(scenario=scene, workers=workers, dt=1/120,
                    warmup_steps=48, measured_steps=96, repetitions=3, repetition_index=index,
                    rendering=False, timing_eligible=True), collect_steps=True, object_count=16384)
                m = run.manifest
                raw = json.loads(out.read_text())
                build = m["build"]
                if build["phase_timings"] != diagnostic or ("grid_diagnostics" in raw) != diagnostic:
                    raise ValueError(f"Unexpected diagnostic mode in {out}")
                if builds.setdefault(label, build) != build:
                    raise ValueError(f"Build changed during capture in {out}")
                if not diagnostic and len(builds) == 2 and builds["A"]["source_sha256"] == builds["B"]["source_sha256"]:
                    raise ValueError("Check for a stale or identical candidate build")
                counters = raw["counters"]
                if any(counters["active_collision_count"]) or min(counters["awake_dynamic_body_count"]) != 16384:
                    raise ValueError(f"Unexpected contacts or sleep in {out}")
                if scene == "broad_phase_dynamic" and any(counters["candidate_pair_count"]):
                    raise ValueError(f"Unexpected lane candidates in {out}")
                identity = [m[k] for k in ("resolved_parameters", "machine", "dependencies", "boundaries")]
                identity += [[build[k] for k in BUILD_SETTINGS], counters]
                if reference is None:
                    reference = identity
                elif reference != identity:
                    raise ValueError(f"Workload, machine, settings or per-step counters changed in {out}")
                record(dict(file=out.name, mean_ms=statistics.mean(run.step_ns)/1e6,
                            p95_ms=run.metrics["scope.complete_step.p95"]))
    record(dict(elapsed_seconds=time.monotonic()-start, builds=builds))
    limits.check(reserve_bytes=16384)
print("Capture seconds", round(time.monotonic()-start, 2))
print("Output bytes", sum(p.stat().st_size for p in root.rglob("*") if p.is_file()))
PY
```

The diagnostic mode runs six processes. Paired mode runs twelve. For other experiments replace a workload **before** capture, keeping the scope focused. Churn needs its own validation for replacement counts and passes. A contact container needs box/circle counts instead of `--broad-count` and contact-aware invariants. For grid sizing, occupied-cell counts may change by design. Define the expected differences first and verify physical results independently. Never remove checks after seeing a discrepancy just to produce a timing.

## Analyze the retained JSON offline

1. Verify the build identity, affinity, validation mode, warmup and complete step count. Diagnostic builds can still report `timing_eligible=true`. Check `build.phase_timings` explicitly. Use only timer-off comparisons for speedup claims.
2. For P0 summarize each measured stage by **actual** envelope replacements (zero, some, all). Report mean time per group and its frequency. For each stage, multiply group means by group frequencies to estimate mean cost per full step. Include the unaccounted remainder. Keep nested regions separate. Use the smallest clearly expensive operation to choose the next task.
3. For paired runs, calculate `100 × (candidate mean / baseline mean − 1)` per matching pair. Report every paired change, median paired change, process mean ranges and p95 for both builds. Use complete steps as the primary metric. Negative changes are faster. Three pairs are exploratory. Mixed signs or a change small relative to variation are inconclusive.
4. For an optional ordinary/refresh split, verify the motion and padding schedule against retained diagnostics for the same workload. Align the step indices for different warmups and verify the per-step counters over the full sequence before applying the split to both standard builds. Label it as inferred. Otherwise omit it. Do not classify by observed elapsed time.
5. Compare correctness before performance. Any incorrect pair, missing event, stale hit, order change, counter discrepancy or incomplete capture needs an explanation before landing. A smaller structure or fewer operations alone is insufficient. Look for consistent primary improvement and no material loss on the control. If evidence is inconclusive, stop for review with the results available.
6. Keep the short report within the reserved 16 KiB and remaining time in the same monitored output directory. If no time remains, give the summary in the handoff. A later review can use the existing samples without launching a new capture. Further work at 65,536 bodies, other worker counts, staggered movement, mostly sleeping scenes or PMU sampling belongs to a separate decision.

## Review packet

Return this in the implementation session. Keep the raw data at the reported path.

```text
Task ID and hypothesis
Base commit, prior local changes and candidate diff summary
Files changed and key invariants preserved
Tests run, worker coverage, failures and skipped cases
Capture path, commands, build fingerprints, affinity, bytes and elapsed time
Observed counts and timing table, or reason no timings were taken
What improved, what regressed and what remains uncertain
Recommendation and next single task for review
```

Leave a reviewable working tree. Include any newly created files in the handoff. Avoid committing benchmark artifacts or modifying the historical reports.
