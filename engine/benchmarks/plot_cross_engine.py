#!/usr/bin/env python3
"""Plot cross-engine comparisons. Uses the clean thesis layout by default for native broad-phase reports."""
import argparse
from contextlib import nullcontext
import json
from pathlib import Path

import matplotlib
matplotlib.use("Agg")
import matplotlib.pyplot as plt
from matplotlib.backends.backend_pdf import PdfPages
from matplotlib.lines import Line2D
from matplotlib.ticker import FuncFormatter
import numpy as np

from run_cross_engine import DEFAULT_OUTPUT, POPULATIONS, REPORT_NAME
from benchmark_data import DYNAMIC_BROAD_PHASE, require_schema


INK, GREY = "#162C42", "#526373"
NATIVE_COLORS = ["#006F75", "#BC4A16"]
RATIO_COLORS = ["#006F75", "#BC4A16", "#5B4B9E", "#C0397A", "#2B8A3E", "#C98A00"]
RATIO_MARKERS = ["o", "s", "^", "D", "v", "P"]
ZOOM_MAX_BODIES = 8192

SERIES_STYLE = {
    "godot_node":      {"color": "#478cbf", "marker": "o", "ls": "-",  "lw": 2.2, "ms": 5.2, "z": 3},
    "godot_server":    {"color": "#7b68ee", "marker": "D", "ls": "--", "lw": 2.0, "ms": 4.8, "z": 3},
    "unity_w1":        {"color": "#d95f02", "marker": "X", "ls": ":",  "lw": 1.9, "ms": 5.0, "z": 3},
    "unity_w6":        {"color": "#e67e22", "marker": "s", "ls": "-",  "lw": 2.3, "ms": 5.2, "z": 4},
    "platformator_w1": {"color": "#006F75", "marker": "o", "ls": "--", "lw": 1.9, "ms": 4.8, "z": 4},
    "platformator_w6": {"color": "#006F75", "marker": "o", "ls": "-",  "lw": 2.2, "ms": 5.2, "z": 6},
    "box2d_v2":        {"color": "#c0392b", "marker": "v", "ls": "-.", "lw": 2.1, "ms": 5.2, "z": 4},
    "box2d_v3_w1":     {"color": "#BC4A16", "marker": "s", "ls": "--", "lw": 1.9, "ms": 4.8, "z": 4},
    "box2d_v3_w6":     {"color": "#BC4A16", "marker": "s", "ls": "-",  "lw": 2.2, "ms": 5.2, "z": 5},
}

SHORT_NAMES = {
    "broad_phase_dynamic": ("Dynamic lanes", "Dinamičke trake"),
    "broad_phase_clusters": ("Clustered circles", "Klasteri krugova"),
    "broad_phase_clusters_mixed": ("Mixed-size clusters", "Mešoviti klasteri"),
    "broad_phase_sizes": ("Mixed box widths", "Mešovite širine pravougaonika"),
    "broad_phase_churn": ("Body replacement", "Ciklična zamena tela"),
    "broad_phase_dense": ("Dense 2D clusters", "Gusti 2D klasteri"),
}

