# Engine benchmarks

The capture drivers use a 50 MiB output budget and a 600-second time budget. Use a fresh output directory for each run and keep reports and builds in separate directories under `build/`. See [AGENTS.md](../../AGENTS.md) for retention rules.

## Build the runners

On Linux, use CMake 3.22+, Ninja, and Python 3.11+. Install Matplotlib and NumPy for plotting. For the cross-engine benchmarks, install Godot 4.7.2 as `godot` or `godot4` on your PATH. [Godot 4.7.2 downloads](https://godotengine.org/download/archive/4.7.2-stable/)

Run the build and all examples below from the repository root.

```sh
cmake --preset benchmark
cmake --build --preset benchmark --target cross_engine_benchmarks
```

The build uses the Box2D sources checked into `engine/benchmarks/box2d/` and writes the runners to `build/benchmark/`. The comparison and native tools share one Box2D 3.2.0 build. Box2D 2.4.2 is built as a single-threaded comparison baseline.

Use `--render` to watch a scenario at up to 120 FPS in any build. Add `--debug-draw fps` to show the FPS overlay in builds with debug drawing enabled. The frame wait runs outside the recorded timing scopes. Use `--render-uncapped` for visible timing runs. The sweeper uses uncapped rendering when passed `--render`.

## Cross-engine scaling

The comparison runs Platformator, Box2D 2.4.2, Box2D 3.2.0, and Godot in Node2D and PhysicsServer2D modes.

```sh
python3 engine/benchmarks/run_cross_engine.py
python3 engine/benchmarks/plot_cross_engine.py
```

The default capture writes `build/cross-engine/cross_engine_comparison.json`, commands, and raw timing samples. The plotter reads that report and writes the scenario charts and overview to `build/cross-engine/plots/en/`. Use `--lang sr` for Serbian plots. Schema 5 is the current format for engine benchmark data.

Each scenario uses three fresh processes per point, with 120 warmup steps and 30 measured steps at 120 Hz.

| `--scenario` | Body counts |
| --- | --- |
| `broad_phase` | 100, 1,000, 4,000 |
| `rigid_body_container` | 100, 500, 2,000 |
| `ideal_world` | 200, 1,000, 5,000 |

To run and plot one scenario, set `scenario` to any value in the table. For repeat captures, set `output` to a fresh directory. Plots go beside the selected report.

```sh
scenario=rigid_body_container
output="build/cross-engine-${scenario}"
python3 engine/benchmarks/run_cross_engine.py --scenario "$scenario" --output "$output"
python3 engine/benchmarks/plot_cross_engine.py --input "$output/cross_engine_comparison.json"
```

The coordinator defaults to one worker. Pass `--single-core 4 --worker-cores 0,2,4,6,8,10` for one- and six-worker variants when those CPU IDs belong to distinct physical cores and are available. Check the topology with `lscpu -e=CPU,CORE`. Use `--godot /path/to/godot` for a binary outside PATH. To include Unity, build the player with editor version 6000.3.22f1 and build method `BuildBench.BuildLinux64`, then pass `--unity-player /path/to/UnityBench.x86_64`. [Unity project](unity/)

Platformator measures `complete_step`. Box2D measures its world step, and 3.2.0 uses its native scheduler and runtime SIMD dispatch. Godot measures elapsed time between physics callbacks. Unity measures `Physics2D.Simulate`. Solver settings and timed boundaries vary by engine.

## Platformator scaling

Use `sweep_scaling.py` to vary the workload size and `plot_scaling.py` to chart the aggregate. Pick a scenario and starting counts from the table.

| `--scenario` | What `--counts` varies | Example `--counts` |
| --- | --- | --- |
| `broad_phase` | Moving boxes in lanes | `100,500,1000` |
| `broad_phase_stress` | Boxes moved between dense regions | `25,100,200` |
| `narrow_phase` | Groups of overlapping colliders | `10,25,50` |
| `rigid_body_container` | Total dynamic boxes and circles | `100,500,1000` |
| `add_and_remove` | Bodies added and removed per step | `10,50,100` |
| `moving_add_and_remove` | Moving bodies added and removed per step | `10,50,100` |
| `persistent_contacts` | Contact pairs | `10,25,50` |
| `ideal_world` | Dynamic bodies across separate chambers | `200,500,1000` |

```sh
scenario=broad_phase
counts=100,500,1000
output="build/physics-${scenario}"

python3 engine/benchmarks/sweep_scaling.py \
  --scenario "$scenario" --counts "$counts" --workers 1 --seed 0 \
  --warmup-frames 5 --measure-frames 30 --repetitions 5 \
  --output "$output/w1.csv"

python3 engine/benchmarks/plot_scaling.py \
  --input "$output/w1.csv" --two-panel --output "$output/scaling.png"
```

To overlay two worker counts, repeat the capture with the same scenario and settings, changing `--workers` to `6` and `--output` to `"$output/w6.csv"`.

```sh
python3 engine/benchmarks/plot_scaling.py \
  --input "$output/w1.csv" --compare "$output/w6.csv" \
  --two-panel --output "$output/scaling-w1-vs-w6.png"
```

The sweeper writes a schema-5 aggregate CSV and a sibling `.runs/` directory with each process's summary, raw samples, and manifest. The `complete_step` scope covers simulation through retirement and transient cleanup. The `physics` scope is nested inside it. For per-step correctness checks, use a separate output with `--validate-invariants --repetitions 1`. Plot the timing capture with at least five independent repetitions.

Schema 5 adds `kinematic_correction_geometry_pairs` to the per-step counters. It counts pairs refreshed when kinematic corrections move bodies before the dynamic solve. `pre_solve_geometry_pairs` counts pairs checked after queued edits and `post_solve_geometry_pairs` counts pairs checked after integration. Their three counts sum to `pending_narrow_phase_pair_count`. A pair checked twice contributes twice. Schema 4 counted two stages and older schemas recorded only the last pass.

`broad_phase_pass_count` counts nonempty grid updates during physics. `narrow_phase_pass_count` counts batches with queued pairs. Each ranges from zero to three. The optional refresh contributes to the broad and narrow phase timings. The `resolve_collisions` scope measures kinematic and dynamic solving separately from that refresh. A pending pair from setup can require a narrow phase without a new grid update. Response changes alone do not count as grid updates. Occupied cell, candidate pair and active collision counts describe the final physics state even on idle steps.

The manifest records `workers` as the requested cap and `effective_workers` as the cap available to the physics runtime under the current CPU affinity and oneTBB limits. Scaling captures require both caps to match the requested worker count. Individual stages can still run serially below their parallel thresholds.

## Render culling

`render_culling` builds a scene of textured sprites without physics bodies or colliders. It opens a hidden 640 × 360 SDL window, disables VSync, and records the actual renderer and video driver. The `render` scope covers clear, culling, ordering, drawing, and presentation. `complete_step` separately measures simulation and publishes camera and sprite transforms. The moving profiles sweep horizontally and reverse direction, so sprites cross the viewport edge repeatedly. The combined profile repeats every 360 steps.

| `--render-profile` | Camera | Sprites | Visibility |
| --- | --- | --- | --- |
| `all_visible` | Stationary | Stationary | All inside |
| `half_visible` | Stationary | Stationary | 50% inside |
| `ten_percent_visible` | Stationary | Stationary | 10% inside |
| `none_visible` | Stationary | Stationary | All outside |
| `moving_camera` | Moving | Stationary | Sprites enter and leave |
| `moving_sprites` | Stationary | Moving | Sprites enter and leave |
| `moving_both` | Moving | Moving | Sprites enter and leave |

Static visible counts round down when the sprite count does not divide evenly. For a focused sweep, use one profile and one or a few counts.

```sh
cmake --preset benchmark
cmake --build --preset benchmark --target platformator_benchmark_runner

SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy SDL_RENDER_DRIVER=software \
  python3 engine/benchmarks/sweep_scaling.py --scenario render_culling \
    --render-profile moving_both --counts 1000 --warmup-frames 120 \
    --measure-frames 360 --output build/render-moving-both/summary.csv
```

## Before-and-after engine comparison

Capture the baseline before editing the engine and repeat with the candidate build on the same machine and CPU affinity. The focused suite runs each render profile at 1,000 sprites, plus a rigid-body container, persistent contacts, and moving add/remove churn. It uses one worker and five fresh processes per workload. Both captures use SDL software rendering for a reproducible engine comparison. A GPU run needs its own paired captures.

```sh
python3 engine/benchmarks/capture_engine.py capture --output build/engine-cleanup-before

# Rebuild platformator_benchmark_runner after the engine changes.
cmake --build --preset benchmark --target platformator_benchmark_runner
python3 engine/benchmarks/capture_engine.py capture --output build/engine-cleanup-after

python3 engine/benchmarks/capture_engine.py compare \
  build/engine-cleanup-before build/engine-cleanup-after \
  --output build/engine-cleanup-comparison.md
```

Each capture shares one 50 MiB and 600-second budget across the suite. It retains a small JSON report, the executed commands, build and workload metadata, and raw timing samples. A failure stops the suite and leaves completed and partial files available. The comparison checks workload and build settings before reporting percentage changes in the median of the process means.

## Paired Box2D 3.2.0 and Platformator

The paired runner compares Platformator's ports of three native scenes with the original Box2D scene builders. Each capture runs one scenario and inherits CPU affinity. [Box2D 3.2.0 scene layouts](https://github.com/erincatto/box2d/blob/v3.2.0/shared/benchmarks.c)

| Scenario | Dynamic boxes | Scene details |
| --- | ---: | --- |
| `large_pyramid` | 5,050 | A 100-box-wide pyramid on a single box floor. Sleeping is disabled. |
| `many_pyramids` | 22,000 | A 20 × 20 array of 10-box-wide pyramids. Platformator uses 20 thin box floors with aligned top surfaces in place of Box2D's 20 segments on one body. Sleeping is disabled. |
| `smash` | 9,601 | A heavy projectile moves toward a packed wall of 9,600 initially sleeping boxes in zero gravity. The default 65-step warmup puts the first impact around step 69 inside the measured window. |

Set `scenario` to one of the names in the table. The capture defaults to one worker and writes `report.json` and raw samples under `build/box2d-native/<scenario>/`. For repeat captures, use a fresh `--output` directory.

```sh
scenario=large_pyramid
output="build/box2d-native/${scenario}"
python3 engine/benchmarks/capture_box2d_upstream.py --scenario "$scenario" --output "$output"
```

Plot the median of each engine's run medians from its report. Each dot is one run's median.

```sh
MPLBACKEND=Agg python3 - "$output/report.json" <<'PY'
import json
from pathlib import Path
import sys

import matplotlib.pyplot as plt

path = Path(sys.argv[1])
report = json.loads(path.read_text())
engines = report["engines"]
fig, ax = plt.subplots()
ax.bar(list(engines), [engine["median_of_run_medians_ms"] for engine in engines.values()])
for index, engine in enumerate(engines.values()):
    medians = [run["median_ms"] for run in engine["runs"]]
    ax.scatter([index] * len(medians), medians, color="black", zorder=3)
ax.set(title=report["scenario"].replace("_", " ").title(), ylabel="Median step time (ms)")
fig.tight_layout()
fig.savefig(path.with_name("comparison.png"), dpi=180)
PY
```

The driver uses 3 fresh processes per engine, 5 warmup steps (65 for `smash`), 30 measured steps, a 600-second timeout and a 50 MiB output budget. `report.json` records run medians, executable hashes and commands. The Box2D run JSON files hold raw nanosecond samples. Platformator writes its usual summary CSV, raw samples CSV, and manifest. Both include body, shape and awake counts at measurement boundaries. The coordinator stops on the first failed run and leaves its partial files in place.

Both runners advance at 60 Hz. Platformator uses 9.81 world units per meter and reflects the Y axis to match the upstream gravity and geometry. The driver compares Platformator's standard `complete_step` scope with elapsed time around `b2World_Step`. Box2D uses its native scheduler, four solver substeps and continuous collision. Platformator uses its native discrete solver and includes runtime bookkeeping. Interpret timings alongside the scene state and solver settings because contact and sleep behavior can diverge.

## Standalone Box2D 3.2.0

Use Box2D's original `benchmark` executable for its full list of scenes, including joints, compound shapes, and spatial queries. List the scenes and choose one name for `scenario`. This example runs that scene once per worker count with up to two workers and records the per-step profiles.

```sh
build/benchmark/benchmark --list
scenario=large_pyramid
output="build/box2d-standalone-${scenario}"
runner="$PWD/build/benchmark/benchmark"
mkdir -- "$output" && (
  cd -- "$output" &&
  ulimit -f 8192 &&
  timeout 600s "$runner" --benchmark="$scenario" --threads=2 --repeats=1 --record-steps > run.log 2>&1
)
```

The CLI writes `<scenario>.csv` with the fastest total time for each worker count, excluding the first step. The `<scenario>_t<workers>.dat` files contain the step profiles. Plot the CSV to see how total runtime scales with worker count.

```sh
MPLBACKEND=Agg python3 - "$output/$scenario.csv" <<'PY'
import csv
from pathlib import Path
import sys

import matplotlib.pyplot as plt

path = Path(sys.argv[1])
with path.open(newline="") as stream:
    rows = list(csv.DictReader(stream))
workers = [int(row["threads"]) for row in rows]
fig, ax = plt.subplots()
ax.plot(workers, [float(row["ms"]) for row in rows], marker="o")
ax.set(title=path.stem.replace("_", " ").title(), xlabel="Workers", ylabel="Best run time (ms)")
ax.set_xticks(workers)
fig.tight_layout()
fig.savefig(path.with_suffix(".png"), dpi=180)
PY
```

The archived thesis, cross-engine, and Box2D pilot reports are in Git at `3b868e48:engine/benchmarks/results`. Historical reports whose raw samples were removed remain historical observations.
