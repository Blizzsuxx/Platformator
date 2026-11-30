#!/usr/bin/env python3
"""Capture a focused headless Platformator, Box2D, Godot and optional Unity comparison."""

import argparse
import csv
from dataclasses import dataclass
import hashlib
import json
import math
import os
from pathlib import Path
import platform
import shlex
import shutil
import signal
import statistics
import subprocess
import sys
import tempfile
import time

from sweep_scaling import BENCHMARK_BUILD_DIR, SCHEMA_VERSION, CaptureLimits, load_manifest, parse_benchmark_csv


ROOT = Path(__file__).resolve().parents[2]
GODOT_PROJECT = Path(__file__).resolve().parent / "godot/comparison"
DEFAULT_OUTPUT = ROOT / "build/cross-engine"
REPORT_NAME = "cross_engine_comparison.json"
POPULATIONS = {
    "broad_phase": (100, 1000, 4000),
    "rigid_body_container": (100, 500, 2000),
    "ideal_world": (200, 1000, 5000),
}
WARMUP, MEASURE, REPS, FPS = 120, 30, 3, 120
SDL_ENV = {"SDL_VIDEODRIVER": "dummy", "SDL_AUDIODRIVER": "dummy", "SDL_RENDER_DRIVER": "software"}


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
    if args.unity_player:
        engines["unity_w1"] = Engine(args.unity_player, 1, "Unity 6.3 (Physics2D, 1T)", "Physics2D.Simulate",
                                     "unity_6000.3.22f1")
        if args.worker_cores:
            engines["unity_w6"] = Engine(args.unity_player, 6, "Unity 6.3 (Physics2D, 6T Jobs)",
                                         "Physics2D.Simulate", "unity_6000.3.22f1")
    return engines


