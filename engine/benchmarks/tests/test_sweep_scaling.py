import csv
import importlib.util
import json
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import MagicMock, patch

SPEC = importlib.util.spec_from_file_location("sweep_scaling", Path(__file__).resolve().parents[1] / "sweep_scaling.py")
sweep = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(sweep)

SCOPES = sweep.SCOPES
COUNTERS = list(sweep.COUNTERS)


def fixture(path, value=1, workers=1, seed=0, warmup=0, repetition=0):
    with path.open("w", newline="") as handle:
        writer = csv.writer(handle)
        writer.writerow(["schema_version", "category", "name", "samples", "avg", "median", "p95", "p99", "min", "max", "unit"])
        for scope in SCOPES:
            metric = 0 if scope == "render" else value
            writer.writerow([sweep.SCHEMA_VERSION, "scope", scope, 0 if scope == "render" else 10, metric, metric, metric, metric, metric, metric, "ms"])
        counts = [0 if name in ("pre_solve_geometry_pairs", "kinematic_correction_geometry_pairs")
                  else 1 for name in COUNTERS]
        for counter, count in zip(COUNTERS, counts):
            writer.writerow([sweep.SCHEMA_VERSION, "counter", counter, 10, count, "", "", "", count, count, "count"])
    path.with_suffix(".manifest.json").write_text(json.dumps({"schema_version": sweep.SCHEMA_VERSION, "workers": workers, "effective_workers": workers, "seed": seed,
        "dt": 1 / 120, "measured_steps": 10, "requested_measured_steps": 10, "warmup_steps": warmup, "repetitions": 5, "repetition_index": repetition,
        "rendering": False, "render_samples": 0, "complete_capture": True, "scenario": "broad_phase",
        "validation_mode": "boundary-only", "timing_eligible": True,
        "build": {"commit": "fixture", "dirty": False, "source_sha256": "a" * 64, "compiler": "fixture", "flags": "-O3", "configuration": "Release", "sanitizer": "none", "work_probes": False, "debug_tools": False},
        "machine": {"cpu": "fixture"}, "dependencies": {"test": "fixture"}, "boundaries": {name: "fixture" for name in SCOPES},
        "physical_invariants": {"finite": True, "populations_valid": True, "supports_valid": True}}))
    with path.with_suffix(".samples.csv").open("w", newline="") as handle:
        writer = csv.writer(handle)
        writer.writerow(["schema_version", "sample_kind", "index"] + [name + "_ns" for name in SCOPES] + COUNTERS)
        for index in range(10):
            writer.writerow([sweep.SCHEMA_VERSION, "step", index] + [0 if name == "render" else int(value * 1e6) for name in SCOPES] + counts)


