"""Linux PMU comparison for the dynamic lanes in thesis Table 5.4. Run from the repo root."""
import argparse, csv, json, math, os, platform, shlex, shutil, statistics, subprocess, sys, time
from pathlib import Path
from datetime import datetime, timezone

ROOT = Path.cwd()
sys.path.insert(0, str(ROOT / "engine/benchmarks"))
from benchmark_data import SDL_ENV, digest
from capture_limits import CaptureLimits
from run_cross_engine import Engine, Timing, command_for, read_platformator, read_external

DELTAS = {2048: 960, 8192: 384, 65536: 192}
CPUS = {1: "4", 6: "0,2,4,6,8,10"}
GROUPS = {"mem": ["cache-references", "cache-misses", "L1-dcache-load-misses", "dTLB-load-misses"],
          "cpu": ["cycles", "instructions", "branch-misses"]}
SCENE = "broad_phase_dynamic"
REPS = 3

def counters(path, group):
    result = {}
    for row in csv.reader(path.read_text().splitlines(), delimiter=";"):
        if len(row) < 5: continue
        key = row[2].split(":")[0].strip()
        if key not in GROUPS[group]: continue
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
    with path.open("w", newline="") as f:
        writer = csv.DictWriter(f, fieldnames=list(rows[0]))
        writer.writeheader()
        writer.writerows(rows)

def summarize(out):
    pairs, totals, summary = [], [], []
    for w in CPUS:
        for n, delta in DELTAS.items():
            for engine in ("platformator", "box2d_v3"):
                cfg = dict(workers=w, bodies=n, engine=engine)
                points = []
                for r in range(REPS):
                    values, coverage = {}, []
                    for group in GROUPS:
                        pair = []
                        for steps in (48, 48+delta):
                            stem = f"{engine}_w{w}-{n}-r{r+1}-{group}-{steps}"
                            stats = counters(out / "raw" / (stem+".stat"), group)
                            pair.append(stats)
                            for key, (count, runtime, pct) in stats.items():
                                coverage.append(pct)
                                totals.append(dict(**cfg, rep=r+1, steps=steps, event=key,
                                                   count=count, runtime_ns=runtime, running_pct=pct, run=stem))
                        for key in GROUPS[group]:
                            values[key] = (pair[1][key][0] - pair[0][key][0]) / (n * delta)
                    values["IPC"] = values["instructions"] / values["cycles"]
                    values["miss_pct"] = 100 * values["cache-misses"] / values["cache-references"]
                    if not all(math.isfinite(v) for v in values.values()):
                        raise ValueError(f"Nonfinite estimate for {cfg}")
                    points.append(values)
                    pairs.append(dict(**cfg, rep=r+1, delta=delta, min_running_pct=min(coverage), **values))
                med = {k: statistics.median(row[k] for row in points) for k in points[0]}
                summary.append(dict(**cfg, **med))
                print(w, n, engine, *(f"{k}={v:.5f}" for k,v in med.items()))
    save_csv(out/"counts.csv", totals)
    save_csv(out/"pairs.csv", pairs)
    save_csv(out/"summary.csv", summary)
    print("Minimum counter running %", min(t["running_pct"] for t in totals))
    print("Negative differences", [(p["engine"],p["workers"],p["bodies"],p["rep"],k) for p in pairs
          for k in med if p[k] < 0])