TEXT = {
    "en": {
        "scenarios": {
            "broad_phase": ("Broad Phase (Coherent Moving Lanes)", "Moving boxes (N)"),
            "broad_phase_dynamic": ("Broad Phase (Dynamic Lanes)", "Dynamic bodies (N)"),
            "broad_phase_clusters": ("Broad Phase (Clustered Circles)", "Dynamic bodies (N)"),
            "broad_phase_clusters_mixed": ("Broad Phase (Mixed-Size Clusters)", "Dynamic bodies (N)"),
            "broad_phase_sizes": ("Broad Phase (Mixed Box Widths)", "Dynamic bodies (N)"),
            "broad_phase_churn": ("Broad Phase (Body Replacement)", "Dynamic bodies (N)"),
            "broad_phase_dense": ("Broad Phase (Dense 2D Clusters)", "Dynamic bodies (N)"),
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
            "broad_phase_clusters": ("Široka faza (Klasteri krugova)", "Broj dinamičnih tela (N)"),
            "broad_phase_clusters_mixed": ("Široka faza (Mešoviti klasteri krugova)", "Broj dinamičnih tela (N)"),
            "broad_phase_sizes": ("Široka faza (Mešovite širine pravougaonika)", "Broj dinamičnih tela (N)"),
            "broad_phase_churn": ("Široka faza (Ciklična zamena tela)", "Broj dinamičnih tela (N)"),
            "broad_phase_dense": ("Široka faza (Gusti 2D klasteri)", "Broj dinamičnih tela (N)"),
            "rigid_body_container": ("Dinamična tela u posudi (jedno ostrvo)", "Broj dinamičnih tela (N)"),
            "ideal_world": ("Idealan raspoređeni svet (komore po 20 tela)", "Broj dinamičnih tela (N)"),
        },
        "panel_linear": "Prosečno vreme koraka — linearna skala (ms)",
        "panel_norm": "Cena po telu — logaritamska skala (µs / telo)",
        "y_time": "Prosečno vreme koraka (ms)",
        "y_norm": "Cena po telu (µs / N)",
    },
}


def setup_thesis_style():
    plt.rcParams.update({
        "figure.facecolor": "white",
        "axes.facecolor": "white",
        "font.family": "DejaVu Sans",
        "font.size": 10,
        "text.color": INK,
        "axes.labelcolor": GREY,
        "axes.titlecolor": INK,
        "axes.spines.top": False,
        "axes.spines.right": False,
        "axes.spines.left": False,
        "axes.edgecolor": "#BFCAD3",
        "xtick.color": GREY,
        "ytick.color": GREY,
        "xtick.labelsize": 9,
        "ytick.labelsize": 9,
        "pdf.fonttype": 42,
        "axes.axisbelow": True,
    })


def setup_style():
    setup_thesis_style()
    plt.rcParams.update({"axes.grid": True, "grid.color": "#DBE4EB", "grid.linewidth": 0.8})


def fmt_num(value, fmt="g", sr=False):
    text = format(value, fmt)
    return text.replace(",", " ").replace(".", ",") if sr else text


def style_axis(ax, sr=False):
    ax.tick_params(axis="both", length=0, pad=6)
    ax.grid(axis="y", color="#DBE4EB", lw=0.8)
    ax.yaxis.set_major_formatter(FuncFormatter(lambda v, _: fmt_num(v, "g", sr)))


def header(fig, title, subtitle):
    fig.text(0.069, 0.932, title, weight="bold", fontsize=17.5)
    fig.text(0.070, 0.892, subtitle, color=GREY, fontsize=10.3)


def legend_row(fig, series, y=0.869):
    artists = [Line2D([0], [0], color=c, lw=2.2, marker=m, ls=ls, ms=5.5, label=lbl) for c, m, ls, lbl in series]
    fig.legend(handles=artists, loc="upper center", bbox_to_anchor=(0.51, y),
               ncol=len(series), frameon=False, handlelength=3, columnspacing=2.6)


def is_native_broad_phase(data):
    engines = set(data["engines"])
    scenes = set(data["sweeps"])
    return bool(scenes) and scenes <= set(DYNAMIC_BROAD_PHASE) and engines <= {
        "platformator_w1", "platformator_w6", "box2d_v3_w1", "box2d_v3_w6"
    }


def _workers_in(data):
    return sorted({int(info["workers"]) for info in data["engines"].values()})


def _footer(data, workers, sr):
    meta = data["meta"]
    aff = ", ".join(f"w={w}: CPU {meta['affinity'][str(w)]}" for w in workers if str(w) in meta["affinity"])
    if sr:
        return (f"{meta['fps']} Hz  ·  {meta['warmup_steps']} zagrevanja + {meta['measure_steps']} merenih koraka  ·  "
                f"{aff}  ·  Platformator complete_step vs. Box2D 3.2.0 izmene + b2World_Step")
    return (f"{meta['fps']} Hz  ·  {meta['warmup_steps']} warmup + {meta['measure_steps']} measured steps  ·  "
            f"{aff}  ·  Platformator complete_step vs. Box2D 3.2.0 edits + b2World_Step")