def digest(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def wall_count(scenario, count):
    return {"broad_phase": 0, "rigid_body_container": 4, "ideal_world": 4 * ((count + 19) // 20)}[scenario]


def command_for(key, engine, cpus, scenario, count, repeat, raw):
    steps = ["--scenario", scenario, "--warmup-frames", str(WARMUP), "--measure-frames", str(MEASURE)]
    settings = [*steps, "--count", str(count), "--physics-fps", str(FPS)]
    workers = ["--workers", str(engine.workers)]
    iterations = ["--velocity-iterations", "10", "--position-iterations", "3"]
    if key.startswith("platformator"):
        population = {
            "broad_phase": ["--broad-count", str(count)],
            "rigid_body_container": ["--box-count", str(count // 2), "--circle-count", str(count - count // 2)],
            "ideal_world": ["--ideal-count", str(count)],
        }[scenario]
        flags = [*steps, *population, *workers, "--dt", repr(1 / FPS), "--seed", "0",
                 "--repetitions", str(REPS), "--run-index", str(repeat), "--csv-output", str(raw)]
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


def execute(command, cwd, log, limits, env):
    limits.check()
    with log.open("xb") as stdout:
        with subprocess.Popen(command, cwd=cwd, env=env, stdout=stdout,
                              stderr=subprocess.STDOUT, start_new_session=True) as child:
            try:
                code = limits.wait(child)
            finally:
                if child.poll() is None:
                    try:
                        os.killpg(child.pid, signal.SIGKILL)
                    except ProcessLookupError:
                        pass
    if code:
        raise RuntimeError(f"Exit {code} from {shlex.join(command)}. See {log}")


def read_platformator(engine, scenario, count, repeat, raw):
    manifest = load_manifest(raw)
    expected = {"scenario": scenario, "seed": 0, "workers": engine.workers, "dt": 1 / FPS, "warmup_steps": WARMUP,
                "measured_steps": MEASURE, "repetitions": REPS, "repetition_index": repeat, "rendering": False,
                "timing_eligible": True}
    build = manifest["build"]
    walls = wall_count(scenario, count)
    resolved = {
        "broad_phase": {"body_count": count},
        "rigid_body_container": {"box_count": count // 2, "circle_count": count - count // 2},
        "ideal_world": {"dynamic_body_count": count, "static_wall_count": walls},
    }[scenario]
    if any(manifest[k] != v for k, v in expected.items()) or any(
            manifest["resolved_parameters"][k] != v for k, v in resolved.items()):
        raise ValueError(f"Unexpected Platformator settings in {raw}")
    if (build["configuration"] != "Release" or build["sanitizer"] != "none"
            or build["work_probes"] or build["debug_tools"]):
        raise ValueError("Expected an uninstrumented Release Platformator build")
    parse_benchmark_csv(raw)
    sample_file = raw.with_suffix(".samples.csv")
    with sample_file.open(newline="", encoding="utf-8") as stream:
        rows = list(csv.DictReader(stream))
    if any(int(row["object_count"]) != count + walls for row in rows):
        raise ValueError(f"Unexpected Platformator population in {raw}")
    observations = {"mean_active_collisions": statistics.fmean(int(row["active_collision_count"]) for row in rows),
                    "mean_awake_dynamic_bodies": statistics.fmean(int(row["awake_dynamic_body_count"]) for row in rows)}
    return build, [int(row["complete_step_ns"]) / 1e6 for row in rows], observations, sample_file


def read_external(key, engine, scenario, count, raw, log):
    payload = next((json.loads(line) for line in log.read_text(errors="replace").splitlines()
                    if line.startswith('{"') and '"step_samples_ms"' in line), None)
    if payload is None:
        raise ValueError(f"No timing samples in {log}")
    expected = {"engine": engine.identifier, "scenario": scenario, "count": count, "dynamic_bodies": count,
                "static_bodies": wall_count(scenario, count), "warmup_frames": WARMUP,
                "measure_frames": MEASURE, "physics_fps": FPS}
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
    if any(payload.get(k) != v for k, v in expected.items()):
        raise ValueError(f"Unexpected {key} settings in {log}")
    raw.write_text(json.dumps(payload, indent=2) + "\n", encoding="utf-8")
    observations = {name: value for name, value in payload.items() if name.startswith("avg_")}
    return identity, payload["step_samples_ms"], observations, raw


def capture_point(engines, cpus, scenario, count, output, commands, limits, env, identities, cwd):
    group = output / "raw" / scenario / str(count)
    group.mkdir(parents=True)
    row = {"n": count, "walls": wall_count(scenario, count)}
    order = list(engines)
    for key in engines:
        row[key] = {"runs": []}
    for repeat in range(REPS):
        offset = (2 * repeat) % len(order)
        for key in order[offset:] + order[:offset]:
            engine = engines[key]
            is_platformator = key.startswith("platformator")
            suffix = "csv" if is_platformator else "json"
            raw = group / f"{key}-{repeat + 1}.{suffix}"
            log = raw.with_suffix(".log")
            command = command_for(key, engine, cpus, scenario, count, repeat, raw)
            commands.write(json.dumps({"command": command, "log": str(log.relative_to(output))}) + "\n")
            commands.flush()
            execute(command, cwd, log, limits, env)
            if is_platformator:
                identity, samples, observations, sample_file = read_platformator(engine, scenario, count, repeat, raw)
            else:
                identity, samples, observations, sample_file = read_external(key, engine, scenario, count, raw, log)
            if len(samples) != MEASURE or any(not math.isfinite(value) or value <= 0 for value in samples):
                raise ValueError(f"Invalid timing samples in {log}")
            limits.check()
            if identities[key].setdefault("identity", identity) != identity:
                raise ValueError(f"Build identity changed for {key}")
            row[key]["runs"].append({
                "mean_ms": statistics.fmean(samples), "median_ms": statistics.median(samples),
                "p95_ms": sorted(samples)[math.ceil(0.95 * MEASURE) - 1],
                "raw": str(sample_file.relative_to(output)), "sample_sha256": digest(sample_file),
                "observations": observations,
            })
            log.unlink()
            raw.with_suffix(".godot.log").unlink(missing_ok=True)
    for key in engines:
        for metric in ("mean_ms", "median_ms", "p95_ms"):
            row[key][metric] = statistics.fmean(run[metric] for run in row[key]["runs"])
    return row


def select_cpus(args):
    allowed = os.sched_getaffinity(0)
    single = min(allowed) if args.single_core is None else args.single_core
    if single not in allowed:
        raise ValueError("--single-core must be in the current CPU affinity mask")
    cpus = {1: str(single)}
    if args.worker_cores:
        cores = [int(value) for value in args.worker_cores.split(",")]
        if len(cores) != 6 or len(set(cores)) != 6 or not set(cores) <= allowed:
            raise ValueError("--worker-cores requires six distinct allowed logical CPUs")
        cpus[6] = ",".join(map(str, cores))
    return cpus


def capture(args):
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
    sweeps = {s: POPULATIONS[s] for s in (args.scenario or POPULATIONS)}
    sources = ("run_cross_engine.py", "sweep_scaling.py", "box2d/CMakeLists.txt",
               "box2d/bench_common.h", "box2d/bench_box2d_v2.cpp", "box2d/bench_box2d_v3.cpp",
               "godot/comparison/bench.gd", "godot/comparison/bench.tscn", "godot/comparison/project.godot")
    if args.unity_player:
        sources += ("unity/Assets/Scripts/BenchmarkRunner.cs", "unity/ProjectSettings/Physics2DSettings.asset",
                    "unity/ProjectSettings/ProjectVersion.txt")
    folder = Path(__file__).resolve().parent
    cwd = args.platformator.resolve().parent
    meta = {
        "population_counts": sweeps, "warmup_steps": WARMUP, "measure_steps": MEASURE, "repetitions": REPS,
        "fps": FPS, "affinity": cpus, "headless": True, "system": platform.platform(), "command": [sys.executable, *sys.argv],
        "working_directory": str(cwd), "sdl_environment": SDL_ENV,
        "box2d_v3_version": "3.2.0", "box2d_v3_scheduler": "native",
        "box2d_v3_release": "https://github.com/erincatto/box2d/releases/tag/v3.2.0",
        "harness_sha256": {name: digest(folder / name) for name in sources},
        "solver_settings": {"platformator": "4 substeps", "box2d_v2": "10 velocity / 3 position iterations",
                            "box2d_v3": "4 substeps, runtime SIMD", "godot": "10 solver iterations",
                            **({"unity": "10 velocity / 3 position iterations"} if args.unity_player else {})},
    }
    identities = {key: {"label": engine.label, "executable_sha256": digest(engine.binary),
                        "workers": engine.workers, "timed_scope": engine.timed_scope} for key, engine in engines.items()}
    result = {"schema_version": SCHEMA_VERSION, "meta": meta, "engines": identities, "sweeps": {}}
    with tempfile.TemporaryDirectory(dir=output) as user_data, (output / "commands.jsonl").open("x", encoding="utf-8") as commands:
        env = os.environ | SDL_ENV | {"XDG_DATA_HOME": user_data, "XDG_CONFIG_HOME": user_data}
        for scenario, counts in sweeps.items():
            result["sweeps"][scenario] = []
            for count in counts:
                print(f"{scenario} n={count:,}", flush=True)
                result["sweeps"][scenario].append(
                    capture_point(engines, cpus, scenario, count, output, commands, limits, env, identities, cwd))
    meta["elapsed_seconds"] = time.monotonic() - start
    report = json.dumps(result, indent=2) + "\n"
    limits.check(reserve_bytes=len(report.encode()))
    (output / REPORT_NAME).write_text(report, encoding="utf-8")
    print(f"Saved report, commands and raw samples in {output}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--platformator", type=Path, default=BENCHMARK_BUILD_DIR / "platformator_benchmark_runner")
    parser.add_argument("--box2d-dir", type=Path, default=BENCHMARK_BUILD_DIR)
    parser.add_argument("--godot", type=Path, help="Path to Godot 4.7.2 (default: godot or godot4 on PATH)")
    parser.add_argument("--unity-player", type=Path, help="Optional Unity 6000.3.22f1 benchmark player")
    parser.add_argument("--single-core", type=int, help="Pin one-worker variants to this logical CPU")
    parser.add_argument("--worker-cores", help="Enable six-worker variants on six comma-separated logical CPUs")
    parser.add_argument("--scenario", choices=POPULATIONS, action="append", help="Select scenarios (default: all three)")
    parser.add_argument("--output", type=Path, default=DEFAULT_OUTPUT, help="Fresh capture directory (default: build/cross-engine)")
    args = parser.parse_args()
    if args.godot is None:
        local_godot = ROOT / "build/cross-engine-tools/godot"
        godot = shutil.which("godot") or shutil.which("godot4") or shutil.which(str(local_godot))
        if godot is None:
            parser.error("Godot 4.7.2 is required. Install it on PATH or pass --godot.")
        args.godot = Path(godot)
    try:
        capture(args)
    except (OSError, RuntimeError, ValueError, KeyError) as error:
        parser.exit(1, f"Capture stopped. {error}\n")


if __name__ == "__main__":
    main()
