"""Platformator runner output and shared settings for all engine comparisons."""

from dataclasses import dataclass
import hashlib
import json
import math
from pathlib import Path

BENCHMARK_BUILD_DIR = Path(__file__).resolve().parents[2] / "build/benchmark"
SCHEMA_VERSION = 7
SCOPES = ("complete_step", "physics", "render", "broad_phase", "narrow_phase", "resolve_collisions")
COUNTERS = ("object_count", "occupied_cell_count", "candidate_pair_count", "pending_narrow_phase_pair_count", "active_collision_count",
            "awake_dynamic_body_count", "queued_add_count", "queued_sync_count", "queued_remove_count", "collision_enter_event_count",
            "collision_exit_event_count", "pre_solve_geometry_pairs",
            "kinematic_correction_geometry_pairs", "post_solve_geometry_pairs",
            "broad_phase_pass_count", "narrow_phase_pass_count")
DYNAMIC_BROAD_PHASE = ("broad_phase_dynamic", "broad_phase_clusters", "broad_phase_clusters_mixed", "broad_phase_sizes", "broad_phase_churn", "broad_phase_dense")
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
    if type(value) not in (int, float) or not math.isfinite(value) or value < 0:
        raise ValueError(f"Invalid finite nonnegative {field}: {value}")
    return float(value)


def validate_samples(values, count, field="samples_ns", *, minimum=1):
    if not isinstance(values, list) or len(values) != count:
        raise ValueError(f"Expected {count} samples in {field}")
    if any(type(value) is not int or value < minimum for value in values):
        raise ValueError(f"Expected integers >= {minimum} in {field}")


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
    manifest = json.loads(Path(path).read_text(encoding="utf-8"))
    require_schema(manifest)
    required = {"scenario", "resolved_parameters", "workers", "effective_workers", "dt",
                "repetitions", "repetition_index", "measured_steps", "requested_measured_steps", "warmup_steps",
                "rendering", "render_samples", "complete_capture", "physical_invariants", "build", "machine",
                "dependencies", "boundaries"}
    if not required <= manifest.keys():
        raise ValueError(f"Expected benchmark schema {SCHEMA_VERSION}")
    if not manifest["complete_capture"] or manifest["measured_steps"] <= 0 or manifest["measured_steps"] != manifest["requested_measured_steps"]:
        raise ValueError("Benchmark capture is empty, truncated, or stopped before the requested steps")
    if manifest["render_samples"] != (manifest["measured_steps"] if manifest["rendering"] else 0):
        raise ValueError("Benchmark capture has the wrong number of rendered frames")
    if manifest["workers"] <= 0 or manifest["repetitions"] <= 0 or not math.isfinite(manifest["dt"]) or manifest["dt"] <= 0:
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


def read_run(json_path, *, expected=None, collect_steps=False, object_count=None):
    """Validate a complete schema-7 Platformator JSON run, keeping samples_ns when requested."""
    path = Path(json_path)
    data = load_manifest(path)
    if expected is not None:
        build = data["build"]
        if (build["configuration"] != "Release" or build["sanitizer"] != "none"
                or build["work_probes"] or build["debug_tools"]):
            raise ValueError("Expected Release without sanitizer, work probes or debug tools")
        if data["effective_workers"] != data["workers"]:
            raise ValueError(f"Requested {data['workers']} workers but runner reported "
                             f"{data['effective_workers']} available")
        for key, value in expected.items():
            if data.get(key) != value:
                raise ValueError(f"Unexpected {key} in {path}: expected {value}, got {data.get(key)}")

    summary = data.get("summary")
    scopes_summary = summary.get("scopes") if isinstance(summary, dict) else None
    counters_summary = summary.get("counters") if isinstance(summary, dict) else None
    if not isinstance(scopes_summary, dict) or not isinstance(counters_summary, dict):
        raise ValueError(f"Missing summary sections in benchmark JSON schema {SCHEMA_VERSION}")
    if set(scopes_summary) != set(SCOPES) or set(counters_summary) != set(COUNTERS):
        raise ValueError("Missing or unknown benchmark metrics in summary")

    metrics = {}
    for name in SCOPES:
        entry = scopes_summary[name]
        expected_samples = data["render_samples"] if name == "render" else data["measured_steps"]
        if entry.get("samples") != expected_samples:
            raise ValueError(f"Sample count mismatch for ('scope', {name!r})")
        for field in ("avg", "median", "p95", "p99", "min", "max"):
            metrics[f"scope.{name}.{field}"] = _number(entry[f"{field}_ms"], f"scope.{name}.{field}")
    for name in COUNTERS:
        entry = counters_summary[name]
        if entry.get("samples") != data["measured_steps"]:
            raise ValueError(f"Sample count mismatch for ('counter', {name!r})")
        for field in ("avg", "min", "max"):
            metrics[f"counter.{name}.{field}"] = _number(entry[field], f"counter.{name}.{field}")

    samples_ns = data.get("samples_ns")
    render_samples_ns = data.get("render_samples_ns")
    scopes_ns = data.get("scopes_ns")
    raw_counters = data.get("counters")
    step_count = data["measured_steps"]
    render_count = data["render_samples"]
    validate_samples(samples_ns, step_count)
    validate_samples(render_samples_ns, render_count, "render_samples_ns", minimum=0)
    phases = set(SCOPES) - {"complete_step", "render"}
    if not isinstance(scopes_ns, dict) or set(scopes_ns) != phases:
        raise ValueError("Unexpected raw scope arrays")
    if not isinstance(raw_counters, dict) or set(raw_counters) != set(COUNTERS):
        raise ValueError("Unexpected raw counter arrays")
    totals = {"complete_step": sum(samples_ns), "render": sum(render_samples_ns)}
    for name, values in scopes_ns.items():
        validate_samples(values, step_count, f"scopes_ns.{name}", minimum=0)
        totals[name] = sum(values)
    for name, values in raw_counters.items():
        validate_samples(values, step_count, f"counters.{name}", minimum=0)

    for i in range(step_count):
        if object_count is not None and raw_counters["object_count"][i] != object_count:
            raise ValueError(f"Unexpected population in {path}")
        pre = raw_counters["pre_solve_geometry_pairs"][i]
        correction = raw_counters["kinematic_correction_geometry_pairs"][i]
        post = raw_counters["post_solve_geometry_pairs"][i]
        pending = raw_counters["pending_narrow_phase_pair_count"][i]
        np_passes = raw_counters["narrow_phase_pass_count"][i]
        bp_passes = raw_counters["broad_phase_pass_count"][i]
        if (pending != pre + correction + post
                or np_passes != (pre > 0) + (correction > 0) + (post > 0)
                or bp_passes not in (0, 1, 2, 3)):
            raise ValueError("Inconsistent collision pass counters")

    for name in SCOPES:
        count = render_count if name == "render" else step_count
        average = totals[name] / count / 1e6 if count else 0
        if not math.isclose(average, metrics[f"scope.{name}.avg"], rel_tol=1e-6, abs_tol=1e-9):
            raise ValueError(f"Summary/raw average mismatch for {name}")
    metrics["phase_timings"] = data["build"]["phase_timings"]
    if not metrics["phase_timings"] and any(totals[s] for s in phases):
        raise ValueError("Unexpected physics timings in a standard capture")

    step_ns = samples_ns if collect_steps else []
    manifest = {k: v for k, v in data.items() if k not in ("summary", "samples_ns", "render_samples_ns", "scopes_ns", "counters")}
    return BenchmarkRun(manifest, metrics, step_ns)