def _runs_ms(rows, key):
    return np.array([[run["mean_ms"] for run in row[key]["runs"]] for row in rows])


def _sorted_rows(data, scene):
    return sorted(data["sweeps"][scene], key=lambda row: row["n"])


def _broad_phase_grid(scene_count):
    if scene_count <= 2:
        return 1, scene_count, (13.4, 5.2), {"left": 0.074, "right": 0.974, "top": 0.775, "bottom": 0.132,
                                             "wspace": 0.22, "hspace": 0.45}
    if scene_count <= 4:
        return 2, 2, (13.4, 8.6), {"left": 0.074, "right": 0.974, "top": 0.775, "bottom": 0.132,
                                   "wspace": 0.22, "hspace": 0.45}
    ncols = 3
    nrows = (scene_count + ncols - 1) // ncols
    return nrows, ncols, (15.6, 4.1 * nrows + 0.8 if nrows > 2 else 8.6), {
        "left": 0.065, "right": 0.978, "top": 0.775, "bottom": 0.132, "wspace": 0.25, "hspace": 0.45
    }


def plot_thesis_cost(data, lang):
    sr = lang == "sr"
    scenes = [s for s in DYNAMIC_BROAD_PHASE if s in data["sweeps"]]
    workers = _workers_in(data)
    w_tag = f"w = {workers[0]}" if len(workers) == 1 else "w = " + ", ".join(map(str, workers))
    nrows, ncols, figsize, margins = _broad_phase_grid(len(scenes))
    fig, axes = plt.subplots(nrows, ncols, figsize=figsize, squeeze=False)
    fig.subplots_adjust(**margins)
    header(
        fig,
        f"Scenariji široke faze ({w_tag})  /  Vreme koraka po telu" if sr
        else f"Broad-phase workloads ({w_tag})  /  Step time per body",
        "Prosečno vreme koraka podeljeno brojem dinamičkih tela. Osenčenje prikazuje raspon pokretanja (niže = brže)." if sr
        else "Mean step time divided by dynamic body count. Shading spans run means (lower is better).",
    )
    keys = [k for w in workers for k in (f"platformator_w{w}", f"box2d_v3_w{w}") if k in data["engines"]]
    legend_row(fig, [
        (SERIES_STYLE[k]["color"], SERIES_STYLE[k]["marker"], SERIES_STYLE[k]["ls"], data["engines"][k]["label"])
        for k in keys
    ])
    for ax, scene in zip(list(axes.flat)[:len(scenes)], scenes, strict=True):
        rows = _sorted_rows(data, scene)
        counts = np.array([r["n"] for r in rows])
        style_axis(ax, sr)
        ax.set_title(SHORT_NAMES[scene][1 if sr else 0], loc="left", fontsize=12, weight="bold", pad=9)
        ax.set_xscale("log", base=2)
        ax.set_xticks(counts, [fmt_num(int(n), ",d", sr) for n in counts])
        ax.set_xlim(counts[0] / 1.13, counts[-1] * 1.13)
        for key in keys:
            st = SERIES_STYLE[key]
            vals = _runs_ms(rows, key) * 1e6 / counts[:, None]
            ax.fill_between(counts, vals.min(axis=1), vals.max(axis=1), color=st["color"], alpha=0.14, lw=0)
            mfc = st["color"] if key.endswith("_w6") or len(workers) == 1 else "white"
            ax.plot(counts, vals.mean(axis=1), color=st["color"], marker=st["marker"], ls=st["ls"],
                    lw=2.2, ms=5.0, markerfacecolor=mfc, markeredgewidth=1.3)
        ax.set_ylim(bottom=0)
        ax.set_ylabel("ns po telu" if sr else "ns per body")
        ax.set_xlabel("Broj dinamičkih tela (N)" if sr else "Dynamic bodies (N)")
    for ax in list(axes.flat)[len(scenes):]:
        ax.set_visible(False)
    fig.text(0.070, 0.034, _footer(data, workers, sr), color=GREY, fontsize=9.1)
    return fig


