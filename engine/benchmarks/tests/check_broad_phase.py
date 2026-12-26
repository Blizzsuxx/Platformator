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
    "move_ns", "move_parallel_ns", "move_publish_ns", "move_serial_ns",
    "prepare_ns", "publish_ns", "structure_ns",
    "cells_ns", "reduce_ns", "reduce_gather_ns", "reduce_sort_ns", "reduce_apply_ns",
    "reduce_existing_ns", "reduce_lifecycle_ns",
    "reclaim_ns", "pair_queue_ns", "pair_queue_empty_ns", "pair_queue_serial_ns",
    "pair_queue_parallel_collect_ns", "pair_queue_parallel_publish_ns", "sleep_ns",
    "solver_kinematic_ns", "solver_islands_ns", "solver_map_ns", "solver_prepare_ns",
    "solver_integrate_vel_ns", "solver_warm_start_ns", "solver_bias_ns",
    "solver_integrate_pos_ns", "solver_relax_ns", "solver_restitution_ns", "solver_writeback_ns",
)
SOLVER_DIAG_TIMES = (
    "solver_kinematic_ns", "solver_islands_ns", "solver_map_ns", "solver_prepare_ns",
    "solver_integrate_vel_ns", "solver_warm_start_ns", "solver_bias_ns",
    "solver_integrate_pos_ns", "solver_relax_ns", "solver_restitution_ns", "solver_writeback_ns",
)
SOLVER_DIAG_COUNTS = (
    "solver_mapped_bodies", "solver_active_colors", "solver_color_passes",
    "solver_wide_blocks", "solver_scalar_constraints", "solver_overflow_contacts",
    "solver_restitution_batches",
)
GRID_DIAG_COUNTS = (
    "fat_bound_replacements", "additions", "dirty_cells", "cell_sync_ops",
    "cell_remove_ops", "cell_add_ops", "touched_cells_occ_0", "touched_cells_occ_1_4",
    "touched_cells_occ_5_8", "touched_cells_occ_9_plus",
    "touched_cells_small", "touched_cells_already_dense", "touched_cells_promoted",
    "touched_cells_dense_le_4",
    "touched_cells_occ_9_12", "touched_cells_occ_13_16", "touched_cells_occ_17_24",
    "touched_cells_occ_25_32", "touched_cells_occ_33_plus",
    "touched_ops_occ_0", "touched_ops_occ_1_4", "touched_ops_occ_5_8",
    "touched_ops_occ_9_12", "touched_ops_occ_13_16", "touched_ops_occ_17_24",
    "touched_ops_occ_25_32", "touched_ops_occ_33_plus",
    "delta_raw_pos", "delta_raw_neg", "delta_raw_total", "delta_raw_abs_sum",
    "delta_unique_pairs", "delta_groups_zero", "delta_groups_pos", "delta_groups_neg",
    "delta_net_abs_sum", "candidate_pairs_added", "candidate_pairs_removed",
    "candidate_pairs_witness_changed",
    "delta_origin_small", "delta_origin_dense", "delta_origin_promotion",
    "move_bodies_visited", "move_bodies_unchanged", "move_isolated_roots",
    "move_fallback_bodies", "move_translation_only", "move_rotation_only",
    "move_both_trans_rot", "move_parallel_batches", "move_serial_batches",
    "move_isolated_sync_requests", "move_isolated_sync_enqueues",
    "move_vis_already_dirty", "move_vis_sprite_lookups", "move_vis_invalidations",
    "pair_queue_empty_entries", "pair_queue_serial_entries",
    "pair_queue_parallel_entries", "pair_queue_parallel_appended_pairs",
    *SOLVER_DIAG_COUNTS,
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
        if scenario == "broad_phase_dense":
            self.assertGreater(run.metrics["counter.candidate_pair_count.avg"], 0)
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
                dirty = diag["dirty_cells"][i]
                occ9 = diag["touched_cells_occ_9_plus"][i]
                self.assertEqual(diag["touched_cells_occ_0"][i] + diag["touched_cells_occ_1_4"][i]
                                 + diag["touched_cells_occ_5_8"][i] + occ9, dirty)
                self.assertEqual(diag["touched_cells_occ_9_12"][i] + diag["touched_cells_occ_13_16"][i]
                                 + diag["touched_cells_occ_17_24"][i] + diag["touched_cells_occ_25_32"][i]
                                 + diag["touched_cells_occ_33_plus"][i], occ9)
                self.assertEqual(diag["touched_cells_small"][i] + diag["touched_cells_already_dense"][i]
                                 + diag["touched_cells_promoted"][i], dirty)
                ops_total = (diag["cell_sync_ops"][i] + diag["cell_remove_ops"][i]
                             + diag["cell_add_ops"][i])
                ops_sum = sum(diag[k][i] for k in (
                    "touched_ops_occ_0", "touched_ops_occ_1_4", "touched_ops_occ_5_8",
                    "touched_ops_occ_9_12", "touched_ops_occ_13_16", "touched_ops_occ_17_24",
                    "touched_ops_occ_25_32", "touched_ops_occ_33_plus",
                ))
                self.assertEqual(ops_sum, ops_total)
                self.assertEqual(diag["delta_raw_pos"][i] + diag["delta_raw_neg"][i],
                                 diag["delta_raw_total"][i])
                self.assertEqual(diag["delta_groups_zero"][i] + diag["delta_groups_pos"][i]
                                 + diag["delta_groups_neg"][i], diag["delta_unique_pairs"][i])
                self.assertLessEqual(diag["delta_net_abs_sum"][i], diag["delta_raw_abs_sum"][i])
                self.assertEqual(diag["delta_origin_small"][i] + diag["delta_origin_dense"][i]
                                 + diag["delta_origin_promotion"][i], diag["delta_raw_total"][i])
                self.assertLessEqual(diag["move_parallel_ns"][i] + diag["move_publish_ns"][i]
                                     + diag["move_serial_ns"][i], diag["move_ns"][i])
                self.assertLessEqual(diag["reduce_gather_ns"][i] + diag["reduce_sort_ns"][i]
                                     + diag["reduce_apply_ns"][i], diag["reduce_ns"][i])
                self.assertLessEqual(diag["reduce_existing_ns"][i] + diag["reduce_lifecycle_ns"][i],
                                     diag["reduce_apply_ns"][i])
                changed = diag["move_isolated_roots"][i] + diag["move_fallback_bodies"][i]
                self.assertEqual(diag["move_bodies_unchanged"][i] + changed, diag["move_bodies_visited"][i])
                self.assertEqual(diag["move_translation_only"][i] + diag["move_rotation_only"][i]
                                 + diag["move_both_trans_rot"][i], changed)
                self.assertEqual(diag["move_vis_already_dirty"][i] + diag["move_vis_sprite_lookups"][i], changed)
                self.assertLessEqual(diag["move_vis_invalidations"][i], diag["move_vis_sprite_lookups"][i])
                self.assertLessEqual(diag["move_isolated_sync_enqueues"][i],
                                     diag["move_isolated_sync_requests"][i])
                self.assertLessEqual(diag["move_isolated_sync_enqueues"][i],
                                     payload["counters"]["queued_sync_count"][i])
                if diag["move_parallel_batches"][i] == 0:
                    self.assertEqual(diag["move_parallel_ns"][i], 0)
                    self.assertEqual(diag["move_publish_ns"][i], 0)
                if diag["move_serial_batches"][i] == 0:
                    self.assertEqual(diag["move_serial_ns"][i], 0)
                pair_queue_children_ns = (
                    diag["pair_queue_empty_ns"][i]
                    + diag["pair_queue_serial_ns"][i]
                    + diag["pair_queue_parallel_collect_ns"][i]
                    + diag["pair_queue_parallel_publish_ns"][i]
                )
                self.assertLessEqual(pair_queue_children_ns, diag["pair_queue_ns"][i] + 16)
                if diag["pair_queue_empty_entries"][i] == 0:
                    self.assertEqual(diag["pair_queue_empty_ns"][i], 0)
                if diag["pair_queue_serial_entries"][i] == 0:
                    self.assertEqual(diag["pair_queue_serial_ns"][i], 0)
                if diag["pair_queue_parallel_entries"][i] == 0:
                    self.assertEqual(diag["pair_queue_parallel_collect_ns"][i], 0)
                    self.assertEqual(diag["pair_queue_parallel_publish_ns"][i], 0)
                    self.assertEqual(diag["pair_queue_parallel_appended_pairs"][i], 0)
                solver_children_ns = sum(diag[k][i] for k in SOLVER_DIAG_TIMES)
                self.assertLessEqual(solver_children_ns,
                                     payload["scopes_ns"]["resolve_collisions"][i] + 64)
                for key in SOLVER_DIAG_TIMES[2:]:
                    self.assertEqual(diag[key][i], 0, key)
                for key in SOLVER_DIAG_COUNTS:
                    self.assertEqual(diag[key][i], 0, key)
            if not render:
                self.assertEqual(sum(diag["move_vis_sprite_lookups"]), 0)
                self.assertEqual(sum(diag["move_vis_invalidations"]), 0)
            if scenario == "broad_phase_dense":
                self.assertGreater(sum(diag["touched_cells_already_dense"]), 0)
                self.assertGreater(sum(diag["touched_cells_occ_33_plus"]), 0)
            shared_diag_keys = [
                name for name in GRID_DIAG_COUNTS
                if name not in {"move_vis_already_dirty", "move_vis_sprite_lookups", "move_vis_invalidations"}
            ]
            diag_counts = [[diag[name][i] for name in shared_diag_keys] for i in range(self.steps)]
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
