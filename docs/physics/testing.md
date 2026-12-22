# Testing and review guide

Run from the Platformator root on Linux. Use the section for the [assigned task](implementation.md). For the current experiment start with [P4a validation](#p4a-validation). The historical results in [the roadmap](README.md) are separate from your baseline.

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
3. For paired runs, calculate `100 × (candidate mean / baseline mean − 1)` per matching pair. Report all three changes, median paired change, process mean ranges and p95 for both builds. Use complete steps as the primary metric. Negative changes are faster. Three pairs are exploratory. Mixed signs or a change small relative to variation are inconclusive.
4. If the change preserves the exact motion and padding schedule, apply the P0 step indices for that workload to both standard builds for secondary analysis. Label the split as inferred. Otherwise omit it until the schedule is measured. Do not classify by observed elapsed time.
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
