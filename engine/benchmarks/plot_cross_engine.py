#!/usr/bin/env python3
"""Generate publication-grade 300-DPI cross-engine comparison plots (EN & SR)
comparing Platformator (w=1, w=6), Godot 4.7 (Node2D & PhysicsServer2D),
Box2D v2.4.2 (1T), and Box2D v3 (w=1, w=6).

Usage:
    python3 engine/benchmarks/plot_cross_engine.py \
        --input engine/benchmarks/results/cross-engine-20261122/cross_engine_comparison.json \
        --output-dir engine/benchmarks/results/cross-engine-20261122/plots
"""
import argparse
import json
from pathlib import Path

import matplotlib
matplotlib.use("Agg")
import matplotlib.pyplot as plt
import numpy as np


SERIES_STYLE = {
    "godot_node":      {"color": "#478cbf", "marker": "o", "ls": "-",  "lw": 2.2, "ms": 5.2, "z": 3},
    "godot_server":    {"color": "#7b68ee", "marker": "D", "ls": "--", "lw": 2.0, "ms": 4.8, "z": 3},
    "unity_w1":        {"color": "#d95f02", "marker": "X", "ls": ":",  "lw": 1.9, "ms": 5.0, "z": 3},
    "unity_w6":        {"color": "#e67e22", "marker": "s", "ls": "-",  "lw": 2.3, "ms": 5.2, "z": 4},
    "platformator_w1": {"color": "#d4ac0d", "marker": "p", "ls": ":",  "lw": 1.9, "ms": 4.8, "z": 4},
    "platformator_w6": {"color": "#1b9e77", "marker": "^", "ls": "-",  "lw": 2.8, "ms": 6.4, "z": 6},
    "box2d_v2":        {"color": "#c0392b", "marker": "v", "ls": "-.", "lw": 2.1, "ms": 5.2, "z": 4},
    "box2d_v3_w1":     {"color": "#8e44ad", "marker": "P", "ls": ":",  "lw": 1.9, "ms": 5.0, "z": 4},
    "box2d_v3_w6":     {"color": "#2c3e50", "marker": "*", "ls": "-",  "lw": 2.4, "ms": 7.2, "z": 5},
}

DEFAULT_SERIES_ORDER = [
    "godot_node",
    "godot_server",
    "unity_w6",
    "platformator_w6",
    "box2d_v2",
    "box2d_v3_w6",
]

ALL_SERIES_ORDER = [
    "godot_node",
    "godot_server",
    "unity_w1",
    "unity_w6",
    "platformator_w1",
    "platformator_w6",
    "box2d_v2",
    "box2d_v3_w1",
    "box2d_v3_w6",
]

TEXT = {
    "en": {
        "labels": {
            "godot_node": "Godot 4.7 (Node2D, 1T)",
            "godot_server": "Godot 4.7 (PhysicsServer2D, 1T)",
            "unity_w1": "Unity 6.3 (Physics2D, 1T)",
            "unity_w6": "Unity 6.3 (Physics2D, 6T Jobs)",
            "platformator_w1": "Platformator (w = 1)",
            "platformator_w6": "Platformator (w = 6)",
            "box2d_v2": "Box2D v2.4.2 (1T, AoS)",
            "box2d_v3_w1": "Box2D v3.1.1 (w = 1, SIMD)",
            "box2d_v3_w6": "Box2D v3.1.1 (w = 6, SIMD)",
        },
        "scenarios": {
            "broad_phase": ("Broad Phase (Coherent Moving Lanes)", "Moving boxes (N)"),
            "rigid_body_container": ("Rigid Body Container (Dense Single Island)", "Dynamic bodies (N)"),
            "ideal_world": ("Ideal Distributed World (Disjoint 20-Body Chambers)", "Dynamic bodies (N)"),
        },
        "panel_linear": "Mean Step Time — Linear Scale (ms)",
        "panel_norm": "Per-Body Cost — Log Scale (µs / body)",
        "y_time": "Mean step time (ms)",
        "y_norm": "Cost per body (µs / N)",
        "ref_n": "ref O(N)",
        "ref_nlogn": "ref O(N log N)",
        "footer": "Ryzen 5 7535HS (pinned 6 physical cores) · dt = 1/120 s · gravity = 98.1 (9.81 m/s² in Unity/Box2D) · headless · GCC 16.2.1 -O3 LTO",
    },
    "sr": {
        "labels": {
            "godot_node": "Godot 4.7 (Node2D, 1 nit)",
            "godot_server": "Godot 4.7 (PhysicsServer2D, 1 nit)",
            "unity_w1": "Unity 6.3 (Physics2D, 1 nit)",
            "unity_w6": "Unity 6.3 (Physics2D, 6 niti)",
            "platformator_w1": "Platformator (w = 1)",
            "platformator_w6": "Platformator (w = 6)",
            "box2d_v2": "Box2D v2.4.2 (1 nit, AoS)",
            "box2d_v3_w1": "Box2D v3.1.1 (w = 1, SIMD)",
            "box2d_v3_w6": "Box2D v3.1.1 (w = 6, SIMD)",
        },
        "scenarios": {
            "broad_phase": ("Široka faza (koherentno kretanje)", "Broj pokretnih tela (N)"),
            "rigid_body_container": ("Dinamična tela u posudi (jedno ostrvo)", "Broj dinamičnih tela (N)"),
            "ideal_world": ("Idealan raspoređeni svet (komore po 20 tela)", "Broj dinamičnih tela (N)"),
        },
        "panel_linear": "Prosečno vreme koraka — linearna skala (ms)",
        "panel_norm": "Cena po telu — logaritamska skala (µs / telo)",
        "y_time": "Prosečno vreme koraka (ms)",
        "y_norm": "Cena po telu (µs / N)",
        "ref_n": "ref O(N)",
        "ref_nlogn": "ref O(N log N)",
        "footer": "Ryzen 5 7535HS (6 fizičkih jezgara) · dt = 1/120 s · gravitacija = 98,1 (9,81 m/s² u Unity/Box2D) · bez renderovanja · GCC 16.2.1 -O3 LTO",
    },
}