def capture(build, out):
    engines = {}
    for w in CPUS:
        engines[f"platformator_w{w}"] = Engine(build/"platformator_benchmark_runner", w, "Platformator", "complete_step")
        engines[f"box2d_v3_w{w}"] = Engine(build/"box2d_v3_benchmark_runner", w, "Box2D", "input edits + b2World_Step", "box2d_3.2.0")
    def query(*args):
        return subprocess.check_output(args, text=True).strip()
    meta = dict(start=datetime.now(timezone.utc).isoformat(), scenario=SCENE, hz=120, warmup=48, baseline=48,
                extra_steps=DELTAS, workers_cpus=CPUS, pairs=REPS, groups=GROUPS, platform=platform.platform(),
                cpu=query("grep","-m1","model name","/proc/cpuinfo"), perf=query("perf","--version"),
                governor=Path("/sys/devices/system/cpu/cpu4/cpufreq/scaling_governor").read_text().strip(),
                cache_events={k:Path("/sys/bus/event_source/devices/cpu/events",k).read_text().strip()
                              for k in GROUPS["mem"][:2] if Path("/sys/bus/event_source/devices/cpu/events",k).exists()},
                binaries={e.binary.name:digest(e.binary) for e in engines.values()},
                command=shlex.join(["python3","-B",*sys.argv]), cwd=str(ROOT))
    t0 = time.monotonic()
    out.mkdir(parents=True, exist_ok=False)
    limits = CaptureLimits([out])
    (out/"raw").mkdir()
    shutil.copyfile(__file__, out/"thesis_pmu.py")
    (out/"settings.json").write_text(json.dumps(meta, indent=2)+"\n")
    env = SDL_ENV | dict(LC_ALL="C", XDG_CONFIG_HOME=str(out), XDG_DATA_HOME=str(out))
    ids = {}
    runs = 0
    samples_total = 0
    with (out/"commands.sh").open("x") as commands:
        print("# Command log. To replay under the capture limits, use thesis_pmu.py with a new output directory.",
              "set -euo pipefail", "cd "+shlex.quote(str(build)),
              "export "+shlex.join([k+"="+v for k,v in env.items()]), sep="\n", file=commands)
        for w in CPUS:
            for n, delta in DELTAS.items():
                for r in range(REPS):
                    order = [key for key,e in engines.items() if e.workers == w]
                    if r%2: order.reverse()
                    for group, events in GROUPS.items():
                        for key in order:
                            engine = engines[key]
                            is_p = key.startswith("platformator")
                            for steps in ((48+delta,48) if r%2 else (48,48+delta)):
                                stem = f"{key}-{n}-r{r+1}-{group}-{steps}"
                                prefix = out/"raw"/stem
                                stat = prefix.with_suffix(".stat")
                                raw = prefix.with_suffix(".csv" if is_p else ".json")
                                log = prefix.with_suffix(".log")
                                timing = Timing(48,steps,REPS)
                                base = command_for(key,engine,CPUS,SCENE,n,r,raw,timing)
                                cmd = [*base[:3],"perf","stat","-x",";","--no-big-num","-o",str(stat),"-e",
                                       "{"+",".join(event+":u" for event in events)+"}","--",*base[3:]]
                                print(shlex.join(cmd)+" > "+shlex.quote(str(log))+" 2>&1",file=commands,flush=True)
                                with log.open("xb") as f:
                                    limits.run(cmd, cwd=build, env=os.environ|env, stdout=f, process_group=True)
                                counters(stat,group)
                                if is_p:
                                    identity, samples, _, _ = read_platformator(engine,SCENE,n,r,raw,timing)
                                else:
                                    identity, samples, _, _ = read_external(key,engine,SCENE,n,raw,log,timing)
                                if ids.setdefault(key,identity) != identity or len(samples)!=steps or any(
                                        not math.isfinite(v) or v<=0 for v in samples):
                                    raise ValueError(f"Invalid run {stem}")
                                runs += 1
                                samples_total += len(samples)
                                limits.check()
                    print(f"w={w} n={n} pair {r+1} of {REPS}, {runs} processes, {time.monotonic()-t0:.1f}s",flush=True)
    limits.check(reserve_bytes=300000)
    summarize(out)
    meta.update(identities=ids,processes=runs,measured_steps=samples_total,seconds=time.monotonic()-t0)
    (out/"settings.json").write_text(json.dumps(meta,indent=2)+"\n")
    limits.check()

if __name__ == "__main__":
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("mode",choices=["capture","summarize"])
    p.add_argument("--build",type=Path,default=ROOT/"build/thesis-native-release")
    p.add_argument("--output",type=Path,required=True)
    args = p.parse_args()
    if args.mode=="capture": capture(args.build.resolve(),args.output.resolve())
    else: summarize(args.output.resolve())