def plot_thesis_zoom(data, lang, worker):
    sr = lang == "sr"
    zoom = {s: [r for r in _sorted_rows(data, s) if r["n"] <= ZOOM_MAX_BODIES]
            for s in DYNAMIC_BROAD_PHASE if s in data["sweeps"]}
    scenes = [s for s, rows in zoom.items() if rows]
    if not scenes:
        return None
    upper = fmt_num(max(zoom[s][-1]["n"] for s in scenes), ",d", sr)
    pk, bk = f"platformator_w{worker}", f"box2d_v3_w{worker}"
    nrows, ncols, figsize, margins = _broad_phase_grid(len(scenes))
    fig, axes = plt.subplots(nrows, ncols, figsize=figsize, squeeze=False)
    fig.subplots_adjust(**margins)
    header(
        fig,
        f"Uvećani presek široke faze (w = {worker})  /  do {upper} tela" if sr
        else f"Broad-phase crossover zoom (w = {worker})  /  up to {upper} bodies",
        "Linearno prosečno vreme koraka (ms). Raspon prikazuje min–max pokretanja." if sr
        else "Linear mean step time (ms). Error bars span min–max of run means.",
    )
    legend_row(fig, [
        (NATIVE_COLORS[0], "o", "-", data["engines"][pk]["label"]),
        (NATIVE_COLORS[1], "s", "-", data["engines"][bk]["label"]),
    ])
    for ax, scene in zip(list(axes.flat)[:len(scenes)], scenes, strict=True):
        rows = zoom[scene]
        counts = np.array([r["n"] for r in rows])
        style_axis(ax, sr)
        ax.set_title(SHORT_NAMES[scene][1 if sr else 0], loc="left", fontsize=12, weight="bold", pad=9)
        ax.set_xscale("log", base=2)
        ax.set_xticks(counts, [fmt_num(int(n), ",d", sr) for n in counts])
        ax.set_xlim(counts[0] / 1.13, counts[-1] * 1.13)
        for color, marker, key in ((NATIVE_COLORS[0], "o", pk), (NATIVE_COLORS[1], "s", bk)):
            vals = _runs_ms(rows, key)
            ys = vals.mean(axis=1)
            ax.errorbar(counts, ys, yerr=[ys - vals.min(axis=1), vals.max(axis=1) - ys],
                        fmt="none", ecolor=color, capsize=4, lw=1.4)
            ax.plot(counts, ys, color=color, marker=marker, lw=2.2, ms=5.0)
        ax.set_ylim(bottom=0)
        ax.set_ylabel("ms po koraku" if sr else "ms per step")
        ax.set_xlabel("Broj dinamičkih tela (N)" if sr else "Dynamic bodies (N)")
    for ax in list(axes.flat)[len(scenes):]:
        ax.set_visible(False)
    fig.text(0.070, 0.034, _footer(data, [worker], sr), color=GREY, fontsize=9.1)
    return fig


