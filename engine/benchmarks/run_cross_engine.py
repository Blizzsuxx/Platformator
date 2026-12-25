#!/usr/bin/env python3
"""Capture a focused headless Platformator, Box2D, Godot and optional Unity comparison."""

import argparse
import csv
from dataclasses import dataclass
import json
import math
import os
from pathlib import Path
import platform
import shutil
import statistics
import subprocess
import sys
import tempfile
import time

from benchmark_data import (BENCHMARK_BUILD_DIR, DYNAMIC_BROAD_PHASE, SDL_ENV, digest, read_run,
                            require_schema, validate_samples, write_report)
from sweep_scaling import parse_counts
from capture_limits import CaptureLimits


ROOT = Path(__file__).resolve().parents[2]
GODOT_PROJECT = Path(__file__).resolve().parent / "godot/comparison"
DEFAULT_OUTPUT = ROOT / "build/cross-engine"
REPORT_NAME = "cross_engine_comparison.json"
POPULATIONS = {
    "broad_phase": (100, 1000, 4000),
    "rigid_body_container": (100, 500, 2000),
    "ideal_world": (200, 1000, 5000),
    **{name: (100, 1000, 4000) for name in DYNAMIC_BROAD_PHASE},
}
FPS = 120


@dataclass(frozen=True)
class Timing:
    warmup: int
    measure: int
    repetitions: int


@dataclass(frozen=True)
class Engine:
    binary: Path
    workers: int
    label: str
    timed_scope: str
    identifier: str | None = None


def engines_for(args):
    engines = {
        "platformator_w1": Engine(args.platformator, 1, "Platformator (w = 1)", "complete_step"),
        "box2d_v2": Engine(args.box2d_dir / "box2d_v2_benchmark_runner", 1, "Box2D 2.4.2 (1T)",
                           "b2World::Step", "box2d_2.4.2"),
        "box2d_v3_w1": Engine(args.box2d_dir / "box2d_v3_benchmark_runner", 1, "Box2D 3.2.0 (w = 1)",
                              "b2World_Step", "box2d_3.2.0"),
        "godot_node": Engine(args.godot, 1, "Godot 4.7.2 (Node2D)", "between physics callbacks", "godot_4.7.2"),
        "godot_server": Engine(args.godot, 1, "Godot 4.7.2 (PhysicsServer2D)", "between physics callbacks", "godot_4.7.2"),
    }
    if args.worker_cores:
        engines["platformator_w6"] = Engine(args.platformator, 6, "Platformator (w = 6)", "complete_step")
        engines["box2d_v3_w6"] = Engine(engines["box2d_v3_w1"].binary, 6, "Box2D 3.2.0 (w = 6)",
                                       "b2World_Step", "box2d_3.2.0")
    if args.native:
        engines = {key: engine for key, engine in engines.items() if key.startswith(("platformator", "box2d_v3"))}
    elif args.unity_player:
        engines["unity_w1"] = Engine(args.unity_player, 1, "Unity 6.3 (Physics2D, 1T)", "Physics2D.Simulate",
                                     "unity_6000.3.22f1")
        if args.worker_cores:
            engines["unity_w6"] = Engine(args.unity_player, 6, "Unity 6.3 (Physics2D, 6T Jobs)",
                                         "Physics2D.Simulate", "unity_6000.3.22f1")
    if args.workers_only is not None:
        engines = {key: engine for key, engine in engines.items() if engine.workers == args.workers_only}
    return engines


