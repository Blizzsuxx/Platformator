"""Capture one paired Box2D v3.2.0 and Platformator physics workload."""

import argparse
import json
import os
from pathlib import Path
import platform
import statistics
import subprocess
import sys

from benchmark_data import (BENCHMARK_BUILD_DIR, SDL_ENV, digest, read_run, require_schema,
                            validate_samples, write_report)
from capture_limits import CaptureLimits


ENGINES = ("Box2D v3.2.0", "Platformator")
UPSTREAM_FPS = 60
SCENES = {"large_pyramid": (5050, 1), "many_pyramids": (22000, 20), "smash": (9601, 0)}
BOX2D_COMMIT = "178495ba35695aefe9c321e569d2277f06db3b90"


def capture_run(budget, command, output, environment):
    budget.check()
    diagnostics = output.with_suffix(".stderr.log")
    with output.open("xb") as stdout, diagnostics.open("xb") as stderr:
        budget.run(command, stdout=stdout, stderr=stderr, env=environment)
    if diagnostics.stat().st_size == 0:
        diagnostics.unlink()


def read_box2d_run(path, args):
    run = json.loads(path.read_text(encoding="utf-8"))
    require_schema(run)
    validate_samples(run.get("samples_ns"), args.measure_steps)
    expected = {"scenario": args.scenario, "workers": args.workers, "dt_seconds": 1 / UPSTREAM_FPS,
                "warmup_steps": args.warmup_steps, "measure_steps": args.measure_steps}
    if any(run[key] != value for key, value in expected.items()):
        raise RuntimeError("Unexpected Box2D run settings")
    identity = run["identity"]
    if (identity["engine"] != "Box2D v3.2.0" or identity["configuration"] != "Release"
            or identity["commit"] != BOX2D_COMMIT):
        raise RuntimeError("Expected a Release build of the bundled Box2D v3.2.0 sources")

    dynamic, static_shapes = SCENES[args.scenario]
    static_bodies = min(static_shapes, 1)
    for boundary in ("initial", "before_measurement", "after_measurement"):
        state = run[boundary]
        awake = state["awake_dynamic_bodies"]
        if (state["bodies"] != dynamic + static_bodies or state["shapes"] != dynamic + static_shapes
                or not 0 <= awake <= dynamic):
            raise RuntimeError(f"Unexpected Box2D population at {boundary}")
        if args.scenario != "smash" and awake != dynamic:
            raise RuntimeError(f"Sleeping bodies in Box2D pyramid at {boundary}")
    if args.scenario == "smash" and run["initial"]["awake_dynamic_bodies"] != 1:
        raise RuntimeError("Expected only the projectile to start awake in Box2D smash")
    return identity, run["samples_ns"]


def read_platformator_run(path, args, repetition):
    expected = {"scenario": args.scenario, "workers": args.workers, "effective_workers": args.workers, "dt": 1 / UPSTREAM_FPS,
                "warmup_steps": args.warmup_steps, "measured_steps": args.measure_steps,
                "repetitions": args.repetitions, "repetition_index": repetition - 1,
                "rendering": False, "render_samples": 0, "timing_eligible": True}
    run = read_run(path, expected=expected, collect_steps=True)
    resolved = run.manifest["resolved_parameters"]
    dynamic, static = SCENES[args.scenario]
    if (resolved["box2d_release"] != "v3.2.0" or resolved["dynamic_body_count"] != dynamic
            or resolved["static_body_count"] != static):
        raise RuntimeError("Unexpected Platformator Box2D scene layout")
    return {**run.manifest["build"], "engine": "Platformator", "timed_scope": "complete_step"}, run.step_ns


