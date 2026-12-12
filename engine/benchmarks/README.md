# Engine benchmarks

Run commands from the repository root. Use CMake 3.22+, Ninja and Python 3.11+. Plotting requires Matplotlib and NumPy. The native sweeps work without Godot or Unity.

```sh
cmake --preset benchmark
cmake --build --preset benchmark --target platformator_benchmark_runner
python3 engine/benchmarks --help
```

| Command | Purpose | Output |
| --- | --- | --- |
| [sweep](#platformator-scaling) | Vary the population of one workload | Aggregate CSV and a sibling `.runs/` directory |
| [plot](#platformator-scaling) | Chart one sweep or overlay two worker counts | PNG beside the input |
| [capture and compare](#compare-builds) | Measure a change to Platformator | One `report.json` per build and a Markdown comparison |
| [cross and plot-cross](#compare-engines) | Compare the same scenario across engines | JSON, raw samples and plots |
| [box2d](#upstream-box2d-scenes) | Compare a port with the original Box2D scene | JSON and raw samples |

All Platformator benchmark readers require **schema 5**. Use a fresh output path for each capture. The [capture limits](../../AGENTS.md) are 600 seconds and 50 MiB across all processes in a capture. Failures leave partial files for diagnosis. Keep reports under `build/`, separate from build trees. Use `python3 engine/benchmarks <command> --help` for options.

## Platformator scaling

```sh
python3 engine/benchmarks sweep --scenario broad_phase --counts 100,500,1000 \
  --workers 1 --warmup-frames 5 --measure-frames 30 --output build/lanes/w1.csv
python3 engine/benchmarks plot --input build/lanes/w1.csv --two-panel
```

The example uses a short measurement window. Defaults are five independent processes per point, 120 warmup steps, 600 measured steps, seed 0 and a 1/120 s timestep. Use a separate output and `--validate-invariants --repetitions 1` for per-step correctness checks. The plotter rejects those instrumented measurements.

| Scenario | What each count means |
| --- | --- |
| `broad_phase` | Moving boxes in separate lanes |
| `broad_phase_stress` | Boxes moved between dense regions |
| `narrow_phase` | Groups of four overlapping colliders |
| `rigid_body_container` | Dynamic boxes and circles combined |
| `add_and_remove`, `moving_add_and_remove` | Bodies added and removed per step |
| `persistent_contacts` | Contact pairs |
| `ideal_world` | Dynamic bodies distributed among chambers |
| `render_culling` | Textured sprites without colliders |

For a worker comparison, repeat the sweep with the same settings, changing `--workers` and `--output`. The runner verifies that the requested worker cap is available. Small stages can still execute serially.

```sh
python3 engine/benchmarks plot --input build/lanes/w1.csv --compare build/lanes/w6.csv \
  --two-panel --lang sr --fit-slope --output build/lanes/comparison.png
```

The default comparison and slope use the mean complete step for physics workloads. To isolate grid timing, pass `--merge-deferred-grid --ref-target broad_phase_grid_avg_ms`. The merge adds deferred grid work to broad-phase time and subtracts it from cleanup per process before computing the mean and sample standard deviation. The p95 series averages the individual process percentiles. The slope fits log time against log population over the largest 65% of positive points, rounded up with at least three points when available.

### Timing and work counters

- `complete_step` covers simulation through retirement and transient cleanup. It includes `physics`. Rendering is timed separately.
- `pre_solve_geometry_pairs`, `kinematic_correction_geometry_pairs` and `post_solve_geometry_pairs` sum to `pending_narrow_phase_pair_count`. A pair checked twice contributes twice.
- `broad_phase_pass_count` and `narrow_phase_pass_count` count nonempty grid updates and batches of queued pairs. Each ranges from zero to three. A kinematic position correction can trigger an incremental refresh before solving dynamics. A queued pair can require a narrow phase without a new grid update.
- `resolve_collisions` excludes the refresh. Occupied cells, candidate pairs and active collisions describe the final physics state.

### Rendering

The render workload uses a hidden 640 × 360 window with VSync disabled. The manifest records the backend. Its primary plot series measures clear, culling, ordering, drawing and presentation. Simulation publishes transforms separately.

```sh
SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy SDL_RENDER_DRIVER=software \
  python3 engine/benchmarks sweep --scenario render_culling --render-profile moving_both \
  --counts 1000 --measure-frames 360 --output build/render/summary.csv
```

Static profiles are `all_visible`, `half_visible`, `ten_percent_visible` and `none_visible`. Moving profiles are `moving_camera`, `moving_sprites` and `moving_both`. The combined motion repeats every 360 steps. For visible physics scenarios the sweeper's `--render` uses uncapped rendering. The standalone runner also offers paced `--render` and explicit `--render-uncapped`.

## Compare builds

```sh
python3 engine/benchmarks capture --workload persistent_contacts --output build/before
# Apply the engine change and rebuild.
cmake --build --preset benchmark --target platformator_benchmark_runner
python3 engine/benchmarks capture --workload persistent_contacts --output build/after
python3 engine/benchmarks compare build/before build/after --output build/comparison.md
```

The default is `rigid_body_container`. Repeat `--workload` to include other workloads or render profiles. Captures use one worker, five processes and SDL software rendering. The comparison checks settings and reports the median of process means. Positive changes indicate longer times.

## Compare engines

Build the additional runners and install [Godot 4.7.2](https://godotengine.org/download/archive/4.7.2-stable/) on Linux. Supply `--godot PATH` if the binary is outside PATH.

```sh
cmake --build --preset benchmark --target cross_engine_benchmarks
python3 engine/benchmarks cross --scenario broad_phase --output build/cross-lanes
python3 engine/benchmarks plot-cross --input build/cross-lanes/cross_engine_comparison.json
```

The default is `broad_phase`. Repeat `--scenario` to include `rigid_body_container` or `ideal_world`. Each point uses three fresh processes, 120 warmup steps and 30 measured steps at 120 Hz. Use `--single-core` and `--worker-cores` with one and six allowed CPU IDs respectively. Check physical cores with `lscpu -e=CPU,CORE`. For optional Unity measurements, build the [player](unity/) with 6000.3.22f1 and `BuildBench.BuildLinux64`, then pass `--unity-player PATH`.

Platformator measures `complete_step`. Box2D 2.4.2 and 3.2.0 measure their world step. Godot measures time between physics callbacks in Node2D and PhysicsServer2D modes. Unity measures `Physics2D.Simulate`. Account for these boundaries and solver settings when interpreting the plots.

## Upstream Box2D scenes

After building `cross_engine_benchmarks`, run one paired scene.

```sh
python3 engine/benchmarks box2d --scenario large_pyramid --output build/pyramid
```

The [upstream scenes](box2d/box2d-3.2.0/shared/benchmarks.c) are `large_pyramid` (5,050 boxes), `many_pyramids` (22,000) and `smash` (9,601). Defaults are three processes per engine, five warmup steps (65 for `smash`) and 30 measured steps at 60 Hz. The report gives the median of run medians. Both runners record body, shape and awake counts at measurement boundaries.

Platformator reflects the Y axis and uses 9.81 world units per meter. Its discrete solver and runtime bookkeeping differ from Box2D's continuous collision and native scheduler. For `many_pyramids`, Platformator uses 20 thin box floors in place of segments on one body. For Box2D's standalone scene list, use `build/benchmark/benchmark --list`.
