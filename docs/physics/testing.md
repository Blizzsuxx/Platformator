# Testing and review guide

Run from the Platformator root on Linux. Check the [current assignment](implementation.md#current-assignment) first. The B1 profile is complete. Next is [P5c](#p5c-validation).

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

## P5c validation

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
