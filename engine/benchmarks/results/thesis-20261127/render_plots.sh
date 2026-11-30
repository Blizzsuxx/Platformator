#!/usr/bin/env bash
set -euo pipefail

THESIS="engine/benchmarks/results/thesis-20261127"
CROSS="engine/benchmarks/results/cross-engine-20261127"
PYTHON="${PYTHON:-python3}"
PLOTS="${1:-build/thesis-20261127-plots}"

# The historical rendering and cross-engine reports use their original readers.
LEGACY_SCRIPTS="$(mktemp -d)"
trap 'rm -rf -- "$LEGACY_SCRIPTS"' EXIT
for script in plot_scaling.py plot_cross_engine.py sweep_scaling.py; do
  git show "8513a389:engine/benchmarks/$script" > "$LEGACY_SCRIPTS/$script"
done

mkdir -p "$PLOTS/scaling/en" "$PLOTS/scaling/sr" "$PLOTS/cross-engine/en" "$PLOTS/cross-engine/sr"

for lang in en sr; do
  "$PYTHON" engine/benchmarks/plot_scaling.py \
    --input "$THESIS/broad_phase_w6.csv" --compare "$THESIS/broad_phase_w1.csv" \
    --two-panel --thesis-style --dpi 300 --lang "$lang" \
    --fit-slope --budget-lines --hide-zero-series --merge-deferred-grid --include-cleanup \
    --references "N,NlogN,N2" --x-tick-step 500 \
    --output "$PLOTS/scaling/$lang/01_broad_phase.png"

  "$PYTHON" engine/benchmarks/plot_scaling.py \
    --input "$THESIS/broad_phase_stress_w6.csv" --compare "$THESIS/broad_phase_stress_w1.csv" \
    --two-panel --thesis-style --dpi 300 --lang "$lang" \
    --fit-slope --budget-lines --hide-zero-series --merge-deferred-grid --include-cleanup \
    --references "N,NlogN,N2" --x-tick-step 50 \
    --output "$PLOTS/scaling/$lang/02_broad_phase_stress.png"

  "$PYTHON" engine/benchmarks/plot_scaling.py \
    --input "$THESIS/narrow_phase_w6.csv" --compare "$THESIS/narrow_phase_w1.csv" \
    --two-panel --thesis-style --dpi 300 --lang "$lang" \
    --fit-slope --budget-lines --hide-zero-series --merge-deferred-grid --include-cleanup \
    --references "N,NlogN,N2" --x-tick-step 25 \
    --output "$PLOTS/scaling/$lang/03_narrow_phase.png"

  "$PYTHON" engine/benchmarks/plot_scaling.py \
    --input "$THESIS/rigid_body_container_w6.csv" --compare "$THESIS/rigid_body_container_w1.csv" \
    --two-panel --thesis-style --dpi 300 --lang "$lang" \
    --fit-slope --budget-lines --hide-zero-series --merge-deferred-grid --include-cleanup \
    --references "N,NlogN,N2" --x-tick-step 250 \
    --output "$PLOTS/scaling/$lang/04_rigid_body_container.png"

  "$PYTHON" engine/benchmarks/plot_scaling.py \
    --input "$THESIS/add_and_remove_w6.csv" --compare "$THESIS/add_and_remove_w1.csv" \
    --two-panel --thesis-style --dpi 300 --lang "$lang" \
    --fit-slope --budget-lines --hide-zero-series --merge-deferred-grid --include-cleanup \
    --references "N,NlogN" --x-tick-step 100 \
    --output "$PLOTS/scaling/$lang/05_add_and_remove.png"

  "$PYTHON" engine/benchmarks/plot_scaling.py \
    --input "$THESIS/moving_add_and_remove_w6.csv" --compare "$THESIS/moving_add_and_remove_w1.csv" \
    --two-panel --thesis-style --dpi 300 --lang "$lang" \
    --fit-slope --budget-lines --hide-zero-series --merge-deferred-grid --include-cleanup \
    --references "1,N,NlogN" --x-tick-step 100 \
    --output "$PLOTS/scaling/$lang/06_moving_add_and_remove.png"

  "$PYTHON" engine/benchmarks/plot_scaling.py \
    --input "$THESIS/ideal_world_w6.csv" --compare "$THESIS/ideal_world_w1.csv" \
    --two-panel --thesis-style --dpi 300 --lang "$lang" \
    --fit-slope --budget-lines --hide-zero-series --merge-deferred-grid --include-cleanup \
    --references "N,NlogN,N2" --x-tick-step 2500 \
    --output "$PLOTS/scaling/$lang/07_ideal_world.png"

  "$PYTHON" "$LEGACY_SCRIPTS/plot_scaling.py" \
    --render-report engine/benchmarks/results/thesis-20261121/render-culling/report.json \
    --thesis-style --dpi 300 --lang "$lang" \
    --output "$PLOTS/scaling/$lang/08_render_culling.png"
done

"$PYTHON" "$LEGACY_SCRIPTS/plot_cross_engine.py" \
  --input "$CROSS/cross_engine_comparison.json" \
  --output-dir "$PLOTS/cross-engine"