def capture(args):
    runners = dict(zip(ENGINES, (args.box2d.resolve(strict=True), args.platformator.resolve(strict=True))))
    output = args.output.resolve()
    if output.exists():
        raise ValueError(f"{output} already exists. Use --output to select a fresh directory.")
    output.mkdir(parents=True, exist_ok=False)
    budget = CaptureLimits([output])
    settings = ["--scenario", args.scenario, "--workers", str(args.workers)]
    commands = {engine: [] for engine in ENGINES}
    report = {"scenario": args.scenario, "workers": args.workers, "fps": UPSTREAM_FPS, "warmup_steps": args.warmup_steps,
              "measure_steps": args.measure_steps, "repetitions": args.repetitions,
              "capture_command": sys.argv, "commands": commands, "sdl_environment": SDL_ENV,
              "system": platform.platform(), "cpu_affinity": sorted(os.sched_getaffinity(0))
              if hasattr(os, "sched_getaffinity") else None, "engines": {}}
    cpu_info = Path("/proc/cpuinfo")
    if cpu_info.is_file():
        report["cpu_model"] = next((line.partition(":")[2].strip() for line in cpu_info.read_text().splitlines()
                                    if line.startswith("model name")), None)
    for engine, path in runners.items():
        report["engines"][engine] = {"executable_sha256": digest(path), "runs": []}

    # Alternate process order between repetitions on the same inherited CPU affinity.
    for repetition in range(1, args.repetitions + 1):
        for engine in ENGINES if repetition % 2 else reversed(ENGINES):
            command = [str(runners[engine]), *settings]
            if engine == "Box2D v3.2.0":
                raw = output / f"box2d-{repetition}.json"
                command += ["--warmup-steps", str(args.warmup_steps), "--measure-steps", str(args.measure_steps)]
                capture_run(budget, command, raw, os.environ | SDL_ENV)
                identity, samples = read_box2d_run(raw, args)
            else:
                raw = output / f"platformator-{repetition}.json"
                stdout = raw.with_suffix(".log")
                command += ["--warmup-frames", str(args.warmup_steps), "--measure-frames", str(args.measure_steps),
                            "--dt", str(1 / UPSTREAM_FPS), "--repetitions", str(args.repetitions),
                            "--run-index", str(repetition - 1), "--output", str(raw)]
                capture_run(budget, command, stdout, os.environ | SDL_ENV)
                identity, samples = read_platformator_run(raw, args, repetition)
                stdout.unlink()
            commands[engine].append(command)
            engine_report = report["engines"][engine]
            if engine_report.setdefault("identity", identity) != identity:
                raise RuntimeError(f"Build identity changed during the {engine} comparison")
            engine_report["runs"].append({"file": raw.name,
                                          "median_ms": statistics.median(samples) / 1e6})
    for engine_report in report["engines"].values():
        engine_report["median_of_run_medians_ms"] = statistics.median(run["median_ms"] for run in engine_report["runs"])
    write_report(output / "report.json", report, budget)
    for engine, result in report["engines"].items():
        print(f"{engine}: {result['median_of_run_medians_ms']:.3f} ms/step (median of run medians)")


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--platformator", type=Path, default=BENCHMARK_BUILD_DIR / "platformator_benchmark_runner")
    parser.add_argument("--box2d", type=Path, default=BENCHMARK_BUILD_DIR / "box2d_upstream_reference_runner")
    parser.add_argument("--output", type=Path, help="Fresh capture directory (default: build/box2d-native/<scenario>)")
    parser.add_argument("--scenario", choices=SCENES, default="large_pyramid")
    parser.add_argument("--workers", type=int, metavar="1–32", default=1)
    parser.add_argument("--repetitions", type=int, default=3)
    parser.add_argument("--warmup-steps", type=int, help="Warmup steps (default 65 for smash, 5 otherwise)")
    parser.add_argument("--measure-steps", type=int, default=30)
    args = parser.parse_args(argv)
    if args.output is None:
        args.output = BENCHMARK_BUILD_DIR.parent / "box2d-native" / args.scenario
    if args.warmup_steps is None:
        args.warmup_steps = 65 if args.scenario == "smash" else 5
    if not 1 <= args.workers <= 32:
        parser.error("Provide 1–32 workers")
    if args.repetitions < 1 or not 0 <= args.warmup_steps <= 100000 or not 1 <= args.measure_steps <= 100000:
        parser.error("Provide positive repetitions and measured steps, and 0–100000 warmup steps")
    try:
        capture(args)
    except (OSError, RuntimeError, ValueError, KeyError, subprocess.CalledProcessError) as error:
        parser.exit(1, f"Capture stopped. {error}\n")


if __name__ == "__main__":
    main()
