#!/usr/bin/env python3
"""Plot the scenario charts and overview from a completed cross-engine capture."""
import argparse
from contextlib import nullcontext
import json
from pathlib import Path

import matplotlib
matplotlib.use("Agg")
import matplotlib.pyplot as plt
from matplotlib.backends.backend_pdf import PdfPages
import numpy as np

from run_cross_engine import DEFAULT_OUTPUT, POPULATIONS, REPORT_NAME
from benchmark_data import require_schema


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

TEXT = {
    "en": {
        "scenarios": {
            "broad_phase": ("Broad Phase (Coherent Moving Lanes)", "Moving boxes (N)"),
            "broad_phase_dynamic": ("Broad Phase (Dynamic Lanes)", "Dynamic bodies (N)"),
            "broad_phase_clusters": ("Broad Phase (Clustered Circles)", "Dynamic bodies (N)"),
            "broad_phase_sizes": ("Broad Phase (Mixed Box Widths)", "Dynamic bodies (N)"),
            "broad_phase_churn": ("Broad Phase (Body Replacement)", "Dynamic bodies (N)"),
            "rigid_body_container": ("Rigid Body Container (Dense Single Island)", "Dynamic bodies (N)"),
            "ideal_world": ("Ideal Distributed World (Disjoint 20-Body Chambers)", "Dynamic bodies (N)"),
        },
        "panel_linear": "Mean Step Time — Linear Scale (ms)",
        "panel_norm": "Per-Body Cost — Log Scale (µs / body)",
        "y_time": "Mean step time (ms)",
        "y_norm": "Cost per body (µs / N)",
    },
    "sr": {
        "scenarios": {
            "broad_phase": ("Široka faza (koherentno kretanje)", "Broj pokretnih tela (N)"),
            "broad_phase_dynamic": ("Široka faza (Dinamičke trake)", "Broj dinamičnih tela (N)"),
            "broad_phase_clusters": ("Široka faza (Grupe krugova)", "Broj dinamičnih tela (N)"),
            "broad_phase_sizes": ("Široka faza (Različite širine pravougaonika)", "Broj dinamičnih tela (N)"),
            "broad_phase_churn": ("Široka faza (Ciklična zamena tela)", "Broj dinamičnih tela (N)"),
            "rigid_body_container": ("Dinamična tela u posudi (jedno ostrvo)", "Broj dinamičnih tela (N)"),
            "ideal_world": ("Idealan raspoređeni svet (komore po 20 tela)", "Broj dinamičnih tela (N)"),
        },
        "panel_linear": "Prosečno vreme koraka — linearna skala (ms)",
        "panel_norm": "Cena po telu — logaritamska skala (µs / telo)",
        "y_time": "Prosečno vreme koraka (ms)",
        "y_norm": "Cena po telu (µs / N)",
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
    return [row["n"] for row in rows], [row[key]["mean_ms"] for row in rows]


def plot_footer(data, lang):
    meta = data["meta"]
    if lang == "sr":
        return (f"Bez renderovanja · {meta['fps']} Hz · {meta['repetitions']} pokretanja po tački · "
                "Obuhvat merenja i podešavanja rešavača zavise od pogona")
    return (f"Headless · {meta['fps']} Hz · {meta['repetitions']} processes per point · "
            f"{meta['warmup_steps']} warmup + {meta['measure_steps']} measured steps · "
            "Timing boundaries and solver settings vary by engine")


def plot_scenario(data: dict, scenario: str, lang: str, series_order):
    t = TEXT[lang]
    title, xlabel = t["scenarios"][scenario]
    rows = data["sweeps"][scenario]

    fig, (ax1, ax2) = plt.subplots(1, 2, figsize=(13.8, 5.8), dpi=300)
    fig.suptitle(title, fontsize=12.6, fontweight="bold", y=0.985)

    for key in series_order:
        xs, ys = extract_series(rows, key)
        st = SERIES_STYLE[key]
        lbl = data["engines"][key]["label"]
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

    handles, labels = ax1.get_legend_handles_labels()
    ncol = 4 if len(handles) <= 8 else 5
    fig.legend(handles, labels, loc="upper center", bbox_to_anchor=(0.5, 0.945),
               ncol=ncol, frameon=True, framealpha=0.94, fontsize=8.4)

    fig.text(0.5, 0.01, plot_footer(data, lang), ha="center", fontsize=8.2, color="#555555")
    plt.tight_layout(rect=[0, 0.035, 1, 0.83])
    return fig


def plot_overview(data, lang, series_order):
    points = [(scenario, max(rows, key=lambda row: row["n"])) for scenario, rows in data["sweeps"].items()]
    baseline = "platformator_w6" if "platformator_w6" in series_order else "platformator_w1"
    if not points or baseline not in series_order:
        raise ValueError("Overview requires a Platformator series at each selected population")

    x = np.arange(len(points))
    labels = []
    for scene, row in points:
        name, _, detail = TEXT[lang]["scenarios"][scene][0].partition(" (")
        short = detail.rstrip(")") if scene.startswith("broad_phase_") else name
        labels.append(f"{short}\n(N = {row['n']:,})")
    width = 0.82 / len(series_order)
    fig, (step, ratio) = plt.subplots(1, 2, figsize=(14, 5.8), dpi=300)
    title = "Cross-engine 2D physics overview" if lang == "en" else "Poređenje 2D fizike"
    fig.suptitle(title, fontsize=13.6, fontweight="bold", y=0.985)
    for index, key in enumerate(series_order):
        means = [row[key]["mean_ms"] for _, row in points]
        offset = (index - (len(series_order) - 1) / 2) * width
        color = SERIES_STYLE[key]["color"]
        step.bar(x + offset, means, width * 0.88, color=color, zorder=3, label=data["engines"][key]["label"])
        ratio.bar(x + offset, [value / row[baseline]["mean_ms"] for value, (_, row) in zip(means, points)],
                  width * 0.88, color=color, zorder=3)
    ratio.axhline(1, color="#444444", linestyle="--", linewidth=1.1, zorder=4)
    step.set(title=TEXT[lang]["panel_linear"].replace("Linear Scale", "Log Scale").replace("linearna skala", "log skala"),
             ylabel=TEXT[lang]["y_time"], yscale="log")
    relative_label = "Observed time relative to" if lang == "en" else "Izmereno vreme u odnosu na"
    ratio.set(title=f"{relative_label} {data['engines'][baseline]['label']}", yscale="log")
    for ax in (step, ratio):
        ax.set_xticks(x, labels, rotation=20 if len(points) > 3 else 0,
                      ha="right" if len(points) > 3 else "center")
    handles, names = step.get_legend_handles_labels()
    fig.legend(handles, names, loc="upper center", bbox_to_anchor=(0.5, 0.945), ncol=4,
               frameon=True, fontsize=8.4)
    fig.text(0.5, 0.02, plot_footer(data, lang), ha="center", fontsize=8.2, color="#555555")
    fig.tight_layout(rect=(0, 0.06, 1, 0.84))
    return fig


def plot_comparison(data, output_dir, languages=("en",), pdf=False):
    require_schema(data)
    series = list(data["engines"])
    setup_style()
    for lang in languages:
        folder = output_dir / lang
        folder.mkdir(parents=True, exist_ok=True)
        with PdfPages(folder / "comparison.pdf") if pdf else nullcontext() as document:
            def save(fig, name):
                try:
                    fig.savefig(folder / name, dpi=300)
                    if document is not None:
                        document.savefig(fig)
                finally:
                    plt.close(fig)

            for index, scenario in enumerate(POPULATIONS, 1):
                if scenario in data["sweeps"]:
                    save(plot_scenario(data, scenario, lang, series), f"{index:02d}_{scenario}_cross_engine.png")
            save(plot_overview(data, lang, series), "04_summary_overview_cross_engine.png")


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--input", type=Path, default=DEFAULT_OUTPUT / REPORT_NAME,
                        help="Cross-engine report (default: build/cross-engine/cross_engine_comparison.json)")
    parser.add_argument("--output-dir", type=Path, help="Plot directory (default: plots beside the report)")
    parser.add_argument("--pdf", action="store_true", help="Also save each language's figures as a vector PDF")
    parser.add_argument("--lang", choices=TEXT, action="append", help="Output language (default: en)")
    args = parser.parse_args(argv)
    try:
        data = json.loads(args.input.read_text(encoding="utf-8"))
        output = args.output_dir or args.input.parent / "plots"
        plot_comparison(data, output, args.lang or ("en",), args.pdf)
    except (OSError, ValueError, KeyError) as error:
        parser.exit(1, f"Plotting failed. {error}\n")
    print(f"Saved plots in {output}")


if __name__ == "__main__":
    main()