def setup_style():
    plt.rcParams.update({
        "figure.facecolor": "white",
        "axes.facecolor": "white",
        "axes.edgecolor": "#cccccc",
        "axes.linewidth": 0.9,
        "axes.grid": True,
        "grid.color": "#e5e5e5",
        "grid.linestyle": "--",
        "grid.linewidth": 0.6,
        "font.size": 9.8,
        "axes.titlesize": 11.2,
        "axes.labelsize": 10.2,
        "legend.fontsize": 8.6,
        "xtick.labelsize": 9.2,
        "ytick.labelsize": 9.2,
    })


def extract_series(rows, key):
    xs, ys = [], []
    for r in rows:
        d = r.get(key)
        if d is not None and "mean_ms" in d:
            xs.append(r["n"])
            ys.append(d["mean_ms"])
    return xs, ys


def series_label(data, lang, key):
    recorded = data.get("engines", {}).get(key, {}).get("label")
    if recorded and lang == "en":
        return recorded
    label = TEXT[lang]["labels"][key]
    if key.startswith("box2d_v3_"):
        version = data.get("meta", {}).get("box2d_v3_version", "3.1.1")
        return label.replace("v3.1.1", f"v{version}")
    return label


def plot_footer(data, lang):
    if "engines" not in data:
        return TEXT[lang]["footer"]
    meta = data["meta"]
    if lang == "sr":
        return (f"Bez renderovanja · {meta['fps']} Hz · {meta['repetitions']} pokretanja po tački · "
                "Obuhvat merenja i podešavanja rešavača zavise od pogona")
    return (f"Headless · {meta['fps']} Hz · {meta['repetitions']} processes per point · "
            f"{meta['warmup_steps']} warmup + {meta['measure_steps']} measured steps · "
            "Timing boundaries and solver settings vary by engine")


