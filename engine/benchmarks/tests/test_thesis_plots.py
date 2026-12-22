"""Exercise the plotting and PMU commands without running a capture."""
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import benchmark_data as data
import plot_cross_engine as cross
import plot_thesis as thesis
import thesis_pmu as pmu


def comparison(counts):
    keys = ("platformator_w1", "box2d_v3_w1")
    rows = [{"n": n, **{key: {"mean_ms": 1, "runs": [{"mean_ms": 1}]} for key in keys}} for n in counts]
    return {
        "schema_version": data.SCHEMA_VERSION,
        "engines": {key: {"workers": 1, "label": key} for key in keys},
        "meta": {"fps": 120, "warmup_steps": 0, "measure_steps": 96, "repetitions": 1, "affinity": {"1": "4"}},
        "sweeps": {"broad_phase_dynamic": rows},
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
