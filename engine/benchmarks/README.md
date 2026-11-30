# Physics benchmarks

The capture drivers use a 50 MiB output budget and a 600-second time budget. Use a fresh output directory for each run and keep reports and builds in separate directories under `build/`. See [AGENTS.md](../../AGENTS.md) for retention rules.

Build the Platformator runner in Release.

```sh
cmake --preset benchmark
cmake --build --preset benchmark --parallel 4 --target platformator_benchmark_runner
```

## Platformator scaling

Use `sweep_scaling.py` for Platformator-only measurements and `plot_scaling.py` to plot the aggregate. For example, compare a few populations on one worker.

```sh
python3 engine/benchmarks/sweep_scaling.py \
  --runner build/benchmark/platformator_benchmark_runner \
  --scenario broad_phase --counts 100,500,1000 --workers 1 --seed 0 \
  --warmup-frames 5 --measure-frames 30 --repetitions 5 \
  --output build/physics-broad-phase/summary.csv

python3 engine/benchmarks/plot_scaling.py \
  --input build/physics-broad-phase/summary.csv \
  --output build/physics-broad-phase/scaling.png
```

The runner writes a schema-v3 summary CSV, raw step samples, and a manifest. The `complete_step` scope covers the simulation step through retirement and transient cleanup. The `physics` scope is nested inside it. Run `--validate-invariants --repetitions 1` for separate per-step correctness checks.

## Cross-engine scaling

The tracked coordinator runs three selected populations each for broad phase, rigid-body container and ideal world. It uses three processes per point, with 120 warmup steps and 30 measured steps at 120 Hz. It writes the raw timing samples, recorded commands, engine and harness identities, and English plots. Use `--scenario` to select a single workload.

On Linux, install Godot 4.7.2 and Python with Matplotlib and NumPy. Build the custom Box2D comparison runners. The two Box2D versions are 2.4.2 and 3.2.0. Both use the same scene definitions as the cross-engine workloads. Box2D 3.2.0 uses its native scheduler and runtime SIMD dispatch.

```sh
cmake -S engine/benchmarks/box2d -B build/box2d-scaling-v3.2.0 -G Ninja \
  -DCMAKE_BUILD_TYPE=Release
cmake --build build/box2d-scaling-v3.2.0 --parallel 4 \
  --target box2d_v2_benchmark_runner box2d_v3_benchmark_runner
python3 engine/benchmarks/capture_cross_engine.py \
  --godot /path/to/godot --output build/cross-engine-comparison
```

The coordinator defaults to one worker. Pass `--single-core 4 --worker-cores 0,2,4,6,8,10` for the earlier one- and six-worker layout if those CPUs are available and the six logical CPUs belong to distinct physical cores. Check the topology with `lscpu -e=CPU,CORE`. Pass `--unity-player /path/to/UnityBench.x86_64` to include a player built from [the Unity project](unity/) with editor version 6000.3.22f1 and build method `BuildBench.BuildLinux64`.

Platformator measures `complete_step`, Box2D measures its world step, Godot measures elapsed time between physics callbacks, and Unity measures `Physics2D.Simulate`. Read the charts as observed timing comparisons. Solver settings, collision counters and timed boundaries vary by engine.

Replot a completed capture from its saved JSON.

```sh
python3 engine/benchmarks/plot_cross_engine.py \
  --input build/cross-engine-comparison/cross_engine_comparison.json \
  --output-dir build/cross-engine-replot --lang en
```

## Box2D v3.2.0 upstream workloads

Platformator's standard runner includes three scenarios based on the [Box2D v3.2.0 Release scene layouts](https://github.com/erincatto/box2d/blob/v3.2.0/shared/benchmarks.c). The Box2D reference executable calls the original scene builders. Each paired capture selects one scenario and inherits CPU affinity. The original Box2D CLI is available as a separate build target called `benchmark`.

| Scenario | Dynamic boxes | Scene details |
| --- | ---: | --- |
| `large_pyramid` | 5,050 | A 100-box-wide pyramid on a single box floor. Sleeping is disabled. |
| `many_pyramids` | 22,000 | A 20 × 20 array of 10-box-wide pyramids. Platformator uses 20 thin box floors with aligned top surfaces in place of Box2D's 20 segments on one body. Sleeping is disabled. |
| `smash` | 9,601 | A heavy projectile moves toward a packed wall of 9,600 initially sleeping boxes in zero gravity. The default 65-step warmup puts the first impact around step 69 inside the measured window. |

For a paired capture, use the pinned Box2D checkout. If needed, clone tag `v3.2.0` into `build/box2d-v3.2.0-src` before configuring.

```sh
cmake -S engine/benchmarks/box2d/upstream -B build/box2d-upstream-reference -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build/box2d-upstream-reference --parallel 4 --target box2d_upstream_reference_runner
python3 engine/benchmarks/capture_box2d_upstream.py \
  --platformator build/benchmark/platformator_benchmark_runner \
  --box2d build/box2d-upstream-reference/box2d_upstream_reference_runner \
  --scenario large_pyramid --output build/box2d-large-pyramid-pilot
```

The driver uses 3 fresh processes per engine, 5 warmup steps (65 for `smash`), 30 measured steps, a 600-second timeout and a 50 MiB output budget. `report.json` records run medians, executable hashes and commands. The Box2D run JSON files hold raw nanosecond samples. Platformator writes its usual summary CSV, raw samples CSV, and manifest. Both include body, shape and awake counts at measurement boundaries. The coordinator stops on the first failed run and leaves its partial files in place.

Both runners advance at 60 Hz. Platformator uses 9.81 world units per meter and reflects the Y axis to match the upstream gravity and geometry. The driver compares Platformator's standard `complete_step` scope with elapsed time around `b2World_Step`. Box2D uses its native scheduler, four solver substeps and continuous collision. Platformator uses its native discrete solver and includes runtime bookkeeping. Interpret timings alongside the scene state and solver settings because contact and sleep behavior can diverge. The [original single-worker pilot](results/box2d-v3.2.0-large-pyramid/report.json) used an outer timer around Platformator's `Runtime::simulateFrame` call.

The other upstream scenes depend on features beyond these ports. `joint_grid`, `rain`, `spinner`, `tumbler`, `washer` and `sleep` exercise joints or motors. `compounds` and `junkyard` require polygon compounds or additional shapes. `queries`, `tree_cast` and `tile_world` exercise shape queries or Box2D's dynamic tree directly. The native `benchmark --list` lists these workloads.

## Historical figures

Regenerate the retained thesis figures using [the plot script](results/thesis-20261127/render_plots.sh). The remaining historical files hold the compact inputs for those figures and the small paired Box2D pilot. The older reports, raw campaigns, generated PNGs, and retired tools are available in Git at `82620557`. The pre-cleanup report is available at `f4df8d89^:engine/benchmarks/baselines/pre-cleanup-e01526b/RESULTS.md`.

The standalone rendering performance capture was retired. Its saved report remains a historical observation and can still be plotted. Rendering correctness tests remain under `engine/tests/`.