def plot_scenario(data: dict, scenario: str, lang: str, out_path: Path, series_order):
    t = TEXT[lang]
    title, xlabel = t["scenarios"][scenario]
    rows = data["sweeps"][scenario]

    fig, (ax1, ax2) = plt.subplots(1, 2, figsize=(13.8, 5.8), dpi=300)
    fig.suptitle(title, fontsize=12.6, fontweight="bold", y=0.985)

    for key in series_order:
        xs, ys = extract_series(rows, key)
        if not xs:
            continue
        st = SERIES_STYLE[key]
        lbl = series_label(data, lang, key)
        ax1.plot(xs, ys, color=st["color"], marker=st["marker"], linestyle=st["ls"],
                 linewidth=st["lw"], markersize=st["ms"], label=lbl, zorder=st["z"])
        us_per_body = [(y * 1000.0) / float(x) for x, y in zip(xs, ys)]
        ax2.plot(xs, us_per_body, color=st["color"], marker=st["marker"], linestyle=st["ls"],
                 linewidth=st["lw"], markersize=st["ms"], zorder=st["z"])

    ax1.set_title(t["panel_linear"])
    ax1.set_xlabel(xlabel)
    ax1.set_ylabel(t["y_time"])
    ax1.set_ylim(bottom=0)

    ax2.set_title(t["panel_norm"])
    ax2.set_xlabel(xlabel)
    ax2.set_ylabel(t["y_norm"])
    ax2.set_yscale("log")
    ax2.set_xscale("log")

    # Add closest-fit asymptotic complexity references on BOTH left (linear ms) and right (log-log µs/N) panels.
    p6_xs, p6_ys = extract_series(rows, "platformator_w6")
    if p6_xs and "engines" not in data:
        mid_idx = len(p6_xs) // 2
        anchor_n = float(p6_xs[mid_idx])
        anchor_ms = float(p6_ys[mid_idx])
        anchor_us = (anchor_ms * 1000.0) / anchor_n

        n_lin = np.linspace(float(p6_xs[0]), float(p6_xs[-1]), 160)
        ref_n_ms = anchor_ms * (n_lin / anchor_n)
        ref_nlogn_ms = anchor_ms * (n_lin * np.log2(n_lin)) / (anchor_n * np.log2(anchor_n))

        ax1.plot(n_lin, ref_n_ms, color="#555555", linestyle="--", linewidth=1.35, alpha=0.65,
                 label=t["ref_n"], zorder=2)
        ax1.plot(n_lin, ref_nlogn_ms, color="#888888", linestyle=":", linewidth=1.6, alpha=0.80,
                 label=t["ref_nlogn"], zorder=2)

        ax1.annotate(
            "O(N)",
            xy=(n_lin[-1], ref_n_ms[-1]),
            xytext=(-4, -8),
            textcoords="offset points",
            ha="right",
            va="top",
            fontsize=8.0,
            fontweight="bold",
            color="#444444",
            bbox={"boxstyle": "round,pad=0.14", "fc": "white", "ec": "none", "alpha": 0.78},
            zorder=7,
        )
        ax1.annotate(
            "O(N log N)",
            xy=(n_lin[-1], ref_nlogn_ms[-1]),
            xytext=(-4, 5),
            textcoords="offset points",
            ha="right",
            va="bottom",
            fontsize=8.0,
            fontweight="bold",
            color="#555555",
            bbox={"boxstyle": "round,pad=0.14", "fc": "white", "ec": "none", "alpha": 0.78},
            zorder=7,
        )

        n_grid = np.geomspace(float(p6_xs[0]), float(p6_xs[-1]), 120)
        ref_n_vals = np.full_like(n_grid, anchor_us)
        ref_nlogn_vals = anchor_us * (np.log2(n_grid) / np.log2(anchor_n))

        ax2.plot(n_grid, ref_n_vals, color="#555555", linestyle="--", linewidth=1.35, alpha=0.65, zorder=2)
        ax2.plot(n_grid, ref_nlogn_vals, color="#888888", linestyle=":", linewidth=1.6, alpha=0.80, zorder=2)

        ax2.annotate(
            "O(N)",
            xy=(n_grid[-1], ref_n_vals[-1]),
            xytext=(-4, -10),
            textcoords="offset points",
            ha="right",
            va="top",
            fontsize=8.2,
            fontweight="bold",
            color="#444444",
            bbox={"boxstyle": "round,pad=0.16", "fc": "white", "ec": "none", "alpha": 0.78},
            zorder=7,
        )
        ax2.annotate(
            "O(N log N)",
            xy=(n_grid[-1], ref_nlogn_vals[-1]),
            xytext=(-4, 4),
            textcoords="offset points",
            ha="right",
            va="bottom",
            fontsize=8.2,
            fontweight="bold",
            color="#555555",
            bbox={"boxstyle": "round,pad=0.16", "fc": "white", "ec": "none", "alpha": 0.78},
            zorder=7,
        )

    handles, labels = ax1.get_legend_handles_labels()
    ncol = 4 if len(handles) <= 8 else 5
    fig.legend(handles, labels, loc="upper center", bbox_to_anchor=(0.5, 0.945),
               ncol=ncol, frameon=True, framealpha=0.94, fontsize=8.4)

    fig.text(0.5, 0.01, plot_footer(data, lang), ha="center", fontsize=8.2, color="#555555")
    plt.tight_layout(rect=[0, 0.035, 1, 0.83])
    out_path.parent.mkdir(parents=True, exist_ok=True)
    fig.savefig(out_path, dpi=300)
    plt.close(fig)