def plot_thesis_ratio(data, lang):
    sr = lang == "sr"
    scenes = [s for s in DYNAMIC_BROAD_PHASE if s in data["sweeps"]]
    workers = _workers_in(data)
    if len(workers) == 1:
        w = workers[0]
        fig, ax = plt.subplots(figsize=(11.6, 5.9))
        fig.subplots_adjust(left=0.09, right=0.96, top=0.77, bottom=0.17)
        axes = [(ax, w)]
        header(
            fig,
            f"Relativno vreme koraka (w = {w})  /  Platformator ÷ Box2D 3.2.0" if sr
            else f"Relative step time (w = {w})  /  Platformator ÷ Box2D 3.2.0",
            "Ispod 1,0× Platformator je brži; iznad 1,0× Box2D 3.2.0 je brži." if sr
            else "Below 1.0× Platformator is faster; above 1.0× Box2D 3.2.0 is faster.",
        )
    else:
        fig, axs = plt.subplots(1, len(workers), figsize=(13.6, 5.8), sharey=True)
        fig.subplots_adjust(left=0.07, right=0.97, top=0.77, bottom=0.17, wspace=0.08)
        axes = list(zip(axs, workers))
        header(
            fig,
            "Relativno vreme koraka  /  Platformator ÷ Box2D 3.2.0" if sr
            else "Relative step time  /  Platformator ÷ Box2D 3.2.0",
            "Ispod 1,0× Platformator je brži; iznad 1,0× Box2D 3.2.0 je brži." if sr
            else "Below 1.0× Platformator is faster; above 1.0× Box2D 3.2.0 is faster.",
        )

    if len(scenes) > min(len(RATIO_COLORS), len(RATIO_MARKERS)):
        raise ValueError(f"Not enough ratio styles for {len(scenes)} scenarios")
    sweeps = {s: _sorted_rows(data, s) for s in scenes}
    ticks = sorted({row["n"] for rows in sweeps.values() for row in rows})
    ymax, ymin = 1.1, 0.9
    for ax, w in axes:
        pk, bk = f"platformator_w{w}", f"box2d_v3_w{w}"
        style_axis(ax, sr)
        for idx, scene in enumerate(scenes):
            color, marker = RATIO_COLORS[idx], RATIO_MARKERS[idx]
            rows = sweeps[scene]
            counts = np.array([r["n"] for r in rows])
            ratio = np.array([r[pk]["mean_ms"] / r[bk]["mean_ms"] for r in rows])
            ymax = max(ymax, float(ratio.max()))
            ymin = min(ymin, float(ratio.min()))
            ax.plot(counts, ratio, label=SHORT_NAMES[scene][1 if sr else 0], color=color, marker=marker, lw=2.3, ms=5.8)
        ax.axhline(1.0, color=INK, ls="--", lw=1.4, zorder=1)
        ax.set_xscale("log", base=2)
        ax.set_xticks(ticks, [fmt_num(n, ",d", sr) for n in ticks])
        ax.set_xlim(ticks[0] / 1.13, ticks[-1] * 1.13)
        if len(workers) > 1:
            ax.set_title(f"w = {w}", loc="left", fontsize=11.5, weight="bold", pad=8)
        ax.set_xlabel("Broj dinamičkih tela (N)" if sr else "Dynamic bodies (N)")

    lo, hi = min(0.60, ymin * 0.92), ymax * 1.12
    for ax, _ in axes:
        ax.axhspan(lo, 1.0, color="#006F75", alpha=0.06, zorder=0)
        ax.axhspan(1.0, hi, color="#7A3E9D", alpha=0.05, zorder=0)
        ax.set_ylim(lo, hi)
        x0 = ticks[0]
        ax.text(x0, lo + (1.0 - lo) * 0.12, "← Platformator brži" if sr else "← Platformator faster",
                color="#005256", fontsize=8.8, weight="bold")
        ax.text(x0, hi - (hi - 1.0) * 0.10, "Box2D 3.2.0 brži →" if sr else "Box2D 3.2.0 faster →",
                color="#5B2C6F", fontsize=8.8, weight="bold")
    axes[0][0].set_ylabel("Platformator / Box2D 3.2.0")
    fig.legend(*axes[0][0].get_legend_handles_labels(), loc="upper center", bbox_to_anchor=(0.52, 0.86),
               ncol=min(5, len(scenes)), frameon=False, fontsize=9.5, handlelength=2.4)
    fig.text(0.07 if len(workers) > 1 else 0.09, 0.04, _footer(data, workers, sr), color=GREY, fontsize=9.1)
    return fig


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
    rows = _sorted_rows(data, scenario)

    fig, (ax1, ax2) = plt.subplots(1, 2, figsize=(13.8, 5.8), dpi=200)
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
    fig.legend(handles, labels, loc="upper center", bbox_to_anchor=(0.5, 0.945),
               ncol=min(4, len(handles)), frameon=False, fontsize=8.8)
    fig.text(0.5, 0.01, plot_footer(data, lang), ha="center", fontsize=8.2, color=GREY)
    plt.tight_layout(rect=[0, 0.035, 1, 0.83])
    return fig


