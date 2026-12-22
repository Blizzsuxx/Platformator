"""CTest integration check. Validation runs are never used as performance samples."""
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from benchmark_data import COUNTERS, DYNAMIC_BROAD_PHASE, SCHEMA_VERSION, SDL_ENV, read_run


def invoke(*command):
    result = subprocess.run(command, env=os.environ | SDL_ENV, stdout=subprocess.PIPE,
                            stderr=subprocess.STDOUT, timeout=60, text=True)
    if result.returncode:
        raise RuntimeError(result.stdout[-1500:])
    return result.stdout


GRID_DIAG_TIMES = (
    "move_ns", "move_publish_ns", "prepare_ns", "publish_ns", "structure_ns",
    "cells_ns", "reduce_ns", "reclaim_ns", "pair_queue_ns", "sleep_ns",
)
GRID_DIAG_COUNTS = (
    "fat_bound_replacements", "additions", "dirty_cells", "cell_sync_ops",
    "cell_remove_ops", "cell_add_ops", "touched_cells_occ_0", "touched_cells_occ_1_4",
    "touched_cells_occ_5_8", "touched_cells_occ_9_plus",
)


class BroadPhaseTest(unittest.TestCase):
    # Partial cluster, two replacements per step and two direction changes.
    count, steps = 209, 109

    def platformator(self, scenario, path, render):
        invoke(platformator, "--scenario", scenario, "--workers", "1", "--broad-count", str(self.count),
               "--dt", str(1 / 120), "--warmup-frames", "0", "--measure-frames", str(self.steps),
               "--validate-invariants", "--output", path, *(["--render-uncapped"] if render else []))
        run = read_run(path, object_count=self.count + int(render))
        self.assertEqual(run.manifest["render_samples"], self.steps if render else 0)
        self.assertFalse(run.manifest["timing_eligible"])
        self.assertNotIn("seed", run.manifest)
        self.assertNotIn("seed_policy", run.manifest["resolved_parameters"])
        self.assertEqual(run.metrics["counter.active_collision_count.max"], 0)
        self.assertEqual(run.metrics["counter.awake_dynamic_body_count.min"], self.count)
        payload = json.loads(path.read_text(encoding="utf-8"))
        self.assertEqual(payload["schema_version"], SCHEMA_VERSION)
        phase_timings = run.manifest["build"]["phase_timings"]
        self.assertEqual("grid_diagnostics" in payload, phase_timings)
        diag_counts = None
        if phase_timings:
            diag = payload["grid_diagnostics"]
            self.assertEqual(set(diag), set(GRID_DIAG_TIMES) | set(GRID_DIAG_COUNTS))
            for key, values in diag.items():
                self.assertEqual(len(values), self.steps, key)
                self.assertTrue(all(type(v) is int and v >= 0 for v in values), key)
            for i in range(self.steps):
                occ_sum = (diag["touched_cells_occ_0"][i] + diag["touched_cells_occ_1_4"][i]
                           + diag["touched_cells_occ_5_8"][i] + diag["touched_cells_occ_9_plus"][i])
                self.assertEqual(occ_sum, diag["dirty_cells"][i])
                self.assertLessEqual(diag["move_publish_ns"][i], diag["move_ns"][i])
            diag_counts = [[diag[name][i] for name in GRID_DIAG_COUNTS] for i in range(self.steps)]
        counters = payload["counters"]
        return ([[counters[name][i] for name in COUNTERS if name != "object_count"]
                 for i in range(self.steps)], diag_counts)

    def test_shared_trajectories(self):
        for scenario in DYNAMIC_BROAD_PHASE:
            with self.subTest(scenario=scenario), tempfile.TemporaryDirectory() as tmp:
                root = Path(tmp)
                self.assertEqual(self.platformator(scenario, root / "headless.json", False),
                                 self.platformator(scenario, root / "render.json", True))
                if not box2d:
                    continue
                sample = json.loads(invoke(box2d, "--scenario", scenario, "--count", str(self.count),
                                           "--physics-fps", "120", "--warmup-frames", "0",
                                           "--measure-frames", str(self.steps), "--validate-invariants"))
                self.assertEqual(sample["schema_version"], SCHEMA_VERSION)
                self.assertEqual(sample["avg_awake_bodies"], self.count)
                self.assertTrue(sample["validated_each_step"])
                for metric in ("avg_pairs_ms", "avg_refit_ms"):
                    self.assertGreaterEqual(sample[metric], 0)


if __name__ == "__main__":
    platformator = sys.argv[1]
    box2d = sys.argv[2] if len(sys.argv) > 2 else None
    unittest.main(argv=sys.argv[:1])
