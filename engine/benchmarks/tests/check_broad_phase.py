"""CTest integration check. Validation runs are never used as performance samples."""
import csv
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from benchmark_data import COUNTERS, DYNAMIC_BROAD_PHASE, SDL_ENV, read_run


def invoke(*command):
    result = subprocess.run(command, env=os.environ | SDL_ENV, stdout=subprocess.PIPE,
                            stderr=subprocess.STDOUT, timeout=60, text=True)
    if result.returncode:
        raise RuntimeError(result.stdout[-1500:])
    return result.stdout


class BroadPhaseTest(unittest.TestCase):
    # Partial cluster, two replacements per step and two direction changes.
    count, steps = 209, 109

    def platformator(self, scenario, path, render):
        invoke(platformator, "--scenario", scenario, "--workers", "1", "--broad-count", str(self.count),
               "--dt", str(1 / 120), "--warmup-frames", "0", "--measure-frames", str(self.steps),
               "--validate-invariants", "--csv-output", path, *(["--render-uncapped"] if render else []))
        run = read_run(path, object_count=self.count + int(render))
        self.assertEqual(run.manifest["render_samples"], self.steps if render else 0)
        self.assertFalse(run.manifest["timing_eligible"])
        self.assertNotIn("seed", run.manifest)
        self.assertNotIn("seed_policy", run.manifest["resolved_parameters"])
        self.assertEqual(run.metrics["counter.active_collision_count.max"], 0)
        self.assertEqual(run.metrics["counter.awake_dynamic_body_count.min"], self.count)
        with path.with_suffix(".samples.csv").open() as f:
            return [[row[name] for name in COUNTERS if name != "object_count"]
                    for row in csv.DictReader(f) if row["sample_kind"] == "step"]

    def test_shared_trajectories(self):
        for scenario in DYNAMIC_BROAD_PHASE:
            with self.subTest(scenario=scenario), tempfile.TemporaryDirectory() as tmp:
                root = Path(tmp)
                self.assertEqual(self.platformator(scenario, root / "headless.csv", False),
                                 self.platformator(scenario, root / "render.csv", True))
                if not box2d:
                    continue
                sample = json.loads(invoke(box2d, "--scenario", scenario, "--count", str(self.count),
                                           "--physics-fps", "120", "--warmup-frames", "0",
                                           "--measure-frames", str(self.steps), "--validate-invariants"))
                self.assertEqual(sample["avg_awake_bodies"], self.count)
                self.assertTrue(sample["validated_each_step"])
                for metric in ("avg_pairs_ms", "avg_refit_ms"):
                    self.assertGreaterEqual(sample[metric], 0)


if __name__ == "__main__":
    platformator = sys.argv[1]
    box2d = sys.argv[2] if len(sys.argv) > 2 else None
    unittest.main(argv=sys.argv[:1])