def plot_overview(data, lang, out_path, series_order):
    fresh = "engines" in data
    legacy_counts = {"broad_phase": 4000, "rigid_body_container": 2000, "ideal_world": 5000}
    if fresh:
        points = [(s, max(rows, key=lambda row: row["n"])) for s, rows in data["sweeps"].items()]
    else:
        points = [(s, next(row for row in data["sweeps"][s] if row["n"] == n))
                  for s, n in legacy_counts.items() if s in data["sweeps"]]
    active = [key for key in series_order if all(row.get(key) for _, row in points)]
    baseline = "platformator_w6" if "platformator_w6" in active else "platformator_w1"
    if not points or baseline not in active:
        raise ValueError("Overview requires a Platformator series at each selected population")

    x = np.arange(len(points))
    labels = [f"{TEXT[lang]['scenarios'][s][0].split(' (')[0]}\n(N = {row['n']:,})" for s, row in points]
    width = 0.82 / len(active)
    fig, (step, ratio) = plt.subplots(1, 2, figsize=(14, 5.8), dpi=300)
    title = "Cross-engine 2D physics overview" if lang == "en" else "Poređenje 2D fizike"
    fig.suptitle(title, fontsize=13.6, fontweight="bold", y=0.985)
    for index, key in enumerate(active):
        means = [row[key]["mean_ms"] for _, row in points]
        offset = (index - (len(active) - 1) / 2) * width
        color = SERIES_STYLE[key]["color"]
        step.bar(x + offset, means, width * 0.88, color=color, zorder=3, label=series_label(data, lang, key))
        ratio.bar(x + offset, [value / row[baseline]["mean_ms"] for value, (_, row) in zip(means, points)],
                  width * 0.88, color=color, zorder=3)
    ratio.axhline(1, color="#444444", linestyle="--", linewidth=1.1, zorder=4)
    step.set(title=TEXT[lang]["panel_linear"].replace("Linear Scale", "Log Scale").replace("linearna skala", "log skala"),
             ylabel=TEXT[lang]["y_time"], yscale="log")
    relative_label = "Observed time relative to" if lang == "en" else "Izmereno vreme u odnosu na"
    ratio.set(title=f"{relative_label} {series_label(data, lang, baseline)}", yscale="log")
    for ax in (step, ratio):
        ax.set_xticks(x, labels)
    handles, names = step.get_legend_handles_labels()
    fig.legend(handles, names, loc="upper center", bbox_to_anchor=(0.5, 0.945), ncol=4,
               frameon=True, fontsize=8.4)
    fig.text(0.5, 0.02, plot_footer(data, lang), ha="center", fontsize=8.2, color="#555555")
    fig.tight_layout(rect=(0, 0.06, 1, 0.84))
    fig.savefig(out_path, dpi=300)
    plt.close(fig)


def plot_comparison(data, output_dir, *, languages=("en", "sr"), include_single_thread=False, check=None):
    series = list(data.get("engines", {})) or (ALL_SERIES_ORDER if include_single_thread else DEFAULT_SERIES_ORDER)
    setup_style()
    scenarios = ("broad_phase", "rigid_body_container", "ideal_world")
    for lang in languages:
        folder = output_dir / lang
        folder.mkdir(parents=True, exist_ok=True)
        for index, scenario in enumerate(scenarios, 1):
            if scenario in data["sweeps"]:
                if check:
                    check()
                plot_scenario(data, scenario, lang, folder / f"{index:02d}_{scenario}_cross_engine.png", series)
        if check:
            check()
        plot_overview(data, lang, folder / "04_summary_overview_cross_engine.png", series)
        if check:
            check()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--input", type=Path, required=True)
    parser.add_argument("--output-dir", type=Path, required=True)
    parser.add_argument("--lang", choices=TEXT, action="append", help="Output language (default: both)")
    parser.add_argument("--include-single-thread", action="store_true",
                        help="Include one-worker variants in archived comparisons")
    args = parser.parse_args()
    data = json.loads(args.input.read_text(encoding="utf-8"))
    plot_comparison(data, args.output_dir, languages=args.lang or ("en", "sr"),
                    include_single_thread=args.include_single_thread)


if __name__ == "__main__":
    main()
