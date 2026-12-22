#!/usr/bin/env python3
"""Plot standardized schema-7 upstream Box2D and Linux PMU reports in the thesis style."""
import argparse
from contextlib import nullcontext
import json
from pathlib import Path
import statistics

import matplotlib
matplotlib.use("Agg")
import matplotlib.pyplot as plt
from matplotlib.backends.backend_pdf import PdfPages
from matplotlib.ticker import FuncFormatter
import numpy as np

from benchmark_data import require_schema
from capture_box2d_upstream import UPSTREAM_FPS
from plot_cross_engine import GREY, INK, NATIVE_COLORS, fmt_num, header, legend_row, setup_thesis_style, style_axis


def plot_box2d(report, output_dir, languages=("en",), pdf=False):
    require_schema(report)
    setup_thesis_style()
    scene = report["scenario"]
    workers = report["workers"]
    fps = report.get("fps", UPSTREAM_FPS)
    budget_ms = 1000 / fps
    repetitions = report["repetitions"]
    engines = [("Platformator", NATIVE_COLORS[0]), ("Box2D v3.2.0", NATIVE_COLORS[1])]
    display = {"Platformator": "Platformator", "Box2D v3.2.0": "Box2D 3.2.0"}
    if any(len(report["engines"][key]["runs"]) != repetitions for key, _ in engines):
        raise ValueError("Run counts do not match the reported repetitions")
    for lang in languages:
        sr = lang == "sr"
        folder = output_dir / lang
        folder.mkdir(parents=True, exist_ok=True)
        with PdfPages(folder / f"{scene}_w{workers}.pdf") if pdf else nullcontext() as doc:
            fig, ax = plt.subplots(figsize=(10.6, 4.7))
            fig.subplots_adjust(left=0.19, right=0.86, bottom=0.24, top=0.73)
            header(
                fig,
                f"{scene} (w = {workers})  /  medijana koraka" if sr else f"{scene} (w = {workers})  /  median step time",
                f"Trake prikazuju medijanu medijana pokretanja. Svaka tačka predstavlja jedno pokretanje (n = {repetitions})." if sr
                else f"Bars show the median of run medians. Each dot represents one run (n = {repetitions}).",
            )
            yy = [1.0, 0.15]
            all_vals = [r["median_ms"] for key, _ in engines for r in report["engines"][key]["runs"]]
            maxx = max(all_vals)
            for y, (key, color) in zip(yy, engines):
                vals = [r["median_ms"] for r in report["engines"][key]["runs"]]
                med = statistics.median(vals)
                ax.barh(y, med, height=0.50, color=color, alpha=0.86)
                ax.scatter(vals, y + np.linspace(-0.14, 0.14, len(vals)), s=38, facecolor=INK, edgecolor="white", zorder=4)
                ax.text(maxx * 1.04, y, fmt_num(med, ".3f", sr) + " ms", ha="left", va="center",
                        weight="bold", color=color, fontsize=11.5)
            ax.axvline(budget_ms, color="#6B7A88", ls=":", lw=1.3, zorder=2)
            budget = fmt_num(budget_ms, ".2f", sr)
            ax.text(budget_ms - 0.18, 1.38, f"Budžet {budget} ms ({fps} Hz)" if sr else f"{budget} ms budget ({fps} Hz)",
                    ha="right", va="bottom", fontsize=8.5, color=GREY)
            ax.set_yticks(yy, [f"{display[k]}  ·  w = {workers}" for k, _ in engines])
            ax.set_xlim(0, max(maxx, budget_ms) * 1.06)
            ax.set_ylim(-0.35, 1.55)
            ax.tick_params(length=0, pad=8)
            ax.grid(axis="x", color="#DBE4EB", lw=0.85)
            ax.xaxis.set_major_formatter(FuncFormatter(lambda v, _: fmt_num(v, "g", sr)))
            ax.set_xlabel("Vreme koraka (ms)" if sr else "Step time (ms)")
            footer = (f"{fps} Hz  ·  {report['warmup_steps']} zagrevanja + {report['measure_steps']} merenih koraka" if sr
                      else f"{fps} Hz  ·  {report['warmup_steps']} warmup + {report['measure_steps']} measured steps")
            if scene == "many_pyramids":
                footer += "  ·  Platformator koristi tanke pravougaone podloge" if sr else "  ·  Platformator uses thin box floors"
            fig.text(0.069, 0.045, footer, color=GREY, fontsize=9.0)
            fig.savefig(folder / f"{scene}_w{workers}.png", dpi=200)
            if doc is not None:
                doc.savefig(fig)
            plt.close(fig)


