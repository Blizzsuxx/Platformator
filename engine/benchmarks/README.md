# Physics benchmarks

The capture drivers use a 50 MiB output budget and a 600-second time budget. Use a fresh output directory for each run and keep reports and builds in separate directories under `build/`. See [AGENTS.md](../../AGENTS.md) for retention rules.

## Cross-engine quick start

On Linux, use CMake 3.22+, Ninja, Git, and Python 3.11+. Install Godot 4.7.2 as `godot` or `godot4` on your PATH and install Matplotlib and NumPy for plotting. The first configuration fetches Box2D. From the repository root, build the runners once and then capture and plot.

```sh
cmake --preset benchmark
cmake --build --preset benchmark --target cross_engine_benchmarks
python3 engine/benchmarks/run_cross_engine.py
python3 engine/benchmarks/plot_cross_engine.py
```

The build puts the Platformator runner, both Box2D comparison runners, and the native Box2D benchmark tools in `build/benchmark/`. The comparison and native tools share one Box2D 3.2.0 build. Box2D 2.4.2 is also built as a single-threaded comparison baseline.

The default capture writes `build/cross-engine/cross_engine_comparison.json`, commands, and raw timing samples. The plotter reads that report and writes the scenario charts and overview to `build/cross-engine/plots/en/`. Use `--lang sr` for Serbian plots. Schema 3 is the current format for engine benchmark data.

Each workload uses three populations and three fresh processes per point, with 120 warmup steps and 30 measured steps at 120 Hz. Use `--scenario broad_phase` to run just that workload, or `--godot /path/to/godot` to select a Godot executable. For repeat captures, give the runner a fresh directory with `--output build/my-comparison` and pass `--input build/my-comparison/cross_engine_comparison.json` to the plotter. It writes plots beside that report by default.

The coordinator defaults to one worker. Pass `--single-core 4 --worker-cores 0,2,4,6,8,10` for one- and six-worker variants when those CPU IDs belong to distinct physical cores and are available. Check the topology with `lscpu -e=CPU,CORE`. Pass `--unity-player /path/to/UnityBench.x86_64` to include a player built from [the Unity project](unity/) with editor version 6000.3.22f1 and build method `BuildBench.BuildLinux64`.

Platformator measures `complete_step`. Box2D measures its world step, and 3.2.0 uses its native scheduler and runtime SIMD dispatch. Godot measures elapsed time between physics callbacks. Unity measures `Physics2D.Simulate`. Solver settings and timed boundaries vary by engine.

## Platformator scaling

Use `sweep_scaling.py` for Platformator-only measurements and `plot_scaling.py` to plot the aggregate. For example, compare a few populations on one worker.

```sh
python3 engine/benchmarks/sweep_scaling.py \
  --scenario broad_phase --counts 100,500,1000 --workers 1 --seed 0 \
  --warmup-frames 5 --measure-frames 30 --repetitions 5 \
  --output build/physics-broad-phase/summary.csv

python3 engine/benchmarks/plot_scaling.py \
  --input build/physics-broad-phase/summary.csv \
  --output build/physics-broad-phase/scaling.png
```

The runner writes a schema-v3 summary CSV, raw step samples, and a manifest. The `complete_step` scope covers the simulation step through retirement and transient cleanup. The `physics` scope is nested inside it. Run `--validate-invariants --repetitions 1` for separate per-step correctness checks.

## Box2D v3.2.0 upstream workloads

Platformator's standard runner includes three scenarios based on the [Box2D v3.2.0 Release scene layouts](https://github.com/erincatto/box2d/blob/v3.2.0/shared/benchmarks.c). The Box2D reference executable calls the original scene builders. Each paired capture selects one scenario and inherits CPU affinity. The original Box2D CLI is available as a separate build target called `benchmark`.

| Scenario | Dynamic boxes | Scene details |
| --- | ---: | --- |
| `large_pyramid` | 5,050 | A 100-box-wide pyramid on a single box floor. Sleeping is disabled. |
| `many_pyramids` | 22,000 | A 20 × 20 array of 10-box-wide pyramids. Platformator uses 20 thin box floors with aligned top surfaces in place of Box2D's 20 segments on one body. Sleeping is disabled. |
| `smash` | 9,601 | A heavy projectile moves toward a packed wall of 9,600 initially sleeping boxes in zero gravity. The default 65-step warmup puts the first impact around step 69 inside the measured window. |

Use the same benchmark build for a paired capture. The default is `large_pyramid`. Use `--scenario` to select another scene.

```sh
python3 engine/benchmarks/capture_box2d_upstream.py
build/benchmark/benchmark --list
```

Paired reports go in `build/box2d-native/<scenario>/`. Use `--output` for a repeat capture. The `benchmark` binary is Box2D's original CLI.

The driver uses 3 fresh processes per engine, 5 warmup steps (65 for `smash`), 30 measured steps, a 600-second timeout and a 50 MiB output budget. `report.json` records run medians, executable hashes and commands. The Box2D run JSON files hold raw nanosecond samples. Platformator writes its usual summary CSV, raw samples CSV, and manifest. Both include body, shape and awake counts at measurement boundaries. The coordinator stops on the first failed run and leaves its partial files in place.

Both runners advance at 60 Hz. Platformator uses 9.81 world units per meter and reflects the Y axis to match the upstream gravity and geometry. The driver compares Platformator's standard `complete_step` scope with elapsed time around `b2World_Step`. Box2D uses its native scheduler, four solver substeps and continuous collision. Platformator uses its native discrete solver and includes runtime bookkeeping. Interpret timings alongside the scene state and solver settings because contact and sleep behavior can diverge. The [original single-worker pilot](results/box2d-v3.2.0-large-pyramid/report.json) used an outer timer around Platformator's `Runtime::simulateFrame` call.

The other upstream scenes depend on features beyond these ports. `joint_grid`, `rain`, `spinner`, `tumbler`, `washer` and `sleep` exercise joints or motors. `compounds` and `junkyard` require polygon compounds or additional shapes. `queries`, `tree_cast` and `tile_world` exercise shape queries or Box2D's dynamic tree directly. The native `benchmark --list` lists these workloads.

## Historical figures

From the repository root, run [the thesis plot script](results/thesis-20261127/render_plots.sh) to regenerate the retained figures. The script retrieves the original cross-engine and rendering plotters from Git commit `8513a389` for those historical reports. The remaining historical files hold the compact inputs for those figures and the small paired Box2D pilot. The older reports, raw campaigns, generated PNGs, and retired tools are available in Git at `82620557`. The pre-cleanup report is available at `f4df8d89^:engine/benchmarks/baselines/pre-cleanup-e01526b/RESULTS.md`.

Historical reports whose raw samples were removed remain historical observations. Rendering correctness tests are under `engine/tests/`.
