"""Linux PMU comparison for the dynamic lanes broad-phase workload. Writes schema-7 pmu_report.json."""
import argparse
import csv
from datetime import datetime, timezone
import json
import math
import os
from pathlib import Path
import platform
import shlex
import statistics
import subprocess
import sys
import time

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(Path(__file__).resolve().parent))
from benchmark_data import SCHEMA_VERSION, SDL_ENV, digest
from capture_limits import CaptureLimits
from run_cross_engine import Engine, Timing, command_for, read_external, read_platformator

DEFAULT_DELTAS = {2048: 960, 4096: 576, 8192: 384, 65536: 192}
DEFAULT_CPUS = {1: "4", 6: "0,2,4,6,8,10"}
GROUPS = {
    "mem": ["cache-references", "cache-misses", "L1-dcache-load-misses", "dTLB-load-misses"],
    "cpu": ["cycles", "instructions", "branch-misses"],
}
SCENE = "broad_phase_dynamic"
REPS = 3


def counters(path, group):
    result = {}
    for row in csv.reader(path.read_text().splitlines(), delimiter=";"):
        if len(row) < 5:
            continue
        key = row[2].split(":")[0].strip()
        if key not in GROUPS[group]:
            continue
        if key in result or not row[2].strip().endswith(":u"):
            raise ValueError(f"Unexpected event in {path}: {row}")
        count, runtime, pct = int(row[0]), int(row[3]), float(row[4].strip().rstrip("%"))
        if count < 0 or runtime <= 0 or not 0 < pct <= 100:
            raise ValueError(f"Invalid counter in {path}: {row}")
        result[key] = count, runtime, pct
    if set(result) != set(GROUPS[group]):
        raise ValueError(f"Missing counters in {path}: {result}")
    return result


def save_csv(path, rows):
    if not rows:
        return
    with path.open("w", newline="") as f:
        writer = csv.DictWriter(f, fieldnames=list(rows[0]))
        writer.writeheader()
        writer.writerows(rows)


def parse_workers(raw):
    items = [int(x.strip()) for x in raw.split(",") if x.strip()]
    if not items or any(w not in DEFAULT_CPUS for w in items):
        raise argparse.ArgumentTypeError("Choose worker counts from 1,6")
    return list(dict.fromkeys(items))


def parse_counts(raw):
    items = [int(x.strip()) for x in raw.split(",") if x.strip()]
    if not items or any(n not in DEFAULT_DELTAS for n in items):
        raise argparse.ArgumentTypeError(f"Choose counts from {','.join(map(str, DEFAULT_DELTAS))}")
    return list(dict.fromkeys(items))


def summarize(out, export_csv=False):
    settings = json.loads((out / "settings.json").read_text())
    cpus = {int(k): v for k, v in settings["workers_cpus"].items()}
    deltas = {int(k): int(v) for k, v in settings["extra_steps"].items()}
    reps = int(settings["pairs"])
    baseline = int(settings["baseline"])
    pairs, totals, summary = [], [], []
    for w in cpus:
        for n, delta in deltas.items():
            for engine in ("platformator", "box2d_v3"):
                cfg = dict(workers=w, bodies=n, engine=engine)
                points = []
                for r in range(reps):
                    values, coverage = {}, []
                    for group in GROUPS:
                        pair = []
                        for steps in (baseline, baseline + delta):
                            stem = f"{engine}_w{w}-{n}-r{r+1}-{group}-{steps}"
                            stats = counters(out / "raw" / (stem + ".stat"), group)
                            pair.append(stats)
                            for key, (count, runtime, pct) in stats.items():
                                coverage.append(pct)
                                totals.append(dict(**cfg, rep=r + 1, steps=steps, event=key,
                                                   count=count, runtime_ns=runtime, running_pct=pct, run=stem))
                        for key in GROUPS[group]:
                            values[key] = (pair[1][key][0] - pair[0][key][0]) / (n * delta)
                    values["IPC"] = values["instructions"] / values["cycles"]
                    values["miss_pct"] = 100 * values["cache-misses"] / values["cache-references"]
                    if not all(math.isfinite(v) for v in values.values()):
                        raise ValueError(f"Nonfinite estimate for {cfg}")
                    points.append(values)
                    pairs.append(dict(**cfg, rep=r + 1, delta=delta, min_running_pct=min(coverage), **values))
                med = {k: statistics.median(row[k] for row in points) for k in points[0]}
                summary.append(dict(**cfg, **med))
                print(w, n, engine, *(f"{k}={v:.5f}" for k, v in med.items()))
    min_running = min(t["running_pct"] for t in totals)
    report = {
        "schema_version": SCHEMA_VERSION,
        "meta": settings,
        "min_running_pct": min_running,
        "summary": summary,
        "pairs": pairs,
        "counts": totals,
    }
    (out / "pmu_report.json").write_text(json.dumps(report, indent=2) + "\n")
    if export_csv:
        save_csv(out / "counts.csv", totals)
        save_csv(out / "pairs.csv", pairs)
        save_csv(out / "summary.csv", summary)
    print("Minimum counter running %", min_running)
    print("Negative differences", [(p["engine"], p["workers"], p["bodies"], p["rep"], k) for p in pairs
          for k in summary[0] if k in p and isinstance(p[k], (int, float)) and p[k] < 0])