def wall_count(scenario, count):
    if scenario in DYNAMIC_BROAD_PHASE:
        return 0
    return {"broad_phase": 0, "rigid_body_container": 4, "ideal_world": 4 * ((count + 19) // 20)}[scenario]


def command_for(key, engine, cpus, scenario, count, repeat, raw, timing):
    steps = ["--scenario", scenario, "--warmup-frames", str(timing.warmup), "--measure-frames", str(timing.measure)]
    settings = [*steps, "--count", str(count), "--physics-fps", str(FPS)]
    workers = ["--workers", str(engine.workers)]
    iterations = ["--velocity-iterations", "10", "--position-iterations", "3"]
    if key.startswith("platformator"):
        population = {
            "rigid_body_container": ["--box-count", str(count // 2), "--circle-count", str(count - count // 2)],
            "ideal_world": ["--ideal-count", str(count)],
        }.get(scenario, ["--broad-count", str(count)])
        flags = [*steps, *population, *workers, "--dt", repr(1 / FPS),
                 "--repetitions", str(timing.repetitions), "--run-index", str(repeat), "--output", str(raw)]
    elif key.startswith("box2d"):
        flags = [*settings, *workers, *iterations, "--substeps", "4", "--raw-samples"]
    elif key.startswith("unity"):
        flags = ["-batchmode", "-nographics", "-logFile", "-", *settings, *workers, *iterations]
    else:
        flags = ["--headless", "--fixed-fps", str(FPS), "--path", str(GODOT_PROJECT),
                 "--log-file", str(raw.with_suffix(".godot.log")), "res://bench.tscn", "--", *settings]
        if key == "godot_server":
            flags.append("--server-only")
    return ["taskset", "-c", cpus[engine.workers], str(engine.binary.resolve()), *flags]


def motion_settings(scenario, count):
    return {"half_period_steps": 24 if scenario in ("broad_phase_clusters", "broad_phase_clusters_mixed", "broad_phase_dense") else 48,
            "replacements_per_step": max(1, count // 100) if scenario == "broad_phase_churn" else 0}


def read_platformator(engine, scenario, count, repeat, raw, timing):
    expected = {"scenario": scenario, "workers": engine.workers, "effective_workers": engine.workers,
                "dt": 1 / FPS, "warmup_steps": timing.warmup,
                "measured_steps": timing.measure, "repetitions": timing.repetitions, "repetition_index": repeat, "rendering": False,
                "timing_eligible": True}
    walls = wall_count(scenario, count)
    resolved = {
        "rigid_body_container": {"box_count": count // 2, "circle_count": count - count // 2},
        "ideal_world": {"dynamic_body_count": count, "static_wall_count": walls},
    }.get(scenario, {"body_count": count})
    if scenario in DYNAMIC_BROAD_PHASE:
        resolved.update(body_type="dynamic", gravity=[0, 0], **motion_settings(scenario, count))
    run = read_run(raw, expected=expected, collect_steps=True, object_count=count + walls)
    if any(run.manifest["resolved_parameters"].get(k) != v for k, v in resolved.items()):
        raise ValueError(f"Unexpected Platformator settings in {raw}")
    observations = {"mean_active_collisions": run.metrics["counter.active_collision_count.avg"],
                    "mean_awake_dynamic_bodies": run.metrics["counter.awake_dynamic_body_count.avg"]}
    if scenario in DYNAMIC_BROAD_PHASE:
        if observations["mean_active_collisions"] or observations["mean_awake_dynamic_bodies"] != count:
            raise ValueError(f"Expected awake dynamic bodies without physical contacts in {raw}")
        if run.manifest["build"]["phase_timings"]:
            observations["avg_grid_ms"] = run.metrics["scope.broad_phase.avg"]
        observations.update(avg_candidates=run.metrics["counter.candidate_pair_count.avg"],
                            avg_geometry_checks=run.metrics["counter.pending_narrow_phase_pair_count.avg"])
    return run.manifest["build"], [ns / 1e6 for ns in run.step_ns], observations, raw


def read_external(key, engine, scenario, count, raw, log, timing):
    payload = next((json.loads(line) for line in log.read_text(errors="replace").splitlines()
                    if line.startswith('{"') and '"samples_ns"' in line), None)
    if payload is None:
        raise ValueError(f"No timing samples in {log}")
    require_schema(payload)
    validate_samples(payload.get("samples_ns"), timing.measure)
    expected = {"engine": engine.identifier, "scenario": scenario, "count": count, "dynamic_bodies": count,
                "static_bodies": wall_count(scenario, count), "warmup_frames": timing.warmup,
                "measure_frames": timing.measure, "physics_fps": FPS}
    identity = {"engine": engine.identifier}
    if key.startswith("godot"):
        expected["server_only"] = key == "godot_server"
        identity["debug_build"] = payload["debug_build"]
    else:
        expected["workers"] = engine.workers
        if key.startswith("unity"):
            expected["multithreaded"] = engine.workers > 1
            if engine.workers > 1:
                expected["job_worker_count"] = engine.workers - 1
    if key.startswith("box2d_v3"):
        expected.update(substeps=4, validated_each_step=False)
        identity["avx2_available"] = payload["avx2_available"]
        for field in ("avg_pairs_ms", "avg_refit_ms"):
            if not math.isfinite(payload[field]) or payload[field] < 0:
                raise ValueError(f"Invalid Box2D profile in {log}")
    if scenario in DYNAMIC_BROAD_PHASE:
        expected.update(timed_scope="input edits + b2World_Step", avg_awake_bodies=count,
                        **motion_settings(scenario, count))
    if any(payload.get(k) != v for k, v in expected.items()):
        raise ValueError(f"Unexpected {key} settings in {log}")
    raw.write_text(json.dumps(payload, indent=2) + "\n", encoding="utf-8")
    observations = {name: value for name, value in payload.items() if name.startswith("avg_")}
    return identity, [ns / 1e6 for ns in payload["samples_ns"]], observations, raw


def capture_point(engines, cpus, scenario, count, output, commands, limits, env, identities, cwd, timing):
    group = output / "raw" / scenario / str(count)
    group.mkdir(parents=True)
    row = {"n": count, "walls": wall_count(scenario, count)}
    order = list(engines)
    for key in engines:
        row[key] = {"runs": []}
    for repeat in range(timing.repetitions):
        offset = repeat % len(order)
        for key in order[offset:] + order[:offset]:
            engine = engines[key]
            is_platformator = key.startswith("platformator")
            raw = group / f"{key}-{repeat + 1}.json"
            log = raw.with_suffix(".log")
            command = command_for(key, engine, cpus, scenario, count, repeat, raw, timing)
            commands.write(json.dumps({"command": command, "log": str(log.relative_to(output))}) + "\n")
            commands.flush()
            with log.open("xb") as stream:
                limits.run(command, stdout=stream, cwd=cwd, env=env, process_group=True)
            if is_platformator:
                identity, samples, observations, sample_file = read_platformator(engine, scenario, count, repeat, raw, timing)
            else:
                identity, samples, observations, sample_file = read_external(key, engine, scenario, count, raw, log, timing)
            record_run(row, identities, key, identity, samples, observations, sample_file, output, timing)
            limits.check()
            log.unlink()
            raw.with_suffix(".godot.log").unlink(missing_ok=True)
    return summarize(row, engines)


def record_run(row, identities, key, identity, samples, observations, sample_file, output, timing):
    if len(samples) != timing.measure or any(not math.isfinite(value) or value <= 0 for value in samples):
        raise ValueError(f"Invalid timing samples in {sample_file}")
    if identities[key].setdefault("identity", identity) != identity:
        raise ValueError(f"Build identity changed for {key}")
    row[key]["runs"].append({
        "mean_ms": statistics.fmean(samples), "median_ms": statistics.median(samples),
        "p95_ms": sorted(samples)[math.ceil(0.95 * timing.measure) - 1],
        "raw": str(sample_file.relative_to(output)), "sample_sha256": digest(sample_file),
        "observations": observations,
    })


def summarize(row, engines):
    for key in engines:
        for metric in ("mean_ms", "median_ms", "p95_ms"):
            row[key][metric] = statistics.fmean(run[metric] for run in row[key]["runs"])
        runs = row[key]["runs"]
        row[key]["observations"] = {name: statistics.fmean(run["observations"][name] for run in runs)
                                     for name in runs[0]["observations"]}
    return row


def write_broad_phase_table(result, path, limits):
    # These are diagnostics with different boundaries, never a ratio of equivalent phases.
    fields = ["scenario", "bodies", "workers", "platformator_step_ms", "box2d_step_ms",
              "avg_grid_ms", "avg_candidates",
              "avg_geometry_checks", "avg_pairs_ms", "avg_refit_ms", "avg_contacts"]
    with path.open("x", newline="") as stream:
        writer = csv.DictWriter(stream, fieldnames=fields, extrasaction="ignore")
        writer.writeheader()
        for scene, rows in result["sweeps"].items():
            if scene not in DYNAMIC_BROAD_PHASE:
                continue
            for row in rows:
                for w in result["meta"]["affinity"]:
                    p, b = row[f"platformator_w{w}"], row[f"box2d_v3_w{w}"]
                    writer.writerow(dict(scenario=scene, bodies=row["n"], workers=w,
                                         platformator_step_ms=p["mean_ms"], box2d_step_ms=b["mean_ms"],
                                         **p["observations"], **b["observations"]))
    limits.check()


def select_cpus(args):
    allowed = os.sched_getaffinity(0)
    cpus = {}
    if args.workers_only != 6:
        single = min(allowed) if args.single_core is None else args.single_core
        if single not in allowed:
            raise ValueError("--single-core must be in the current CPU affinity mask")
        cpus[1] = str(single)
    if args.worker_cores and args.workers_only != 1:
        cores = [int(value) for value in args.worker_cores.split(",")]
        if len(cores) != 6 or len(set(cores)) != 6 or not set(cores) <= allowed:
            raise ValueError("--worker-cores requires six distinct allowed logical CPUs")
        cpus[6] = ",".join(map(str, cores))
    if args.workers_only is not None and args.workers_only not in cpus:
        raise ValueError(f"--workers-only {args.workers_only} requires corresponding core affinity flags")
    return cpus


def capture(args):
    timing = Timing(args.warmup_frames, args.measure_frames, args.repetitions)
    cpus = select_cpus(args)
    engines = engines_for(args)
    for engine in engines.values():
        if not engine.binary.is_file() or not os.access(engine.binary, os.X_OK):
            raise ValueError(f"Executable is unavailable: {engine.binary}. Build the cross_engine_benchmarks target "
                             "or check the supplied engine path.")

    output = args.output.resolve()
    if output.exists():
        raise ValueError(f"{output} already exists. Use --output to select a fresh directory.")
    output.mkdir(parents=True, exist_ok=False)
    limits = CaptureLimits([output])
    start = time.monotonic()
    sweeps = {s: args.counts or POPULATIONS[s] for s in (args.scenario or ["broad_phase"])}
    sources = ("run_cross_engine.py", "benchmark_data.py", "capture_limits.py", "box2d/CMakeLists.txt",
               "box2d/bench_box2d.cpp", "box2d/box2d_v3_world.h", "../src/benchmark/broadphaseworkload.h")
    if not args.native:
        sources += ("godot/comparison/bench.gd", "godot/comparison/bench.tscn", "godot/comparison/project.godot")
    if args.unity_player:
        sources += ("unity/Assets/Scripts/BenchmarkRunner.cs", "unity/ProjectSettings/Physics2DSettings.asset",
                    "unity/ProjectSettings/ProjectVersion.txt")
    folder = Path(__file__).resolve().parent
    cwd = args.platformator.resolve().parent
    meta = {
        "population_counts": sweeps, "warmup_steps": timing.warmup, "measure_steps": timing.measure, "repetitions": timing.repetitions,
        "fps": FPS, "affinity": cpus, "headless": True, "system": platform.platform(), "command": [sys.executable, *sys.argv],
        "platformator_disable_simd_solver": os.environ.get("PLATFORMATOR_DISABLE_SIMD_SOLVER"),
        "working_directory": str(cwd), "sdl_environment": SDL_ENV,
        "box2d_v3_version": "3.2.0", "box2d_v3_scheduler": "native",
        "box2d_v3_release": "https://github.com/erincatto/box2d/releases/tag/v3.2.0",
        "harness_sha256": {name: digest(folder / name) for name in sources},
        "solver_settings": {"platformator": "4 substeps", "box2d_v2": "10 velocity / 3 position iterations",
                            "box2d_v3": "4 substeps, runtime SIMD", "godot": "10 solver iterations",
                            **({"unity": "10 velocity / 3 position iterations"} if args.unity_player else {})},
    }
    if args.native:
        meta["solver_settings"] = {name: meta["solver_settings"][name] for name in ("platformator", "box2d_v3")}
    identities = {key: {"label": engine.label, "executable_sha256": digest(engine.binary),
                        "workers": engine.workers, "timed_scope": engine.timed_scope} for key, engine in engines.items()}
    dynamic = any(s in DYNAMIC_BROAD_PHASE for s in sweeps)
    if dynamic:
        meta["broad_phase"] = {
            "workload": "Dynamic, no gravity, no touching pairs. Timed steps include pre-step edits.",
            "platformator": "Diagnostic grid timing covers broad-phase updates during physics. Input edits and cleanup are included in the complete step.",
            "box2d_v3": "pairs includes contact creation. refit excludes asynchronous tree work.",
            "warnings": "Phase timings and contact counters have different definitions across engines."}
        for key, identity in identities.items():
            if key.startswith("box2d"):
                identity["timed_scope"] = "b2World_Step plus input edits for dynamic broad-phase scenes"
    result = {"meta": meta, "engines": identities, "sweeps": {}}
    with tempfile.TemporaryDirectory(dir=output) as user_data, (output / "commands.jsonl").open("x", encoding="utf-8") as commands:
        env = os.environ | SDL_ENV | {"XDG_DATA_HOME": user_data, "XDG_CONFIG_HOME": user_data}
        for scenario, counts in sweeps.items():
            result["sweeps"][scenario] = []
            for count in counts:
                print(f"{scenario} n={count:,}", flush=True)
                result["sweeps"][scenario].append(
                    capture_point(engines, cpus, scenario, count, output, commands, limits, env, identities, cwd, timing))
    meta["elapsed_seconds"] = time.monotonic() - start
    if dynamic:
        write_broad_phase_table(result, output / "broad_phase.csv", limits)
    write_report(output / REPORT_NAME, result, limits)
    print(f"Saved report, commands and raw samples in {output}")


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--platformator", type=Path, default=BENCHMARK_BUILD_DIR / "platformator_benchmark_runner")
    parser.add_argument("--box2d-dir", type=Path, default=BENCHMARK_BUILD_DIR)
    parser.add_argument("--godot", type=Path, help="Path to Godot 4.7.2 (default: godot or godot4 on PATH)")
    parser.add_argument("--unity-player", type=Path, help="Optional Unity 6000.3.22f1 benchmark player")
    parser.add_argument("--native", action="store_true", help="Only Platformator and Box2D 3.2.0 (automatic for dynamic broad-phase scenarios)")
    parser.add_argument("--warmup-frames", type=int, default=120)
    parser.add_argument("--measure-frames", type=int, help="Default 96 for dynamic broad-phase motion cycles, 30 otherwise")
    parser.add_argument("--repetitions", type=int, default=3)
    parser.add_argument("--counts", type=parse_counts, help="Comma-separated populations for the selected scenarios")
    parser.add_argument("--single-core", type=int, help="Pin one-worker variants to this logical CPU")
    parser.add_argument("--worker-cores", help="Enable six-worker variants on six comma-separated logical CPUs")
    parser.add_argument("--workers-only", type=int, choices=(1, 6), help="Restrict comparison to only one worker count")
    parser.add_argument("--scenario", choices=POPULATIONS, action="append", help="Select scenarios (default: broad_phase, repeat to include more)")
    parser.add_argument("--output", type=Path, default=DEFAULT_OUTPUT, help="Fresh capture directory (default: build/cross-engine)")
    args = parser.parse_args(argv)
    dynamic = any(s in DYNAMIC_BROAD_PHASE for s in args.scenario or ())
    if dynamic:
        args.native = True
    if args.measure_frames is None:
        args.measure_frames = 96 if dynamic else 30
    if args.warmup_frames < 0 or args.measure_frames < 1 or args.repetitions < 1:
        parser.error("Use nonnegative warmup and positive measurements and repetitions")
    if args.native and (args.godot or args.unity_player):
        parser.error("Native comparisons support only Platformator and Box2D 3.2.0")
    if not args.native and args.godot is None:
        godot = shutil.which("godot") or shutil.which("godot4")
        if godot is None:
            parser.error("Godot 4.7.2 is required. Install it on PATH or pass --godot.")
        args.godot = Path(godot)
    try:
        capture(args)
    except (OSError, RuntimeError, ValueError, KeyError, subprocess.CalledProcessError) as error:
        parser.exit(1, f"Capture stopped. {error}\n")


if __name__ == "__main__":
    main()
