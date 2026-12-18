"""Platformator runner output and shared settings for all engine comparisons."""

import csv
from dataclasses import dataclass
import hashlib
import json
import math
from pathlib import Path

BENCHMARK_BUILD_DIR = Path(__file__).resolve().parents[2] / "build/benchmark"
SCHEMA_VERSION = 6
SCOPES = ("complete_step", "physics", "render", "broad_phase", "narrow_phase", "resolve_collisions")
COUNTERS = ("object_count", "occupied_cell_count", "candidate_pair_count", "pending_narrow_phase_pair_count", "active_collision_count",
            "awake_dynamic_body_count", "queued_add_count", "queued_sync_count", "queued_remove_count", "collision_enter_event_count",
            "collision_exit_event_count", "pre_solve_geometry_pairs",
            "kinematic_correction_geometry_pairs", "post_solve_geometry_pairs",
            "broad_phase_pass_count", "narrow_phase_pass_count")
DYNAMIC_BROAD_PHASE = ("broad_phase_dynamic", "broad_phase_clusters", "broad_phase_sizes", "broad_phase_churn")
SCENARIOS = (*DYNAMIC_BROAD_PHASE, "broad_phase", "broad_phase_stress", "narrow_phase", "rigid_body_container", "add_and_remove",
             "moving_add_and_remove", "persistent_contacts", "ideal_world", "render_culling")
RENDER_PROFILES = ("all_visible", "half_visible", "ten_percent_visible", "none_visible",
                   "moving_camera", "moving_sprites", "moving_both")
BUILD_SETTINGS = ("compiler", "flags", "configuration", "sanitizer", "work_probes",
                  "debug_logging", "debug_draw", "debug_tools", "phase_timings")
SDL_ENV = {"SDL_VIDEODRIVER": "dummy", "SDL_AUDIODRIVER": "dummy", "SDL_RENDER_DRIVER": "software"}