class SweepContract(unittest.TestCase):
    def test_lifecycle_scopes_require_complete_matching_capture(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "run.csv"
            fixture(path)
            metrics = sweep.parse_benchmark_csv(path)
            for scope in ("step_hook", "retirement", "deferred_grid_flush"):
                self.assertEqual(metrics[f"scope.{scope}.avg"], 1)
            manifest_path = path.with_suffix(".manifest.json")
            manifest = json.loads(manifest_path.read_text())
            for scope in ("step_hook", "retirement", "deferred_grid_flush"):
                del manifest["boundaries"][scope]
            manifest_path.write_text(json.dumps(manifest))
            with self.assertRaisesRegex(ValueError, "Incomplete machine/dependency/scope metadata"):
                sweep.parse_benchmark_csv(path)

    def test_current_schema_rejects_historical_captures(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "run.csv"
            for version in (2, 3, 4, sweep.SCHEMA_VERSION):
                fixture(path)
                manifest_path = path.with_suffix(".manifest.json")
                manifest = json.loads(manifest_path.read_text())
                manifest["schema_version"] = version
                manifest_path.write_text(json.dumps(manifest))
                for csv_path in (path, path.with_suffix(".samples.csv")):
                    with csv_path.open() as handle:
                        rows = list(csv.reader(handle))
                    for row in rows[1:]:
                        row[0] = str(version)
                    with csv_path.open("w", newline="") as handle:
                        csv.writer(handle).writerows(rows)
                if version != sweep.SCHEMA_VERSION:
                    with self.assertRaises(ValueError):
                        sweep.parse_benchmark_csv(path)
                else:
                    sweep.parse_benchmark_csv(path)
                    manifest["schema_version"] = 2
                    manifest_path.write_text(json.dumps(manifest))
                    with self.assertRaises(ValueError):
                        sweep.parse_benchmark_csv(path)

    def test_three_collision_passes(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "run.csv"
            fixture(path)
            raw = path.with_suffix(".samples.csv")
            with raw.open() as handle:
                rows = list(csv.reader(handle))
            for name in ("pre_solve_geometry_pairs", "kinematic_correction_geometry_pairs"):
                rows[1][rows[0].index(name)] = "1"
            for name in ("pending_narrow_phase_pair_count", "narrow_phase_pass_count", "broad_phase_pass_count"):
                rows[1][rows[0].index(name)] = "3"
            with raw.open("w", newline="") as handle:
                csv.writer(handle).writerows(rows)
            sweep.parse_benchmark_csv(path)
            rows[1][rows[0].index("narrow_phase_pass_count")] = "2"
            with raw.open("w", newline="") as handle:
                csv.writer(handle).writerows(rows)
            with self.assertRaisesRegex(ValueError, "Inconsistent collision pass counters"):
                sweep.parse_benchmark_csv(path)

    def test_inconsistent_collision_pass_counters_rejected(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "run.csv"
            fixture(path)
            raw = path.with_suffix(".samples.csv")
            with raw.open() as handle:
                rows = list(csv.reader(handle))
            rows[1][rows[0].index("pending_narrow_phase_pair_count")] = "2"
            with raw.open("w", newline="") as handle:
                csv.writer(handle).writerows(rows)
            with self.assertRaisesRegex(ValueError, "Inconsistent collision pass counters"):
                sweep.parse_benchmark_csv(path)

    def test_raw_removed_or_duplicate_counter_rejects(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "run.csv"
            old_metric = "collision_stay_event_count"
            for extra in (old_metric, "collision_enter_event_count"):
                fixture(path)
                raw = path.with_suffix(".samples.csv")
                with raw.open() as handle:
                    rows = list(csv.reader(handle))
                rows[0].append(extra)
                for row in rows[1:]:
                    row.append("0")
                with raw.open("w", newline="") as handle:
                    csv.writer(handle).writerows(rows)
                with self.assertRaises(ValueError):
                    sweep.parse_benchmark_csv(path)

    def test_persistent_contact_count_and_recipient_arguments(self):
        from types import SimpleNamespace
        for recipients in (0, 1, 2):
            command = sweep.apply_count_argument(["runner"], SimpleNamespace(
                scenario="persistent_contacts", scripted_endpoints=recipients), 100)
            self.assertEqual(command, ["runner", "--contact-pair-count", "100", "--scripted-endpoints", str(recipients)])
        self.assertEqual(sweep.sweep_parameter_name("persistent_contacts"), "contact_pair_count")


    def test_legacy_and_incomplete_data_reject(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "run.csv"
            path.write_text("category,name,avg\nscope,frame,1\n")
            with self.assertRaises(ValueError):
                sweep.parse_benchmark_csv(str(path))
            fixture(path)
            text = path.read_text().replace("scope,complete_step,", "scope,unknown_metric,")
            path.write_text(text)
            with self.assertRaises(ValueError):
                sweep.parse_benchmark_csv(str(path))

    def test_missing_manifest_and_failed_invariants_reject(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "run.csv"
            fixture(path)
            path.with_suffix(".manifest.json").unlink()
            with self.assertRaises((ValueError, FileNotFoundError)):
                sweep.parse_benchmark_csv(str(path))
            fixture(path)
            manifest = json.loads(path.with_suffix(".manifest.json").read_text())
            manifest["physical_invariants"]["finite"] = False
            path.with_suffix(".manifest.json").write_text(json.dumps(manifest))
            with self.assertRaises(ValueError):
                sweep.parse_benchmark_csv(str(path))

    def test_missing_build_provenance_rejects(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "run.csv"
            fixture(path)
            manifest_path = path.with_suffix(".manifest.json")
            manifest = json.loads(manifest_path.read_text())
            del manifest["build"]["source_sha256"]
            manifest_path.write_text(json.dumps(manifest))
            with self.assertRaises(ValueError):
                sweep.parse_benchmark_csv(path)

    def test_five_processes_per_population_preserve_raw_artifacts(self):
        with tempfile.TemporaryDirectory() as directory:
            output = Path(directory) / "aggregate.csv"
            runner = Path(directory) / "runner"
            runner.touch()
            calls = []
            def start_process(command, **kwargs):
                calls.append(command)
                self.assertIn("--workers", command)
                self.assertIn("--seed", command)
                path = Path(command[command.index("--csv-output") + 1])
                fixture(path, value=len(calls), workers=6, seed=19,
                    warmup=int(command[command.index("--warmup-frames") + 1]), repetition=int(command[command.index("--run-index") + 1]))
                process = MagicMock()
                process.__enter__.return_value = process
                process.wait.return_value = 0
                process.poll.return_value = 0
                return process
            with patch.object(sweep.subprocess, "Popen", side_effect=start_process):
                self.assertEqual(sweep.main(["--runner", str(runner), "--scenario", "broad_phase", "--step-size", "10", "--ending-step", "20",
                    "--workers", "6", "--seed", "19", "--repetitions", "5", "--measure-frames", "10", "--output", str(output)]), 0)
            self.assertEqual(len(calls), 10)
            paths = [Path(command[command.index("--csv-output") + 1]) for command in calls]
            self.assertEqual(len(set(paths)), 10)
            for path in paths:
                self.assertTrue(path.exists() and path.with_suffix(".manifest.json").exists() and path.with_suffix(".samples.csv").exists())
            with output.open() as handle:
                rows = list(csv.DictReader(handle))
            self.assertEqual(len(rows), 2)
            self.assertEqual(int(rows[0]["repetitions"]), 5)
            self.assertGreater(float(rows[0]["complete_step_run_stdev_ms"]), 0)


class PlotAndFailureContract(unittest.TestCase):
    def test_worker_affinity_mismatch_rejects_fresh_capture(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            runner = root / "runner"
            runner.touch()
            output = root / "aggregate.csv"
            process = MagicMock()
            process.__enter__.return_value = process
            process.wait.return_value = 0
            process.poll.return_value = 0

            def start(command, **_kwargs):
                path = Path(command[command.index("--csv-output") + 1])
                fixture(path, workers=6)
                manifest_path = path.with_suffix(".manifest.json")
                manifest = json.loads(manifest_path.read_text())
                manifest["effective_workers"] = 1
                manifest_path.write_text(json.dumps(manifest))
                return process

            with patch.object(sweep.subprocess, "Popen", side_effect=start):
                with self.assertRaisesRegex(ValueError, "Requested 6 workers but runner reported 1 available"):
                    sweep.main(["--runner", str(runner), "--scenario", "broad_phase", "--counts", "10",
                                "--workers", "6", "--output", str(output)])
            self.assertFalse(output.exists())

    def test_odd_population_is_preserved(self):
        from types import SimpleNamespace
        command = sweep.apply_count_argument([], SimpleNamespace(scenario="rigid_body_container"), 11)
        self.assertEqual(command, ["--box-count", "5", "--circle-count", "6"])

    def test_failed_process_never_produces_aggregate(self):
        import subprocess
        with tempfile.TemporaryDirectory() as directory:
            runner = Path(directory) / "runner"
            runner.touch()
            output = Path(directory) / "aggregate.csv"
            process = MagicMock()
            process.__enter__.return_value = process
            process.wait.return_value = 1
            process.poll.return_value = 1
            with patch.object(sweep.subprocess, "Popen", return_value=process):
                with self.assertRaises(subprocess.CalledProcessError):
                    sweep.main(["--runner", str(runner), "--scenario", "broad_phase", "--counts", "10", "--output", str(output)])
            self.assertFalse(output.exists())
            with self.assertRaises(ValueError):
                sweep.main(["--scenario", "broad_phase", "--counts", "10", "--repetitions", "4"])

    def test_output_limit_stops_sweep_and_preserves_partial_log(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            runner = root / "runner"
            runner.touch()
            output = root / "aggregate.csv"
            limits = sweep.CaptureLimits([output, output.with_suffix(".runs")], max_mib=64 / 2**20)
            process = MagicMock()
            process.__enter__.return_value = process
            process.poll.return_value = None

            def start(command, *, stdout, **_kwargs):
                stdout.write("x" * 128)
                stdout.flush()
                return process

            with patch.object(sweep, "CaptureLimits", return_value=limits), \
                    patch.object(sweep.subprocess, "Popen", side_effect=start) as launch:
                with self.assertRaises(sweep.BudgetExceeded):
                    sweep.main(["--runner", str(runner), "--scenario", "broad_phase", "--counts", "10",
                                "--output", str(output)])

            launch.assert_called_once()
            process.kill.assert_called_once()
            self.assertFalse(output.exists())
            log = (output.with_suffix(".runs") / "population-000010/run-00.log").read_text()
            command, captured = log.split("\n", 1)
            self.assertEqual(json.loads(command), launch.call_args.args[0])
            self.assertEqual(captured, "x" * 128)

    def test_plot_rejects_legacy_missing_metrics_and_validation(self):
        spec = importlib.util.spec_from_file_location("plot_scaling", Path(__file__).resolve().parents[1] / "plot_scaling.py")
        plot = importlib.util.module_from_spec(spec)
        with patch.dict(sys.modules, {"sweep_scaling": sweep}):
            spec.loader.exec_module(plot)
        from types import SimpleNamespace
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "plot.csv"
            path.write_text("frame_avg_ms,requested_count\n1,10\n")
            with self.assertRaises(ValueError):
                plot.load_rows(path)
            source = Path(directory) / "run.csv"
            fixture(source)
            row = sweep.build_result_row(SimpleNamespace(scenario="broad_phase", workers=1, seed=0, validate_invariants=False), 10,
                                         [sweep.parse_benchmark_csv(source)] * 5)
            row["comparison_workload"] = json.dumps(sweep.comparison_workload(sweep.load_manifest(source)))
            def write():
                with path.open("w", newline="") as handle:
                    writer = csv.DictWriter(handle, fieldnames=list(row))
                    writer.writeheader()
                    writer.writerow(row)
            write()
            self.assertEqual(len(plot.load_rows(path)), 1)
            workload = row.pop("comparison_workload")
            write()
            with self.assertRaises(ValueError):
                plot.load_rows(path)
            row["comparison_workload"] = workload
            row["validation_mode"] = "per-step"
            write()
            with self.assertRaises(ValueError):
                plot.load_rows(path)

    def test_plot_references_and_two_panel_generation(self):
        spec = importlib.util.spec_from_file_location("plot_scaling", Path(__file__).resolve().parents[1] / "plot_scaling.py")
        plot = importlib.util.module_from_spec(spec)
        with patch.dict(sys.modules, {"sweep_scaling": sweep}):
            spec.loader.exec_module(plot)
        from types import SimpleNamespace

        refs = plot.compute_reference_curve([100.0, 200.0, 400.0], [1.0, 2.0, 4.0], "N", anchor="first")
        self.assertEqual(refs, [1.0, 2.0, 4.0])
        quad = plot.compute_reference_curve([100.0, 200.0, 400.0], [1.0, 2.0, 4.0], "N2", anchor="first")
        self.assertEqual(quad, [1.0, 4.0, 16.0])
        for ref, expected in (("1", [1.0, 0.5, 0.25]), ("logN", [1.0, 0.75, 0.5]),
                              ("N", [1.0, 1.0, 1.0]), ("NlogN", [1.0, 1.5, 2.0]),
                              ("N2", [1.0, 2.0, 4.0])):
            curve = plot.compute_reference_curve([4.0, 8.0, 16.0], [1.0] * 3, ref,
                                                 anchor="first", normalized=True)
            self.assertEqual(curve, expected)

        primary = dict(scenario="moving_add_and_remove", sweep_parameter="churn_count", seed=0,
                       steady_count=1000, scripted_endpoints=0, workers=1)
        config = dict(dt=1 / 120, rendering=False, box_count=1000, circle_count=0)
        primary["comparison_workload"] = json.dumps(config)
        plot.validate_comparison([primary], [dict(primary, workers=6)])
        for field, value in (("scenario", "add_and_remove"), ("sweep_parameter", "steady_count"),
                             ("seed", 1), ("steady_count", 2000), ("scripted_endpoints", 2)):
            with self.subTest(field=field), self.assertRaisesRegex(ValueError, field):
                plot.validate_comparison([primary], [dict(primary, **{field: value})])
        for field, value in (("box_count", 0), ("circle_count", 1000), ("dt", 1 / 60), ("rendering", True)):
            comparison = dict(primary, workers=6, comparison_workload=json.dumps(dict(config, **{field: value})))
            with self.subTest(field=field), self.assertRaisesRegex(ValueError, field):
                plot.validate_comparison([primary], [comparison])
        with self.assertRaisesRegex(ValueError, "resolved workload"):
            plot.validate_comparison([primary], [dict(primary, comparison_workload="")])

        with tempfile.TemporaryDirectory() as directory:
            csv_w1 = Path(directory) / "w1.csv"
            csv_w6 = Path(directory) / "w6.csv"
            out_png = Path(directory) / "out.png"
            for csv_path, workers, mult in ((csv_w1, 1, 1.0), (csv_w6, 6, 0.5)):
                rows = []
                for idx, count in enumerate((50, 100, 200)):
                    src = Path(directory) / f"run_w{workers}_{idx}.csv"
                    fixture(src, value=mult * (count / 50.0), workers=workers)
                    rows.append(sweep.build_result_row(
                        SimpleNamespace(scenario="broad_phase", workers=workers, seed=0, validate_invariants=False),
                        count, [sweep.parse_benchmark_csv(src)] * 5))
                    rows[-1]["comparison_workload"] = json.dumps(sweep.comparison_workload(sweep.load_manifest(src)))
                with csv_path.open("w", newline="") as handle:
                    writer = csv.DictWriter(handle, fieldnames=list(rows[0]))
                    writer.writeheader()
                    writer.writerows(rows)

            argv_backup = sys.argv[:]
            try:
                sys.argv = [
                    "plot_scaling.py",
                    "--input", str(csv_w1),
                    "--compare", str(csv_w6),
                    "--two-panel",
                    "--include-cleanup",
                    "--references", "logN,N,NlogN,N2",
                    "--output", str(out_png),
                ]
                self.assertEqual(plot.main(), 0)
                self.assertTrue(out_png.is_file() and out_png.stat().st_size > 1000)
            finally:
                sys.argv = argv_backup


if __name__ == "__main__":
    unittest.main()