def plot_pmu(report, output_dir, languages=("en",), pdf=False, worker=None):
    require_schema(report)
    setup_thesis_style()
    rows = report["summary"]
    workers = sorted({int(r["workers"]) for r in rows})
    selected = workers if worker is None else [worker]
    meta = report["meta"]
    baseline, warmup = meta["baseline"], meta["warmup"]
    for lang in languages:
        sr = lang == "sr"
        folder = output_dir / lang
        folder.mkdir(parents=True, exist_ok=True)
        with PdfPages(folder / "pmu_cache_tlb.pdf") if pdf else nullcontext() as doc:
            for w in selected:
                sub = [r for r in rows if int(r["workers"]) == w]
                if not sub:
                    raise ValueError(f"No PMU samples for w = {w}")
                sizes = sorted({int(r["bodies"]) for r in sub})
                deltas = " / ".join(str(meta["extra_steps"][str(n)]) for n in sizes)
                x = np.arange(len(sizes))
                width = 0.36
                metrics = [
                    ("cache-misses", "Keš promašaji / telu" if sr else "Cache misses / body"),
                    ("L1-dcache-load-misses", "L1d promašaji / telu" if sr else "L1d load misses / body"),
                    ("dTLB-load-misses", "dTLB promašaji / telu" if sr else "dTLB load misses / body"),
                    ("IPC", "Instrukcije po ciklusu (IPC)" if sr else "Instructions per cycle (IPC)"),
                ]
                fig, axes = plt.subplots(2, 2, figsize=(12.6, 8.0))
                fig.subplots_adjust(left=0.074, right=0.974, top=0.775, bottom=0.125, wspace=0.22, hspace=0.42)
                cpus = meta["workers_cpus"][str(w)]
                header(
                    fig,
                    f"Hardverski PMU brojači (w = {w})  /  {meta['scenario']}" if sr
                    else f"Hardware PMU counters (w = {w})  /  {meta['scenario']}",
                    (f"Medijana {meta['pairs']} uparene delta procene po telu i koraku (CPU {cpus}).") if sr
                    else (f"Median of {meta['pairs']} paired delta estimates per body per step (CPUs {cpus})."),
                )
                legend_row(fig, [
                    (NATIVE_COLORS[0], "s", "", f"Platformator (w = {w})"),
                    (NATIVE_COLORS[1], "s", "", f"Box2D 3.2.0 (w = {w})"),
                ])
                lookup = {(int(r["bodies"]), r["engine"]): r for r in sub}
                for ax, (field, label) in zip(axes.flat, metrics):
                    style_axis(ax, sr)
                    p_vals = [float(lookup[n, "platformator"][field]) for n in sizes]
                    b_vals = [float(lookup[n, "box2d_v3"][field]) for n in sizes]
                    bp = ax.bar(x - width / 2, p_vals, width, color=NATIVE_COLORS[0], alpha=0.88)
                    bb = ax.bar(x + width / 2, b_vals, width, color=NATIVE_COLORS[1], alpha=0.88)
                    ymax_m = max(max(p_vals), max(b_vals))
                    for bar, val in zip(list(bp) + list(bb), p_vals + b_vals):
                        fmt = ".2f" if field in ("dTLB-load-misses", "IPC") else ".1f"
                        ax.text(bar.get_x() + bar.get_width() / 2, val + ymax_m * 0.025,
                                fmt_num(val, fmt, sr), ha="center", va="bottom", fontsize=8.3, color=INK)
                    ax.set_title(label, loc="left", fontsize=11.5, weight="bold", pad=9)
                    ax.set_xticks(x, [fmt_num(n, ",d", sr) for n in sizes])
                    ax.set_ylim(0, ymax_m * 1.18)
                    ax.set_xlabel("Broj dinamičkih tela (N)" if sr else "Dynamic bodies (N)")
                fig.text(
                    0.070, 0.032,
                    (f"perf stat  ·  ({baseline} + Δ) − {baseline} merenih koraka posle {warmup} zagrevanja · Δ = {deltas}") if sr
                    else (f"perf stat  ·  ({baseline} + Δ) − {baseline} measured steps after {warmup} warmup · Δ = {deltas}"),
                    color=GREY, fontsize=9.2,
                )
                fig.savefig(folder / f"pmu_cache_tlb_w{w}.png", dpi=200)
                if doc is not None:
                    doc.savefig(fig)
                plt.close(fig)


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    sub = parser.add_subparsers(dest="mode", required=True)
    for name in ("plot-box2d", "plot-pmu"):
        p = sub.add_parser(name)
        p.add_argument("--input", type=Path, required=True)
        p.add_argument("--output-dir", type=Path)
        p.add_argument("--lang", choices=("en", "sr"), action="append")
        p.add_argument("--pdf", action="store_true")
        if name == "plot-pmu":
            p.add_argument("--worker", type=int, choices=(1, 6))
    args = parser.parse_args(argv)
    report = json.loads(args.input.read_text(encoding="utf-8"))
    out = args.output_dir or args.input.parent / "plots"
    langs = args.lang or ("en",)
    if args.mode == "plot-box2d":
        plot_box2d(report, out, langs, args.pdf)
    else:
        plot_pmu(report, out, langs, args.pdf, worker=args.worker)
    print(f"Saved plots in {out}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
