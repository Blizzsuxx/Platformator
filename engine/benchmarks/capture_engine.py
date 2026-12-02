#!/usr/bin/env python3
"""Capture a focused Platformator baseline and compare matching captures."""

import argparse
import csv
import hashlib
import json
import os
from pathlib import Path

from sweep_scaling import BENCHMARK_BUILD_DIR, CaptureLimits, RENDER_PROFILES, load_manifest, main as sweep


ENVIRONMENT = {"SDL_VIDEODRIVER": "dummy", "SDL_AUDIODRIVER": "dummy", "SDL_RENDER_DRIVER": "software"}
PHYSICS_WORKLOADS = (("rigid_body_container", 500), ("persistent_contacts", 128), ("moving_add_and_remove", 10))


def capture(runner, output):
    runner = runner.resolve(strict=True)
    runner_hash = hashlib.sha256(runner.read_bytes()).hexdigest()
    output.mkdir(parents=True, exist_ok=False)
    limits = CaptureLimits([output])
    controls = {"environment": ENVIRONMENT, "cpu_affinity": sorted(os.sched_getaffinity(0))
                if hasattr(os, "sched_getaffinity") else None}
    report = {"format_version": 1, "runner": str(runner), "runner_sha256": runner_hash,
              "controls": controls, "workloads": {}}
    common = ["--runner", str(runner), "--workers", "1", "--seed", "0", "--warmup-frames", "120",
              "--measure-frames", "360", "--repetitions", "5"]
    workloads = [(profile, "render_culling", 1000, ["--render-profile", profile]) for profile in RENDER_PROFILES]
    workloads += [(scenario, scenario, count, []) for scenario, count in PHYSICS_WORKLOADS]
    for name, scenario, count, settings in workloads:
        summary = output / f"{name}.csv"
        command = common + ["--scenario", scenario, "--counts", str(count), "--output", str(summary)] + settings
        sweep(command, limits=limits, env={**os.environ, **ENVIRONMENT})
        with summary.open(newline="", encoding="utf-8") as handle:
            row = next(csv.DictReader(handle))
        manifest = load_manifest(output / row["raw_directory"] / "run-00.csv")
        build = manifest["build"]
        if report.setdefault("build", build) != build:
            raise ValueError("Benchmark build changed during capture")
        for key in ("machine", "dependencies", "boundaries"):
            if controls.setdefault(key, manifest[key]) != manifest[key]:
                raise ValueError(f"Benchmark {key} changed during capture")
        if scenario == "render_culling":
            texture = Path(manifest["asset_root"]) / Path(manifest["resolved_parameters"]["texture"]).relative_to("assets")
            texture_hash = hashlib.sha256(texture.read_bytes()).hexdigest()
            if controls.setdefault("render_texture_sha256", texture_hash) != texture_hash:
                raise ValueError("Render fixture texture changed during capture")
        scopes = ("render", "complete_step") if scenario == "render_culling" else ("complete_step", "physics")
        report["workloads"][name] = {
            "scenario": scenario, "count": count, "summary": summary.name,
            "settings": {**json.loads(row["comparison_workload"]), "resolved_parameters": manifest["resolved_parameters"],
                         "workers": manifest["workers"], "seed": manifest["seed"], "warmup_steps": manifest["warmup_steps"],
                         "measured_steps": manifest["measured_steps"], "repetitions": manifest["repetitions"]},
            "median_of_process_means_ms": {scope: float(row[f"{scope}_run_median_ms"]) for scope in scopes},
            "mean_of_process_p95_ms": {scope: float(row[f"{scope}_p95_ms"]) for scope in scopes},
        }
    if hashlib.sha256(runner.read_bytes()).hexdigest() != runner_hash:
        raise ValueError("Benchmark executable changed during capture")
    contents = (json.dumps(report, indent=2) + "\n").encode("utf-8")
    limits.check(reserve_bytes=len(contents))
    with (output / "report.json").open("xb") as handle:
        handle.write(contents)


def compare(before, after):
    reports = [json.loads((directory / "report.json").read_text(encoding="utf-8")) for directory in (before, after)]
    baseline, candidate = reports
    if any(report["format_version"] != 1 for report in reports):
        raise ValueError("Unsupported engine report version")
    if baseline["controls"] != candidate["controls"]:
        raise ValueError("Capture controls differ: use the same machine, affinity, SDL environment and timing boundaries")
    for key in ("compiler", "flags", "configuration", "sanitizer", "work_probes", "debug_tools"):
        if baseline["build"][key] != candidate["build"][key]:
            raise ValueError(f"Capture builds differ in {key}")
    for key in ("debug_logging", "debug_draw"):
        # Older builds enabled or disabled both features together.
        old, new = (report["build"].get(key, report["build"]["debug_tools"]) for report in reports)
        if old != new:
            raise ValueError(f"Capture builds differ in {key}")
    if baseline["workloads"].keys() != candidate["workloads"].keys():
        raise ValueError("Capture workload lists differ")

    lines = ["# Engine benchmark comparison", "", f"Before source SHA-256 `{baseline['build']['source_sha256']}`",
             "", f"After source SHA-256 `{candidate['build']['source_sha256']}`", "",
             "Times are medians of process means. Positive changes indicate slower timings.", "",
             "| Workload | Scope | Before (ms) | After (ms) | Change |",
             "| --- | --- | ---: | ---: | ---: |"]
    for name, old in baseline["workloads"].items():
        new = candidate["workloads"][name]
        if any(old[key] != new[key] for key in ("scenario", "count", "settings")):
            raise ValueError(f"Capture settings differ for {name}")
        for scope, old_ms in old["median_of_process_means_ms"].items():
            new_ms = new["median_of_process_means_ms"][scope]
            change = f"{(new_ms / old_ms - 1):+.1%}" if old_ms else "n/a"
            lines.append(f"| {name} | {scope} | {old_ms:.6f} | {new_ms:.6f} | {change} |")
    return "\n".join(lines) + "\n"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    subcommands = parser.add_subparsers(dest="command", required=True)
    capture_parser = subcommands.add_parser("capture")
    capture_parser.add_argument("--runner", type=Path, default=BENCHMARK_BUILD_DIR / "platformator_benchmark_runner")
    capture_parser.add_argument("--output", type=Path, required=True)
    compare_parser = subcommands.add_parser("compare")
    compare_parser.add_argument("before", type=Path)
    compare_parser.add_argument("after", type=Path)
    compare_parser.add_argument("--output", type=Path)
    args = parser.parse_args()
    if args.command == "capture":
        capture(args.runner, args.output.resolve())
    else:
        report = compare(args.before, args.after)
        if args.output:
            with args.output.open("x", encoding="utf-8") as handle:
                handle.write(report)
        else:
            print(report, end="")


if __name__ == "__main__":
    main()