def plot_overview(data, lang, series_order):
    points = [(scenario, max(rows, key=lambda row: row["n"])) for scenario, rows in data["sweeps"].items()]
    baseline = "platformator_w6" if "platformator_w6" in series_order else "platformator_w1"
    if not points or baseline not in series_order:
        raise ValueError("Overview requires a Platformator series at each selected population")
    x = np.arange(len(points))
    sr = lang == "sr"
    labels = []
    for scene, row in points:
        name, _, detail = TEXT[lang]["scenarios"][scene][0].partition(" (")
        short = detail.rstrip(")") if scene.startswith("broad_phase_") else name
        labels.append(f"{short}\n(N = {fmt_num(row['n'], ',d', sr)})")
    width = 0.82 / len(series_order)
    fig, (step, ratio) = plt.subplots(1, 2, figsize=(14, 5.8), dpi=200)
    title = "Poređenje 2D fizike" if sr else "Cross-engine 2D physics overview"
    fig.suptitle(title, fontsize=13.6, fontweight="bold", y=0.985)
    for index, key in enumerate(series_order):
        means = [row[key]["mean_ms"] for _, row in points]
        offset = (index - (len(series_order) - 1) / 2) * width
        color = SERIES_STYLE[key]["color"]
        step.bar(x + offset, means, width * 0.88, color=color, zorder=3, label=data["engines"][key]["label"])
        ratio.bar(x + offset, [value / row[baseline]["mean_ms"] for value, (_, row) in zip(means, points)],
                  width * 0.88, color=color, zorder=3)
    ratio.axhline(1, color="#444444", linestyle="--", linewidth=1.1, zorder=4)
    step.set(title=TEXT[lang]["y_time"], ylabel=TEXT[lang]["y_time"])
    step.set_ylim(bottom=0)
    relative_label = "Izmereno vreme u odnosu na" if sr else "Observed time relative to"
    ratio.set(title=f"{relative_label} {data['engines'][baseline]['label']}")
    ratio.set_ylim(bottom=0)
    for ax in (step, ratio):
        ax.set_xticks(x, labels, rotation=20 if len(points) > 3 else 0,
                      ha="right" if len(points) > 3 else "center")
    handles, names = step.get_legend_handles_labels()
    fig.legend(handles, names, loc="upper center", bbox_to_anchor=(0.5, 0.945), ncol=4,
               frameon=False, fontsize=8.8)
    fig.text(0.5, 0.02, plot_footer(data, lang), ha="center", fontsize=8.2, color=GREY)
    fig.tight_layout(rect=(0, 0.06, 1, 0.84))
    return fig


def plot_comparison(data, output_dir, languages=("en",), pdf=False, legacy_layout=False):
    require_schema(data)
    series = list(data["engines"])
    use_thesis = (not legacy_layout) and is_native_broad_phase(data)
    if use_thesis:
        setup_thesis_style()
    else:
        setup_style()
    for lang in languages:
        folder = output_dir / lang
        folder.mkdir(parents=True, exist_ok=True)
        with PdfPages(folder / "comparison.pdf") if pdf else nullcontext() as document:
            def save(fig, name):
                try:
                    fig.savefig(folder / name, dpi=200)
                    if document is not None:
                        document.savefig(fig)
                finally:
                    plt.close(fig)

            if use_thesis:
                save(plot_thesis_cost(data, lang), "broad_ns_per_body.png")
                workers = _workers_in(data)
                zoom_worker = 6 if 6 in workers else workers[0]
                zoom = plot_thesis_zoom(data, lang, zoom_worker)
                if zoom is not None:
                    save(zoom, f"broad_zoom_w{zoom_worker}.png")
                save(plot_thesis_ratio(data, lang), "broad_ratio.png")
            else:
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
    parser.add_argument("--legacy-layout", action="store_true",
                        help="Use separate per-scenario linear+log charts even for native broad-phase reports")
    args = parser.parse_args(argv)
    try:
        data = json.loads(args.input.read_text(encoding="utf-8"))
        output = args.output_dir or args.input.parent / "plots"
        plot_comparison(data, output, args.lang or ("en",), args.pdf, legacy_layout=args.legacy_layout)
    except (OSError, ValueError, KeyError) as error:
        parser.exit(1, f"Plotting failed. {error}\n")
    print(f"Saved plots in {output}")


if __name__ == "__main__":
    main()
