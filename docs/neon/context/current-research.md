# Current research

[P4b-4e–4f](../../physics/README.md#p4b-4e-audit-review-and-local-integration) passed performance validation, pooled replacement regression testing, and both independent [storage](../tasks/p4b-4e-storage-audit.md) and [retirement](../tasks/p4b-4e-retirement-audit.md) audits, and is published in `fcfabb3b`. Follow your own brief and the user's launch message when a new task is issued.

## Scene loading

A is the original loader. C is the earlier grouped prototype. G is the simplified P4b-3g loader with scoped owning vectors for GameObject, Rigidbody, BoxCollider and CircleCollider. It preserves the original reserve and consumes allocations in traversal order. Only scene loading uses grouping. Commit `9f2d677e` includes G and the corrected tests.

Local A/G complete-step comparisons after one fresh load, default allocator, six workers. Percentages are median block changes. Each row excludes scene loading.

| Experiment | Scene | Mean | p95 |
|---|---|---:|---:|
| P4b-3h | Many pyramids, 22,000 dynamic bodies and 20 floors | −9.46% | −9.22% |
| P4b-3j | Clusters, 16,384 bodies | −16.65% | −10.56% |
| P4b-3j | Lanes, 16,384 bodies | −10.79% | −7.50% |

Recorded state checks passed. The precise hardware cause remains open. P4b-3l accepted G locally. The six integrated files match the prerequisites and all 37 local Debug tests passed. P4b-3k on 16,384 clustered bodies found −6.10 ms on the initial load, −1.53 ms on the first replacement (split 4/8) and +4.63 ms on the second replacement. The three-call total was essentially flat at the block median. Cumulative peak RSS increased by 172–680 KiB. Post-reload simulation speed remains unmeasured.

The revised P4b-3i tests caught all four original mutations. Astra fixed one further diagnostic false positive by using a neutral filename.

## Procedural creation

At 65,536 bodies the typed mode reduced median block mean step times by 32.36% for clusters and 8.37% for lanes versus heap mode in the same prototype. In a separate paired comparison against stock the same candidate improved clusters by 31.15%, lanes by 9.12%, churn by 12.22% and many pyramids by 17.58%. The contact-heavy result varied from 11.00% to 25.52% across four blocks. Recheck any revised design on local hardware. Keep the release-when-empty policy for now. One survivor can pin a large allocation. Empty-block reclamation helps only if whole blocks are empty.

The [combined P4b-4e candidate](../../physics/README.md#p4b-4e-results) reduced median block mean step time against stock by 35.06% in clusters, 10.39% in lanes, 12.00% in churn and 14.66% in many pyramids. All 16 blocks favored it on both mean and p95. The previous prototype was measured separately. The [P4b-4f regression](../../physics/README.md#p4b-4f-results) caught premature destruction after a pooled attachment callback threw. Both audits returned Go, and P4b-4e + P4b-4f passed 38/38 Debug tests.

The accepted implementation detaches all seven component slots before C++ component destruction on whole-object teardown while preserving component lookup during `onDestroy()`, empties script behavior lists before deleting behaviors, and blocks runtime structural mutation through reclamation. Cross-object hierarchy inspection during bulk teardown destructors and mutating dying staged objects inside C++ destructors are explicitly unsupported. The idle-only batch prototype passed the previous grid regression; park it because it adds a second construction path for a single benchmark caller.

## Post-P4b-4e experiments

The [diagnostic profile](../../physics/README.md#post-p4b-4e-profile) found geometry preparation and publication at 35.45% of ordinary lane time and 21.50% of ordinary cluster time. The [P5a-S timing comparison](../../physics/README.md#p5a-s-results) on `3ee3b126` (with P5b-1 in both arms) reduced median block mean step time by **5.62%** in lanes (4/4 blocks, 8/8 pairs; −7.12% ordinary, −2.89% refresh) and **2.45%** in clusters (4/4 blocks; −4.27% ordinary, +0.46% refresh), with churn at −1.04% and `many_pyramids` flat (+0.47%). P5a-S is published in `fe2e7cf7` (14/14 Debug tests passed).

The [P5b-1 trial](../../physics/README.md#p5b-1-results) is published in `3ee3b126` with the corrected test. Skipping adjacency reads with zero candidates reduced median block mean step times by 6.13% in lanes and 7.54% in churn. Clusters retained candidates and showed no consistent gain.

The [P5c-2 parallel isolated-body sleep](../../physics/README.md#p5c-2-results) (**−5.60%** lanes, **−3.77%** churn, **−4.29%** median clusters / **−5.07%** clean B0–B2) and [P5b-2 pair-queue diagnostics](../../physics/README.md#p5b-2-review) are published in `75a226f3`. The [post-P5c-2 diagnostic profile](../../physics/README.md#post-p5c-2-diagnostic-profile) confirmed that **80–83% of `pair_queue_ns` is parallel collection** (`1.100 ms` vs. `0.221 ms` publish in 65k clusters; `0.655 ms` vs. `0.160 ms` in 22k `many_pyramids`) and `sleep_ns` fell ~45% (`0.51 → 0.28 ms`).

[P4b-5 pooled template instantiation](../../physics/README.md#p4b-5-review) is published in `ac551141` (zero API/ABI change, Debug CTest + local ASan/UBSan/LSan passed).

[P5d-MC-fix2 pooled `MediumCell`](../../physics/README.md#p5d-mc-results) is published in `e4fbb21f` (**−16.30% mean / −30.58% p95 (−4.77 ms)** on 65k clusters, **−0.68%** on 65k lanes, 4/4 blocks each). [P5d-RA (`reduce_apply_ns` Tier A)](../../physics/README.md#p5d-ra-results) is published in `b03c9b82` (**−3.20% / −361 µs** cluster refresh, **−3.34%** median p95). [P5d-SG (`ShardedCellMap<K=32>`)](../../physics/README.md#p5d-sg-results) delivered a clean 12/12-block, 24/24-pair sweep (**−10.75% (`3.947 ms`) / −24.44% refresh / −26.62% p95** lanes; **−2.60% (`5.405 ms`) / −8.27% refresh / −8.39% p95** clusters; **−9.03% (`5.344 ms` → `5.168 ms` with fixes) / −9.95% p95** churn) and is integrated in the working tree with all four pre-merge audit fixes + ASan/UBSan verification (6/6 byte parity).

[P6-BP1 rev2 (shadow-copied proxy & candidate SoA)](../../physics/README.md#p6-bp1-results) is **rejected** after local timing: unconditional `1.06 MiB` dual-write/flag-clear traffic in `publishGeometryRange()` plus churn proxy scatter regressed lanes **+5.79% (+225 µs, 0/4 blocks)** and churn **+7.81% (+398 µs, 0/4 blocks, 0/8 pairs)** while only netting −1.93% (4/8 pairs) on clusters — empirically validating the [P6-MG2 perspectives decision](../../physics/README.md#p6-mg2-strategic-perspectives-decision) that SoA must be single-source-of-truth (`P6-CleanSoA` Option C), never shadow-copied.

[P10 solver sub-phase profile](../../physics/README.md#p10-local-solver-profile) is published in `a398bcfd` (byte-identical `PHASE_TIMINGS=OFF` solver `.o` files, 97 `grid_diagnostics` keys) and captured our local `many_pyramids` (22k bodies, 120 Hz, 6 workers) solver attribution (`11.848 ms` complete step, `9.540 ms` `resolve_collisions`, `0.02%` residual): **`solver_map_ns = 5.703 ms` (`59.78%` of solver / `48.14%` of entire step!)**, **`solver_prepare_ns = 1.929 ms` (`20.22%`)**, and **`solver_writeback_ns = 0.404 ms` (`4.23%`)**, while all 4 substeps of AVX2 constraint iterations total only `1.463 ms`.

[P6-MG1 rev2](../../physics/README.md#p6-mg1-results) is published in `7d383741` (11/11 byte parity, Debug/Release/ASan/UBSan, independently verified by Astra): lanes **−13.98% (`3.713 ms`; ordinary avg `2.948 ms` −18.38%, 8/8 pairs)**, clusters **−11.69% (`4.922 ms`, 8/8 pairs)**, churn **−14.50% (`4.771 ms`, 8/8 pairs)**. [p5d-dense-benchmark](../../physics/README.md#p5d-dense-bench-review) (`broad_phase_dense`: `cellSize = 171.0`, **95.93%** dirty `Dense` cells / **98.18%** ops in `33+` cells, `active_contacts == 0`, Box2D v3.2.0 verified) is published in `49412525`, and diagnostic profiling showed **`reduce_ns = 12.892 ms` (`55.7%` of `broad_phase_dense` refresh)**. [P5d-1DSAP](../../physics/README.md#p5d-1dsap-results) (deleting `intervalListY` and `AxisRole`) is **rejected** after genuine identity-verified timing (`build/physics-reports/P5d-1DSAP-v2/`): `broad_phase_dense` regressed **+5.57% mean / +9.64% refresh (+2.294 ms) / +8.40% p95** (`0/4` blocks, `0/8` pairs) because Y-repair `forEachOverlappingInterval` checkpoint walks + `erase()` hash probes over vertically aligned neighbors beat out O(1) contiguous Y-axis swaps; keep two-axis `AABB` for `Dense` (33+) cells.

Active Web Neon builds (2/2 cap): [p5d-sg-unwind-fix.md](../tasks/p5d-sg-unwind-fix.md) (Build #1, closing Astra's P0/P1 grid+movement unwind & `P6-MG1` follow-up gaps) and [p10-1-parallel-solver-map-prep-rev2.md](../tasks/p10-1-parallel-solver-map-prep-rev2.md) (Build #2, fixing v1's 4× `solver_prepare_ns` scratch copy + ~9.8 MiB serial zero-init via `DefaultInitAllocator` + single-barrier direct placement). Next wave: `P10-2a` diagnostic split → `P10-2`/`P10-3`/`P10-4`, plus `P5d-Reduce-P` (witness-parallel delta reduction targeting `12.89 ms` on `broad_phase_dense` refresh and `2.39 ms` on `broad_phase_clusters` refresh).