def capture(build, out, workers, counts, export_csv=False):
    cpus = {w: DEFAULT_CPUS[w] for w in workers}
    deltas = {n: DEFAULT_DELTAS[n] for n in counts}
    engines = {}
    for w in cpus:
        engines[f"platformator_w{w}"] = Engine(build / "platformator_benchmark_runner", w, "Platformator", "complete_step")
        engines[f"box2d_v3_w{w}"] = Engine(build / "box2d_v3_benchmark_runner", w, "Box2D", "input edits + b2World_Step", "box2d_3.2.0")

    def query(*args):
        return subprocess.check_output(args, text=True).strip()

    first_cpu = cpus[workers[0]].split(",")[0]
    gov_path = Path(f"/sys/devices/system/cpu/cpu{first_cpu}/cpufreq/scaling_governor")
    meta = dict(
        start=datetime.now(timezone.utc).isoformat(),
        scenario=SCENE, hz=120, warmup=48, baseline=48,
        extra_steps=deltas, workers_cpus=cpus, pairs=REPS, groups=GROUPS,
        platform=platform.platform(),
        cpu=query("grep", "-m1", "model name", "/proc/cpuinfo"),
        perf=query("perf", "--version"),
        governor=gov_path.read_text().strip() if gov_path.exists() else "unknown",
        cache_events={k: Path("/sys/bus/event_source/devices/cpu/events", k).read_text().strip()
                      for k in GROUPS["mem"][:2] if Path("/sys/bus/event_source/devices/cpu/events", k).exists()},
        binaries={e.binary.name: digest(e.binary) for e in engines.values()},
        command=shlex.join(["python3", "-B", *sys.argv]), cwd=str(ROOT),
    )
    t0 = time.monotonic()
    out.mkdir(parents=True, exist_ok=False)
    limits = CaptureLimits([out])
    (out / "raw").mkdir()
    (out / "settings.json").write_text(json.dumps(meta, indent=2) + "\n")
    env = SDL_ENV | dict(LC_ALL="C", XDG_CONFIG_HOME=str(out), XDG_DATA_HOME=str(out))
    ids = {}
    runs = 0
    samples_total = 0
    with (out / "commands.sh").open("x") as commands:
        print("#!/usr/bin/env bash", "set -euo pipefail", "cd " + shlex.quote(str(build)),
              "export " + shlex.join([k + "=" + v for k, v in env.items()]), sep="\n", file=commands)
        for w in cpus:
            for n, delta in deltas.items():
                windows = (meta["baseline"], meta["baseline"] + delta)
                for r in range(REPS):
                    order = [key for key, e in engines.items() if e.workers == w]
                    if r % 2:
                        order.reverse()
                    for group, events in GROUPS.items():
                        for key in order:
                            engine = engines[key]
                            is_p = key.startswith("platformator")
                            for steps in (windows[::-1] if r % 2 else windows):
                                stem = f"{key}-{n}-r{r+1}-{group}-{steps}"
                                prefix = out / "raw" / stem
                                stat = prefix.with_suffix(".stat")
                                raw = prefix.with_suffix(".json")
                                log = prefix.with_suffix(".log")
                                timing = Timing(meta["warmup"], steps, REPS)
                                base = command_for(key, engine, cpus, SCENE, n, r, raw, timing)
                                cmd = [*base[:3], "perf", "stat", "-x", ";", "--no-big-num", "-o", str(stat), "-e",
                                       "{" + ",".join(event + ":u" for event in events) + "}", "--", *base[3:]]
                                print(shlex.join(cmd) + " > " + shlex.quote(str(log)) + " 2>&1", file=commands, flush=True)
                                with log.open("xb") as f:
                                    limits.run(cmd, cwd=build, env=os.environ | env, stdout=f, process_group=True)
                                counters(stat, group)
                                if is_p:
                                    identity, samples, _, _ = read_platformator(engine, SCENE, n, r, raw, timing)
                                else:
                                    identity, samples, _, _ = read_external(key, engine, SCENE, n, raw, log, timing)
                                if ids.setdefault(key, identity) != identity or len(samples) != steps or any(
                                        not math.isfinite(v) or v <= 0 for v in samples):
                                    raise ValueError(f"Invalid run {stem}")
                                runs += 1
                                samples_total += len(samples)
                                limits.check()
                    print(f"w={w} n={n} pair {r+1} of {REPS}, {runs} processes, {time.monotonic()-t0:.1f}s", flush=True)
    limits.check(reserve_bytes=300000)
    meta.update(identities=ids, processes=runs, measured_steps=samples_total, seconds=time.monotonic() - t0)
    (out / "settings.json").write_text(json.dumps(meta, indent=2) + "\n")
    summarize(out, export_csv=export_csv)
    limits.check()


def main(argv=None):
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("mode", choices=["capture", "summarize"])
    p.add_argument("--build", type=Path, default=ROOT / "build/thesis-native-release")
    p.add_argument("--output", type=Path, required=True)
    p.add_argument("--workers", type=parse_workers, default=[1],
                   help="Comma-separated worker counts from 1,6 (default: 1)")
    p.add_argument("--counts", type=parse_counts, default=[2048],
                   help="Comma-separated body counts from 2048,4096,8192,65536 (default: 2048)")
    p.add_argument("--export-csv", action="store_true", help="Also write optional CSV tables alongside pmu_report.json")
    args = p.parse_args(argv)
    if args.mode == "capture":
        capture(args.build.resolve(), args.output.resolve(), args.workers, args.counts, export_csv=args.export_csv)
    else:
        summarize(args.output.resolve(), export_csv=args.export_csv)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
