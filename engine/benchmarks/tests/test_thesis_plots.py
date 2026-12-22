"""Exercise the plotting and PMU commands without running a capture."""
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import benchmark_data as data
import plot_cross_engine as cross
import plot_scaling as scaling
import plot_thesis as thesis
import thesis_pmu as pmu


def comparison(counts, scenarios=("broad_phase_dynamic",), workers=(1,)):
    keys = tuple(f"{engine}_w{w}" for w in workers for engine in ("platformator", "box2d_v3"))
    sweeps = {}
    for idx, scene in enumerate(scenarios):
        scale = 1.0 + 0.1 * idx
        sweeps[scene] = [
            {"n": n, **{key: {"mean_ms": scale, "runs": [{"mean_ms": scale}]} for key in keys}}
            for n in counts
        ]
    return {
        "schema_version": data.SCHEMA_VERSION,
        "engines": {key: {"workers": int(key.rsplit("_w", 1)[1]), "label": key} for key in keys},
        "meta": {"fps": 120, "warmup_steps": 0, "measure_steps": 96, "repetitions": 1,
                 "affinity": {"1": "4", "6": "0,2,4,6,8,10"}},
        "sweeps": sweeps,
    }


class ThesisPlots(unittest.TestCase):
    def setUp(self):
        self.enterContext(cross.plt.rc_context())
        self.addCleanup(cross.plt.close, "all")
        self.output = Path(self.enterContext(tempfile.TemporaryDirectory()))
        self.figures = {}
        self.enterContext(patch("matplotlib.figure.Figure.savefig",
                                lambda fig, path, **kwargs: self.figures.update({path.name: fig})))

    def test_unsorted_populations_and_no_zoom_points(self):
        counts = [16384, 65536, 32768]
        report = comparison(counts)
        cross.plot_comparison(report, self.output)
        self.assertEqual(set(self.figures), {"broad_ns_per_body.png", "broad_ratio.png"})
        for fig in self.figures.values():
            axis = fig.axes[0]
            self.assertEqual(list(axis.lines[0].get_xdata()), sorted(counts))
            self.assertGreater(axis.get_xlim()[1], max(counts))
        self.assertEqual([row["n"] for row in report["sweeps"]["broad_phase_dynamic"]], counts)

    def test_zoom_and_ratio_use_actual_populations(self):
        report = comparison([4096, 65536, 512])
        report["sweeps"]["broad_phase_sizes"] = comparison([2048, 1024])["sweeps"]["broad_phase_dynamic"]
        cross.plot_comparison(report, self.output, languages=["sr"])
        zoom = self.figures["broad_zoom_w1.png"]
        self.assertIn("4 096", zoom.texts[0].get_text())
        self.assertEqual(list(zoom.axes[0].get_xticks()), [512, 4096])
        self.assertEqual(list(self.figures["broad_ratio.png"].axes[0].get_xticks()), [512, 1024, 2048, 4096, 65536])

    def test_box2d_captions_match_runs_and_scene(self):
        report = {"schema_version": data.SCHEMA_VERSION, "workers": 1, "warmup_steps": 5,
                  "measure_steps": 30, "repetitions": 3, "fps": 60,
                  "engines": {key: {"runs": [{"median_ms": 1}] * 3} for key in ("Platformator", "Box2D v3.2.0")}}
        for scene in ("smash", "large_pyramid", "many_pyramids"):
            for lang, floor in (("sr", "podloge"), ("en", "floors")):
                with self.subTest(scene=scene, lang=lang):
                    thesis.plot_box2d(dict(report, scenario=scene), self.output, [lang])
                    fig = self.figures[f"{scene}_w1.png"]
                    self.assertIn("n = 3", fig.texts[1].get_text())
                    self.assertEqual(floor in fig.texts[-1].get_text(), scene == "many_pyramids")

    def test_pmu_plot_orders_deltas_like_populations(self):
        meta = {"scenario": pmu.SCENE, "workers_cpus": {"1": "4"}, "pairs": 3,
                "extra_steps": {"4096": 576, "2048": 960}, "warmup": 24, "baseline": 12}
        rows = [{"workers": 1, "bodies": n, "engine": engine, "IPC": 1, "cache-misses": 2,
                 "L1-dcache-load-misses": 3, "dTLB-load-misses": 4}
                for n in (4096, 2048) for engine in ("platformator", "box2d_v3")]
        thesis.plot_pmu({"schema_version": data.SCHEMA_VERSION, "meta": meta, "summary": rows}, self.output)
        fig = self.figures["pmu_cache_tlb_w1.png"]
        self.assertIn("(12 + Δ) − 12 measured steps after 24 warmup", fig.texts[-1].get_text())
        self.assertIn("960 / 576", fig.texts[-1].get_text())

    def test_pmu_capture_defaults_to_one_point_and_honors_overrides(self):
        with patch.object(pmu, "capture") as capture:
            args = ["capture", "--output", str(self.output)]
            pmu.main(args)
            self.assertEqual(capture.call_args.args[2:], ([1], [2048]))
            pmu.main(args + ["--workers", "1,6", "--counts", "4096,8192"])
            self.assertEqual(capture.call_args.args[2:], ([1, 6], [4096, 8192]))

    def test_mixed_clusters_only_and_localized_labels(self):
        scene = "broad_phase_clusters_mixed"
        report = comparison([512, 2048, 16384], scenarios=(scene,))
        for lang, sr_idx in (("en", 0), ("sr", 1)):
            with self.subTest(lang=lang):
                self.figures.clear()
                cross.plot_comparison(report, self.output, languages=[lang])
                self.assertEqual(set(self.figures), {"broad_ns_per_body.png", "broad_zoom_w1.png", "broad_ratio.png"})
                expected_short = cross.SHORT_NAMES[scene][sr_idx]
                for name in ("broad_ns_per_body.png", "broad_zoom_w1.png"):
                    visible = [ax for ax in self.figures[name].axes if ax.get_visible()]
                    self.assertEqual(len(visible), 1)
                    self.assertEqual(visible[0].get_title(loc="left"), expected_short)
                ratio_fig = self.figures["broad_ratio.png"]
                legend_labels = [t.get_text() for t in ratio_fig.legends[0].get_texts()]
                self.assertEqual(legend_labels, [expected_short])
                self.figures.clear()
                cross.plot_comparison(report, self.output, languages=[lang], legacy_layout=True)
                self.assertEqual(len(self.figures), 2)
                self.assertIn("04_summary_overview_cross_engine.png", self.figures)
                matching = [f for name, f in self.figures.items() if name.endswith(f"_{scene}_cross_engine.png")]
                self.assertEqual(len(matching), 1)
                expected_full = cross.TEXT[lang]["scenarios"][scene][0]
                self.assertEqual(matching[0]._suptitle.get_text(), expected_full)

    def test_all_five_dynamic_scenarios_standard_and_legacy(self):
        scenes = data.DYNAMIC_BROAD_PHASE
        self.assertEqual(len(scenes), 5)
        report = comparison([512, 2048, 16384], scenarios=scenes, workers=(1, 6))
        for lang, sr_idx in (("en", 0), ("sr", 1)):
            with self.subTest(lang=lang):
                expected_shorts = [cross.SHORT_NAMES[s][sr_idx] for s in scenes]
                self.figures.clear()
                cross.plot_comparison(report, self.output, languages=[lang])
                self.assertEqual(set(self.figures), {"broad_ns_per_body.png", "broad_zoom_w6.png", "broad_ratio.png"})
                for name in ("broad_ns_per_body.png", "broad_zoom_w6.png"):
                    fig = self.figures[name]
                    visible = [ax for ax in fig.axes if ax.get_visible()]
                    hidden = [ax for ax in fig.axes if not ax.get_visible()]
                    self.assertEqual(len(visible), 5)
                    self.assertEqual(len(hidden), 1)
                    self.assertEqual([ax.get_title(loc="left") for ax in visible], expected_shorts)
                ratio_fig = self.figures["broad_ratio.png"]
                self.assertEqual(len(ratio_fig.axes), 2)
                for ax in ratio_fig.axes:
                    series_lines = [ln for ln in ax.lines if ln.get_label() in expected_shorts]
                    self.assertEqual([ln.get_label() for ln in series_lines], expected_shorts)
                    self.assertEqual(len({ln.get_color() for ln in series_lines}), 5)
                    self.assertEqual(len({ln.get_marker() for ln in series_lines}), 5)
                legend_labels = [t.get_text() for t in ratio_fig.legends[0].get_texts()]
                self.assertEqual(legend_labels, expected_shorts)

                self.figures.clear()
                cross.plot_comparison(report, self.output, languages=[lang], legacy_layout=True)
                self.assertIn("04_summary_overview_cross_engine.png", self.figures)
                self.assertEqual(len(self.figures), 6)
                for s in scenes:
                    matching = [f for name, f in self.figures.items() if name.endswith(f"_{s}_cross_engine.png")]
                    self.assertEqual(len(matching), 1)
                    self.assertEqual(matching[0]._suptitle.get_text(), cross.TEXT[lang]["scenarios"][s][0])
                overview = self.figures["04_summary_overview_cross_engine.png"]
                self.assertEqual(len(overview.axes[0].get_xticklabels()), 5)
                self.assertEqual(len(overview.axes[0].containers[0]), 5)

    def test_one_two_and_four_scenario_layouts(self):
        all_five = data.DYNAMIC_BROAD_PHASE
        cases = (
            (all_five[:1], 1, 0),
            (all_five[:2], 2, 0),
            ((all_five[0], all_five[1], all_five[3], all_five[4]), 4, 0),
        )
        for subset, expected_vis, expected_hid in cases:
            with self.subTest(count=len(subset)):
                self.figures.clear()
                cross.plot_comparison(comparison([512, 2048], scenarios=subset), self.output)
                for name in ("broad_ns_per_body.png", "broad_zoom_w1.png"):
                    fig = self.figures[name]
                    visible = [ax for ax in fig.axes if ax.get_visible()]
                    hidden = [ax for ax in fig.axes if not ax.get_visible()]
                    self.assertEqual(len(visible), expected_vis)
                    self.assertEqual(len(hidden), expected_hid)
                    self.assertEqual([ax.get_title(loc="left") for ax in visible],
                                     [cross.SHORT_NAMES[s][0] for s in subset])

    def test_ratio_raises_instead_of_truncating(self):
        report = comparison([512, 2048], scenarios=data.DYNAMIC_BROAD_PHASE)
        with patch.object(cross, "RATIO_COLORS", cross.RATIO_COLORS[:4]):
            with self.assertRaises(ValueError):
                cross.plot_thesis_ratio(report, "en")

    def test_scaling_localized_titles_for_mixed_clusters(self):
        scene = "broad_phase_clusters_mixed"
        rows = [{"scenario": scene, "workers": 6}]
        for lang in ("en", "sr"):
            with self.subTest(lang=lang):
                self.assertIn(scene, scaling.SCENARIO_TITLES[lang])
                localized = scaling.SCENARIO_TITLES[lang][scene]
                self.assertNotEqual(localized, scene)
                self.assertIn(localized, scaling.build_title(rows, lang=lang))