def digest(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def write_report(path, report, limits):
    contents = (json.dumps({**report, "schema_version": SCHEMA_VERSION}, indent=2) + "\n").encode()
    limits.check(reserve_bytes=len(contents))
    with path.open("xb") as handle:
        handle.write(contents)


def is_add_remove_scenario(scenario):
    return scenario in {"add_and_remove", "moving_add_and_remove"}


def is_broad_phase_scenario(scenario):
    return scenario in DYNAMIC_BROAD_PHASE or scenario in {"broad_phase", "broad_phase_stress"}


def _number(value, field):
    number = float(value)
    if not math.isfinite(number) or number < 0:
        raise ValueError(f"Invalid finite nonnegative {field}: {value}")
    return number


def require_schema(report):
    if not isinstance(report, dict) or report.get("schema_version") != SCHEMA_VERSION:
        raise ValueError(f"Expected benchmark schema {SCHEMA_VERSION}")


def validate_build(build):
    if not isinstance(build, dict) or not {"commit", "dirty", "source_sha256", *BUILD_SETTINGS} <= build.keys():
        raise ValueError("Incomplete benchmark build provenance")
    if type(build["phase_timings"]) is not bool:
        raise ValueError("Invalid phase timing setting")
    fingerprint = build["source_sha256"]
    if not isinstance(fingerprint, str) or len(fingerprint) != 64 or any(c not in "0123456789abcdef" for c in fingerprint):
        raise ValueError("Invalid source fingerprint")
    if build["debug_tools"] != (build["debug_logging"] or build["debug_draw"]):
        raise ValueError("Inconsistent debug settings")


def load_manifest(path):
    manifest = json.loads(Path(path).with_suffix(".manifest.json").read_text())
    require_schema(manifest)
    required = {"scenario", "resolved_parameters", "workers", "effective_workers", "seed", "dt",
                "repetitions", "repetition_index", "measured_steps", "requested_measured_steps", "warmup_steps",
                "rendering", "render_samples", "complete_capture", "physical_invariants", "build", "machine",
                "dependencies", "boundaries"}
    if not required <= manifest.keys():
        raise ValueError(f"Expected benchmark manifest schema {SCHEMA_VERSION}")
    if not manifest["complete_capture"] or manifest["measured_steps"] <= 0 or manifest["measured_steps"] != manifest["requested_measured_steps"]:
        raise ValueError("Benchmark capture is empty, truncated, or stopped before the requested steps")
    if manifest["render_samples"] != (manifest["measured_steps"] if manifest["rendering"] else 0):
        raise ValueError("Benchmark capture has the wrong number of rendered frames")
    if manifest["workers"] <= 0 or manifest["seed"] < 0 or manifest["repetitions"] <= 0 or not math.isfinite(manifest["dt"]) or manifest["dt"] <= 0:
        raise ValueError("Invalid resolved run parameters")
    mode = manifest.get("validation_mode")
    if mode not in ("per-step", "boundary-only") or manifest.get("timing_eligible") is not (mode == "boundary-only"):
        raise ValueError("Missing or contradictory validation instrumentation label")
    validate_build(manifest["build"])
    if not manifest["machine"] or not manifest["dependencies"] or set(SCOPES) != manifest["boundaries"].keys():
        raise ValueError("Incomplete machine/dependency/scope metadata")
    if any(manifest["physical_invariants"].get(key) is not True for key in ("finite", "populations_valid", "supports_valid")):
        raise ValueError("Benchmark physical/population validation did not pass")
    return manifest


@dataclass
class BenchmarkRun:
    manifest: dict
    metrics: dict
    step_ns: list[int]


def read_run(csv_path, *, expected=None, collect_steps=False, object_count=None):
    """Validate a complete Platformator run once, keeping individual steps only for comparisons."""
    path = Path(csv_path)
    manifest = load_manifest(path)
    if expected is not None:
        build = manifest["build"]
        if (build["configuration"] != "Release" or build["sanitizer"] != "none"
                or build["work_probes"] or build["debug_tools"]):
            raise ValueError("Expected Release without sanitizer, work probes or debug tools")
        if manifest["effective_workers"] != manifest["workers"]:
            raise ValueError(f"Requested {manifest['workers']} workers but runner reported "
                             f"{manifest['effective_workers']} available")
        for key, value in expected.items():
            if manifest.get(key) != value:
                raise ValueError(f"Unexpected {key} in {path}: expected {value}, got {manifest.get(key)}")
    step_ns = []
    metrics, seen = {}, set()
    with path.open(newline="", encoding="utf-8") as handle:
        reader = csv.DictReader(handle)
        header = ["schema_version", "category", "name", "samples", "avg", "median", "p95", "p99", "min", "max", "unit"]
        if reader.fieldnames != header:
            raise ValueError(f"Expected benchmark CSV schema {SCHEMA_VERSION}")
        for row in reader:
            category, name = row["category"], row["name"]
            key = (category, name)
            allowed = SCOPES if category == "scope" else COUNTERS if category == "counter" else ()
            if row["schema_version"] != str(SCHEMA_VERSION) or name not in allowed or key in seen:
                raise ValueError(f"Unknown/duplicate benchmark metric: {key}")
            seen.add(key)
            expected_unit = "ms" if category == "scope" else "count"
            if row["unit"] != expected_unit:
                raise ValueError(f"Unexpected units for {key}")
            samples = int(row["samples"])
            expected_samples = manifest["render_samples"] if key == ("scope", "render") else manifest["measured_steps"]
            if samples != expected_samples:
                raise ValueError(f"Sample count mismatch for {key}")
            fields = ("avg", "median", "p95", "p99", "min", "max") if category == "scope" else ("avg", "min", "max")
            for field in fields:
                metrics[f"{category}.{name}.{field}"] = _number(row[field], f"{category}.{name}.{field}")
    required = {("scope", name) for name in SCOPES} | {("counter", name) for name in COUNTERS}
    if seen != required:
        raise ValueError(f"Missing benchmark metrics: {required - seen}")
    raw_counts = {"step": 0, "render": 0}
    totals = dict.fromkeys(SCOPES, 0)
    with path.with_suffix(".samples.csv").open(newline="", encoding="utf-8") as handle:
        reader = csv.DictReader(handle)
        columns = {"schema_version", "sample_kind", "index"} | {name + "_ns" for name in SCOPES} | set(COUNTERS)
        if columns != set(reader.fieldnames or ()) or len(reader.fieldnames or ()) != len(columns):
            raise ValueError(f"Raw sample columns must exactly match benchmark schema {SCHEMA_VERSION}")
        for row in reader:
            kind = row["sample_kind"]
            if row["schema_version"] != str(SCHEMA_VERSION) or kind not in raw_counts or int(row["index"]) != raw_counts[kind]:
                raise ValueError("Invalid raw sample order/schema")
            raw_counts[kind] += 1
            if collect_steps and kind == "step":
                step_ns.append(int(row["complete_step_ns"]))
            for name in SCOPES:
                value = _number(row[name + "_ns"], name)
                if (kind == "render") == (name == "render"):
                    totals[name] += value
            counters = {name: _number(row[name], name) for name in COUNTERS}
            if kind == "step" and object_count is not None and counters["object_count"] != object_count:
                raise ValueError(f"Unexpected population in {path}")
            pre = counters["pre_solve_geometry_pairs"]
            correction = counters["kinematic_correction_geometry_pairs"]
            post = counters["post_solve_geometry_pairs"]
            if (counters["pending_narrow_phase_pair_count"] != pre + correction + post
                    or counters["narrow_phase_pass_count"] != (pre > 0) + (correction > 0) + (post > 0)
                    or counters["broad_phase_pass_count"] not in (0, 1, 2, 3)):
                raise ValueError("Inconsistent collision pass counters")
    if raw_counts != {"step": manifest["measured_steps"], "render": manifest["render_samples"]}:
        raise ValueError("Raw sample count does not match its manifest")
    for name in SCOPES:
        count = manifest["render_samples"] if name == "render" else manifest["measured_steps"]
        average = totals[name] / count / 1e6 if count else 0
        if not math.isclose(average, metrics[f"scope.{name}.avg"], rel_tol=1e-6, abs_tol=1e-9):
            raise ValueError(f"Summary/raw average mismatch for {name}")
    metrics["phase_timings"] = manifest["build"]["phase_timings"]
    if not metrics["phase_timings"] and any(totals[s] for s in SCOPES if s not in ("complete_step", "render")):
        raise ValueError("Unexpected physics timings in a standard capture")
    return BenchmarkRun(manifest, metrics, step_ns)
