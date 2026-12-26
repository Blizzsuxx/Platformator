# Physics experiment handoff

## Current assignment

Follow the [agent workflow](../../AGENTS.md#optimization-workflow) and [handoff instructions](../../AGENTS.md#google-drive-handoff). **Operational limit:** keep at most **2 concurrent build/compile Web Neon tasks** running at once (read-only design audits do not count against the compile limit). The published baseline on `branch-for-testing-new-approach` is `ac551141`. It includes [P4b-4e–4f](README.md#p4b-4e-audit-review-and-local-integration), [P5b-1](README.md#p5b-1-results), [P5a-S](README.md#p5a-s-results), [P5c-2](README.md#p5c-2-results), [P5b-2](README.md#post-p5c-2-diagnostic-profile), and [P4b-5](README.md#p4b-5-review). Check Git status before resuming.

- **Milestone status — Stopping Point A COMPLETE (`P10-1-det` committed in `b2e8b6c8`); Stopping Point B underway.**
  - `cmake-fast-test-builds` (`a2146b22`), `p5d-sg-unwind-fix-rev2` + tracked `4.2 MB` Debian 12 prebuilt deps tarball (`61ea4759`), `P10-1-rev2` (`26a85674`), and `P10-1-det` (`b2e8b6c8`: global-rank `wideLimit[2]` scalar-tail identity, **0/384 differing steps across all 16 counter series** + exact `boundaries` & `physical_invariants` parity vs. pre-P10-1 Arm A, bit-exact `0.0f` 1-vs-6 on `P10ParallelSolverScalarTailIdentity`, `prepareDirect().clear()`, `std::isfinite` / `cpuSupportsAVX2()`, `TBB_DIR` prefix check) are all published.
  - Clean `post-SPA-profile` (`build/physics-reports/post-SPA-profile/report.md`, `10/10` JSONs `phase_timings: true, work_probes: false`) + Astra's Stopping Point B specs established the prioritized Stopping Point B plan:
    1. **`P5d-Reduce-P`** (`15.40 ms` Dense refresh, `2.51 ms` Clusters refresh) — **Astra review gates:** use `PhysicsManager::hasParallelPhysicsWorkers()`, shared adjusted `boundary[]` array (`[boundary[i], boundary[i+1])`), preserve `CandidatePairsWitnessChanged` via per-chunk counters, NC3 injected failure before serial drain, and **ablate parallel-sort-only vs. parallel-sort + surviving-pair updates** (Clusters = `91.8%` surviving updates vs. Dense = `8.0%` surviving / `55,943` lifecycle ops/refresh).
    2. **`P10-2a` → conditional `P10-2`** (`2.33 ms` Pyramids map + prepare) — **Astra review gates:** separate `cachedRbA/B` hits vs. attachment fallback / validation / orientation, attribute serial fused map cleanly, report fused-vs-split perturbation, chunk imbalance, and serial prefix planning vs. parallel packing before deciding Go/Skip on `P10-2` dense contact descriptors.
    3. **`P5b-3` pair queue** (`1.67 ms` Dense ordinary, `0.96 ms` Clusters ordinary, `0.84 ms` Pyramids): **`P5b-3a`** (`class alignas(32) ColliderPair`, 0 B growth, first 32 B single cache line — verify `solver_map_ns` on `many_pyramids`) → **`P5b-3b`** (peer-cached `AdjacentPair`, +16 B/pair, rejects later dirty endpoint before pair dereference) → **`P5b-3c`** (`alignas(64) PairQueueChunk` + optional `DefaultInitVector` publication). Acceptance targets: ≥15% Dense collect, ≥10% Cluster/Pyramids collect, ≤1% dynamic/churn drift.
    4. **`P6-MG1.5` → conditional `P6-CleanSoA`** (`2.64 ms` / 89.3% Lanes ordinary, `2.37 ms` / 56.3% Clusters ordinary): surgical fused speculative translation preparation inside `commitMovedBodies()` (`tryPrepareTranslationInsideFat() noexcept`, 8 KiB word-disjoint bitset, scoped transient descriptor, partial-chunk reuse for churn, global validation barrier intact; ≥5% ordinary-lane Go gate) before committing to full authoritative Option C `CleanSoA` (`TransformStore`/`BodyStore`/`ColliderStore`).
    5. **`narrow_phase` (deferred behind #1–#4, re-measure after `P5b-3a`):** Astra audit confirmed serial transitions are tiny (`0.038%` pyramids, `0%` clusters); keep `P11-0` (diagnostic split), `P11-1` (2-stage pair/collider prefetch), and `P11-2` (exact circle queue rejection, ~0.57–0.73 ms cluster upside subject to queue contract) parked after `P5b-3a`.
    6. **End-of-wave cleanup:** `stopping-point-a-cleanup-audit` (`neon_gdrive/from_gemini/stopping-point-a-cleanup-audit/report.md`, Passes 1–3: dead `ShardedCellMap` methods, `MovePublishContext`, `grid.cpp` 8-way dispatch/reclaim/cached-range helpers, `gridcell.cpp` overflow/Dense helpers, `physicssolver_colored.cpp` batch/bucket helpers).
- **Active execution board:**
  - **Stopping Point B progress:**
    - **`P5b-3a` (`alignas(32) ColliderPair`, 0 B growth):** **ACCEPTED & PUBLISHED** in `905a6063` (`broad_phase_clusters` −4.19% / −5.30% ordinary 4/4 blocks, `narrow_phase` −29.00%, `broad_phase_dense` collect −8.20%, `many_pyramids` −0.02% flat).
    - **`P5b-3b` (peer-cached `AdjacentPair`, +16 B/pair):** **REJECTED** (`build/physics-reports/P5b-3b/`: regressed `many_pyramids` +2.65% 0/4 blocks and `broad_phase_dense` +0.40% / collect +2.31%).
    - **`P5b-3c1` (`alignas(64) PairQueueChunk`):** **REJECTED** (`build/physics-reports/P5b-3c1/`: despite −10.3% diagnostic `pair_queue_ns` on pyramids, regressed timer-off `many_pyramids` +2.31% 1/8 pairs / p95 +4.84% and `broad_phase_dense` +1.48%; reusable `766e9b39` baseline runners retained at `build/bench-head-{off,on}`).
    - **`P5d-Reduce-P`:** **ACCEPTED & PUBLISHED** in `766e9b39` (`build/physics-reports/P5d-Reduce-P/`: **`broad_phase_clusters` `4.556 → 3.953 ms` −13.24% / p95 −23.50% / refresh −23.22% / `reduce_ns` −64.53%**, 4/4 blocks 8/8 pairs; **`broad_phase_dense` `7.515 → 7.175 ms` −4.52% / refresh −7.35% / `reduce_sort_ns` −75.35%**, 4/4 blocks 8/8 pairs; `broad_phase_churn` −1.71%; `0/384` exact parity on all 4 workloads; 5/5 byte parity, Debug 14/14, ASan/UBSan, TSan 0 warnings, Release OFF/ON 3/3).
    - **`P10-2a` bare-metal 6-core attribution:** **GO FOR `P10-2`** (`build/physics-reports/P10-2a/`: `solver_map_extract_ns` = **90.15%** of `solver_map_ns`; `validate & orient` `75.73%` + `slot` `11.55%` = **87.28%** across `105,187` visits / `22,000` bodies = **`4.78×`**!). Brief written at [p10-2-dense-descriptors.md](../neon/tasks/p10-2-dense-descriptors.md).
  - **Web Neon build cap (2/2 once `p10-2-dense-descriptors` launches after push):**
    1. *(Build #1, underway)* [p6-mg15-fused-translation-prepare.md](../neon/tasks/p6-mg15-fused-translation-prepare.md) — fused speculative translation preparation.
    2. *(Build #2, ready after push)* [p10-2-dense-descriptors.md](../neon/tasks/p10-2-dense-descriptors.md) — Astra's `P10-2` dense solver contact descriptors & unique-endpoint snapshots.

[P4b-4e–4f](README.md#p4b-4e-audit-review-and-local-integration) is **accepted and published in `fcfabb3b`**. Preserve the P4b-4c, P4b-4d, P4b-4e and P4b-4f runners, captures, sources, audit artifacts and original verification patch.

- **Local integration record (P4b-4e–4f).** Applied `docs/neon/inputs/p4b-4e.patch` (SHA-256 `9a0f97318254915cee7c4b1f967964bc841f163ece905af24edc74db91fcb14b`) and `build/physics-handoffs/P4b-4f/verification.patch` (SHA-256 `60a1240172f249b2b06f2d63704036618d6e689730e798f3d1bd15407db4f86d`) unchanged on top of `9f2d677e`. All eight production files match both `build/physics-p4b-4e-src/` and the timed `build/physics-p4b-4e-release-src/` and all four test files match `build/physics-p4b-4f-review/` byte for byte. Full Debug CTest in `build/physics-test` passed **38/38** (`100%`), including `platformator_procedural_storage_design_test`, `platformator_destruction_contract_test` and `platformator_package_smoke`. ABI consumers require a matching rebuild (`BaseObject` adds `StorageOrigin` in padding; `GameObject` adds private pooled helpers; `GameManager` grows to 1,608 bytes).
- **Audits complete.** Both independent Neon audits ([typed storage](../neon/tasks/p4b-4e-storage-audit.md) and [retirement](../neon/tasks/p4b-4e-retirement-audit.md)) returned Go and were independently verified locally. Intentional C++ destructor behavior and unsupported edge cases (bulk-teardown hierarchy pointers, dying staged self-mutation) are recorded in [README.md](README.md#p4b-4e-audit-review-and-local-integration).
- **[P5b-1](#p5b--pair-queue) integrated.** Both files at `3ee3b126` match the approved scratch sources byte for byte. The integrated Debug log shows 13/13 physics tests passing with one and six workers in the grid oracle. Preserve both P5b-1 runners. Defer parallel clearing.

**P4b-3l integration record.** At review the local changes against `1218d518` matched the six files prepared in `build/physics-p4b-3i-rev2-review/preflight/`. The corrected test patch (SHA-256 `82c1343ca1f773950492b00189586ecb00df2fd19491247fcb9a3a498508af89`) differs from Neon's revision 2 only by a neutral malformed-scene filename and Git blob ID. See the [test review](README.md#p4b-3i-results) for the mutation evidence.

**P4b-3g local handoff.** Use `build/physics-handoffs/P4b-3g/p4b3b_option3_variant_c_simplified.patch` against `903ec717` (SHA-256 `f2f548c6fe37dc5b4204a6f34d902cb59052f2ca8a11f76a3cc5826e0dba415d`). The incremental patch starts from C. Both produced the same four files under `build/physics-p4b-3g-review/`. The scratch verification script rebuilt scenebuilder, scenecomponentio, template, gamemanagerscene and assetstore in Release. Only scenebuilder.cpp.o, scenecomponentio.cpp.o and the archive index differ from A. The event logger was linked separately into the correctness executables. Preserve this directory and the original C sources and measurements.

**P4b-2 reviewed.** [Procedural timing](README.md#p4b-2c-results) and [allocator controls](README.md#p4b-2e-results) favor jemalloc in clusters and many pyramids with tradeoffs in lanes and churn. Keep the default. [Callback reproduction](README.md#p4b-2f-results) rules out changing registry order as a transparent optimization. The actual loader stages allocations before grid publication. Compare loaded scenes against loaded scenes. P4b-3c measures the whole allocator change. P4b-3e isolates the original C loader change.

**P4b-3b local handoff.** Downloads live under `build/physics-handoffs/P4b-3b/`. Use `p4b3b_option3_variant_c.patch` (header and source Git blobs `4b975d03` and `e427cba2`). It matches the timed C sources. The two downloaded event logger patches are identical. Only `p4b3b_pm_event_log.local.patch` has the corrected paths and includes. Keep it out of timed builds. Local scratch checks are under `build/physics-p4b-3b-review/local/` and `verify-c/`. The patch changes the size of SceneBuildContext and the SubtreeBuilder virtual functions. Rebuild dependent translation units together. Preserve C1a and the P4b-3e archives.

**P4b-3b implementation constraints.** Count eligible records without changing malformed-input behavior. Preconstruct independent objects by type, then consume them in the existing build order. Within the friend `SceneBuildContext` use `GameObject::Owned(new GameObject())` and the [existing deleter](../../engine/include/platformator/gameobject.h) for owners. Both construction and destruction are private. Typed unique pointers work for the supported components. Keep unused objects under RAII, preserve cleanup after ownership transfer and leave the fallback camera path intact. No slab, custom allocator, public API or new global state.

Test against the original with identical scene histories. Compare file IDs, handle slots and generations, registration, raw events, passive callbacks and mutating outcomes on the [mixed fixture](README.md#p4b-2f-results) across fresh load and two replacements. Include a nested scene, failed preparation after partial construction with the old scene still usable, the next successful load, references, fallback camera and template coverage. Repeat the corrected 120 Hz parity check and report per-type and union page counts, transient storage and any remaining ownership risks. Reject observable drift. A passing prototype still needs local timing before adoption.

**P4b-1 reviewed.** [Grouped creation](README.md#p4b-1-results) merits further study. D failed the Rigidbody-only gate. C beat A in every block but only beat B in five of eight cluster blocks. The original source was recovered and verified against the manifest. Hold production pools, mutation batching and the deferred [P5a-S design](#p5a-s--geometry-scratch-split). Do not repeat P4b-1.

**P5a-R closed.** The [independent control](README.md#p5a-r-results) was inconclusive. Commit `be85294a` retains the regression test and C1a production code. The earlier staging issue is resolved. All 13 Debug physics tests passed after restoration.

## Larger refactor direction

The original exploration plan follows for context. [P4b-4e](README.md#p4b-4e-audit-review-and-local-integration) settled the procedural creation path. Template cloning remains separate.

The user is open to a larger refactor and breaking changes. The next architectural question is how to preserve locality when objects are created individually, cloned from templates or frequently destroyed and replaced. G only groups allocations during scene loading. Use it as a measured reference.

P4b-4a tests stable storage per concrete type for ordinary individual creation. P4b-4b tests explicit batches where callers know their population, separating grouped allocations from deferred registration. Both use the same engine as `9f2d677e`. Prioritize typed storage because it reaches ordinary creation without changing when objects become visible. Keep batch construction as a narrower option for callers with a known population. Account for raw component attachment, external subclasses, template ownership, failed construction, queued retirement and callback identity. Keep allocation order independent of registry assignment and publication order. The [Rigidbody-only trial](README.md#conditional-rigidbody-pool-design) left a deallocation hazard and missed the timing gate. Compare the final ownership design with the measured prototype on per-type and union placement, memory overhead, lifecycle safety, API complexity and churn.

## P4L-C1a implementation

Completed at `3476e433`. The following is the historical implementation plan. See [C1a validation](testing.md#p4l-c1a-validation) for the original experiment.

1. Inspect the staged and unstaged changes. Remove only the R1a field and constructor initializer reorder in `engine/include/platformator/rigidbody.h` and `engine/src/physics/rigidbody.cpp`. The trial files have SHA-256 prefixes `c3defa63342fd1ec` and `d32482841442aab5`. The intended originals at `257929d6` have prefixes `e458f8540ac57126` and `6b9cb62d42526092`. Preserve unrelated edits, documentation, all prior builds and reports. Verify the baseline before starting C1a.
2. In [Collider](../../engine/include/platformator/collider.h), give BoxCollider and CircleCollider access to one private constructor taking `GameObject*` and `ColliderType`. Pass `ComponentType::COLLIDER` to Component internally. Remove the unused constructor overload. Retain each concrete class's detached default constructor and make `colliderType` const in place. Concrete subclasses must still work. Preserve serialized IDs, virtual destruction, cloning and the virtual `computeTightExtent()` entry point.
3. Remove the two pure virtual shape methods. Make the concrete prepare and publish methods private nonvirtual helpers visible for inlining, with Collider as a friend. Use the validated `const GameObject&` during preparation. Reuse the box preparation math in `computeTightExtent()` after its detached check. Share the circle's scaled-radius calculation with `getRadius()`, preserving the detached result. Keep arithmetic order, shape storage and all published geometry unchanged.
4. In [collider.cpp](../../engine/src/physics/collider.cpp), branch on the immutable tag at the two former call sites. Use a const downcast for preparation and a mutable one for publication. Assert the second tag in Debug. Keep the same scratch slot and active union member across the validation barrier. No field reorder, grid range change, membership work, padding change, new public API, forced inlining or hot-loop RTTI.
5. Record the API and ABI break in the handoff. Direct third-party Collider implementations can no longer construct the base. BoxCollider and CircleCollider subclasses remain supported. Consumers require a matching rebuild. Report the six production files, tests, assembly, measurements and limitations. Stop for review without accepting, reverting C1a, committing or pushing.

## Shared rules

- Check `git status --short --branch` and `git rev-parse HEAD`. The research baseline is `a7ded760` on `branch-for-testing-new-approach`. Use the actual reviewed starting state for comparisons. Preserve other work.
- Follow the [experimental branch guidance](../../AGENTS.md) for SDK changes and error handling. Keep serialization, editor behavior, object identities, callback order, oneTBB and physics math stable unless the selected task explicitly explores a change. Keep changes local to the task.
- For an optimization, prepare the baseline **before editing**. Follow [testing.md](testing.md) for commands, correctness and capture limits. No performance run is needed for test-only or interface-only work. Stop after the assigned task and report.
- Use P0 and P3d for attribution and P1 for correctness. Compare each new change with its reviewed predecessor. See the [roadmap](README.md#roadmap) for decisions.
- Stop the benchmark on its first failure or budget breach, retain partial evidence and diagnose. No retries or expanded campaigns. A failed correctness check rules out a performance claim.

### Contracts to preserve

1. **Visibility.** Keep the immediate suffix and deferred prefix of `Grid::ColliderChangeQueue` distinct. Late edits, idle registration, cancellation, retirement and failed preparation must retain their visibility rules. Validate all projected ranges before publishing any geometry. Raycasts after a rejected batch must see the previous published geometry.
2. **Pairs.** A candidate exists while at least one cell witnesses inclusive fat-bound overlap with both directional collision masks satisfied. Tight bounds and existing contacts independently govern narrow-phase scheduling. Translation inside padded bounds can still start or end contact. Keep per-endpoint geometry tracking, queue order and pending exits.
3. **Concurrency.** Grid membership changes are staged before cell workers run. A worker owns its cell and local delta sink. Global erasure, adjacency updates and pair reduction stay outside worker loops. Never mutate shared counters, vectors or the recorder concurrently. Preserve deterministic reduction and the lifetime of retired colliders through the last witness removal.
4. **Queries and identity.** Keep stable cell addresses for `cachedCells`, stable component identities for callbacks, and current raycast filtering, deduplication and tie rules. Parent translation affects child world position. Local body velocity, scale and rotation retain their existing semantics.

## Earlier experiments

See the [decision table](README.md#roadmap) and [archived P0 through P5a-1 tasks](history.md). B1's [queue invariants](history.md#queue-invariants-established-during-review) still apply. P3g and P4a-2d are outside the active plan.

## Later geometry candidates

### P5a-R — Read the range only when emitting structural work

Closed without adoption. The following describes the experimental implementation.

**Implementation reviewed.** All 13 Debug physics tests passed with the new regression. Temporary compilation of both edited files using the preserved C1a Release commands confirmed that ordinary inside-envelope moves skip the 16-byte load at Collider offset 200, the store at scratch offset 72 and the publication reload. At 65,536 such moves this removes 2 MiB of scratch loads and stores. Preparation changed from 802 to 788 bytes and publication from 672 to 685 bytes in these objects. [Complete-step results](README.md#p5a-r-results) are available. Cache misses and memory bandwidth remain unmeasured.

1. In [preparation](../../engine/src/physics/collider.cpp), skip the copy from `gridCellRange` when inside valid registered fat bounds with no pending sync. Still set `replaceFatBounds = false`. Keep pending-sync projection and every potentially throwing projection before the batch publication barrier. Staged scene validation also uses this path.
2. In [publication](../../engine/src/physics/broadphase/grid.cpp), decide **after** publishing geometry whether `!registered || collider->isBroadPhaseSyncNeeded()`. Either condition requires the prepared range. Both imply geometry was prepared because [needsGeometryUpdate()](../../engine/include/platformator/collider.h) includes both conditions and publishing replacement bounds sets the sync flag. Otherwise emit only for a dirty filter, using the published range even when the same collider moved. An unused scratch range may belong to a different collider. Preserve order and diagnostic counts.
3. First isolate the skipped copy and delayed load. Leave the optional move of `PreparedGeometry::replaceFatBounds` from byte 88 to 56 for separate consideration. At a 92-byte stride across all 16 alignments relative to a 64-byte line, the ordinary fields touch an average of 2.375 then 1.875 lines per slot for **both** shapes. Adjacent slots share lines. The whole array still spans about 1.438 lines per slot.
4. Preserve the [slot reuse regression](#p5a-r-regression) already added to the grid test and verified in Debug. Retain the failed-batch raycast coverage.
5. Check the local optimized objects again on the chosen baseline and candidate. Compare timer-off complete steps on lanes and clusters with churn as a control. Use separate diagnostics for attribution. If timings are inconclusive, retain the simpler baseline unless there is an independent reason to change it.

#### P5a-R regression

Before the new regression, the [grid test](../../engine/tests/grid_pairs_test.cpp) passed locally even when an ordinary move skipped the range write and every geometry edit consumed scratch. A standalone Debug check passed on the baseline and proposed selection with worker limits 1 and 6. The three-body case runs serially under either limit. It caught all four incorrect selections below.

Use three stationary 10 × 10 dynamic trigger boxes in group 1. Start A at (50, 50), B at (450, 50) and W at (452, 56). Only B has mask 0. After initial registration confirm cell width 200 and no candidates. Use one callback per step.

1. Move only A to (1050, 50). Require cell (5, 0). Both variants deciding the range before publication failed here.
2. Move only B to (450.5, 50) and enable mask 1. Require unchanged fat bounds, cell (2, 0), one B–W witness and a hit on B from (430, 48). Using scratch for every geometry edit placed B in cell (5, 0) and lost the witness and ray hit.
3. Move B to (650, 50) and set mask 3. Require cell (3, 0), no B–W candidate and a hit on B from (630, 48). Always using the old range for filter edits left B in cell (2, 0). The pair still disappeared, so the range and ray assertions matter.

Use the dynamic oracle after each B edit. Both rays point right for 40 units with mask 1 and **includeTriggers=true**. The [default raycast](../../engine/include/platformator/runtime.h) missed both on the correct baseline. Keep pending-sync projection in this experiment. Normal completed flushes clear that flag, but removing the branch would impose an additional invariant on every caller.

### P5a-S — Geometry scratch split

**[Prototype brief](../neon/tasks/p5a-s.md) on the pooled baseline.** [P5a-R](README.md#p5a-r-results) left the scratch stride at 92 bytes. At 65,536 entries the array occupies 5.75 MiB. Counting both a write pass and a read pass gives 11.50 MiB of modeled line visits, with cache reuse and actual transfers unknown. Moving the flag to offset 56 at the same stride still leaves no gap wide enough to skip a full interior line in an ordinary chunk.

First compare a 60-byte ordinary record (center, existing shape, tight bounds, replacement flag) and a separate indexed 32-byte record (fat bounds and range) with the current code. The ordinary array would occupy 3.75 MiB. Full allocation still totals 5.75 MiB before capacity rounding. Only touch the second array for valid data. Preserve structural selection for pending sync inside the envelope and simultaneous filter edits. Retain the [stale-slot test](#p5a-r-regression), staged validation and every throwing projection before publication.

**First candidate.** Keep the two private records in [Collider](../../engine/include/platformator/collider.h). Use both as stack locals in `syncFromCache` and as parallel vectors in [FlushScratch](../../engine/src/physics/broadphase/grid.h). Grow both to cover the batch before dispatch and clear both on reset. Keep normal vector initialization. In particular, first growth initializes [GridCellRange](../../engine/include/platformator/gridtypes.h). Keep one replacement flag from preparation. Rechecking containment during publication would save only another 256 KiB of ordinary storage at 65,536 entries and repeat the decision for every mover.

| Condition | Preparation writes to structural slot | Publication and range source |
|---|---|---|
| New registration or replacement | Fat bounds and projected range | Publish fat bounds and use prepared range |
| Inside valid envelope, pending sync | Projected range only | Keep fat bounds and use prepared range |
| Ordinary movement with filter edit or filter alone, no pending sync | Nothing | Use current collider range |
| Ordinary movement alone, no pending sync | Nothing | No structural item |

In [Grid publication](../../engine/src/physics/broadphase/grid.cpp), sample registration before publishing, then evaluate `!registered || collider->isBroadPhaseSyncNeeded()` after publication. This selects the prepared range even when a filter edit coincides. Otherwise only a filter edit needs an item. Skip geometry publication for filter-only entries. Preserve order and diagnostic counts. Extend the stale-slot case beyond the 512-entry parallel threshold with disjoint seed ranges and check both one and six workers. Reuse [failed-batch raycast and recovery coverage](../../engine/tests/raycast_test.cpp) and [scene validation](../../engine/tests/scene_io_contract_test.cpp). Keep pending-sync projection even if a registered, valid envelope with pending sync cannot be forced through a normal completed flush. Avoid adding an API or mutating private flags to manufacture that state.

**P5a-S3 review.** A registered collider can transiently have valid fat bounds and pending sync between [publication](../../engine/src/physics/collider.cpp) and [structural application](../../engine/src/physics/broadphase/grid.cpp). No ordinary completed flush or rejected projection was found that carries this state into the next preparation. Staged validation uses unregistered colliders. Keep the pending-sync branch and avoid promising general retry safety after a partially applied allocation failure. The existing raycast preparation failure uses 512 fillers and three edits at six workers. The separate post-solve test has 600 movers.

The [returned test](README.md#p5a-s-review) extends the [serial regression](#p5a-r-regression) to 576 rows spaced 200 units apart, alternating boxes and radius-5 circles. It uses 1,728 triggers and 576 edits per callback. It seeds all A slots, then edits all B slots twice and checks ranges, unchanged fat envelopes on the first B edit, 576 single-witness pairs then zero, the oracle and trigger-inclusive rays across chunk boundaries.

**Interpretation.** For both shapes a 2,048-entry chunk spans 2,944–2,945 ordinary scratch lines at the existing stride versus 1,920–1,921 in the split, depending on alignment. Equal logical size on full refresh gives no timing guarantee. Comparing the split with `3ee3b126` measures the combined effect of P5a-R range selection and storage changes. Isolating the layout effect would require a matched range-selection-only build on the same baseline in the same session.

An alternative has 56 ordinary bytes and emits final structural work plus a sparse list of fat replacements in preparation. It changes chunk ownership, scratch reuse and the publication loop. Check filter-only slots, deterministic order, pending sync without replacement, failed preparation and retry before considering this design. Only then consider shrinking the ordinary record to 40 or 24 bytes by recomputing shape terms or tight bounds. Those variants also change floating-point work. A combined trial cannot attribute the effect to layout alone.

Treat the cloud estimates as hypotheses. A multiple-of-64 chunk length does not establish base alignment. The local [placement data](README.md#p4b-0-results) include collider bases at offset 48 modulo 64. There the 16-byte range at offset 200 straddles a line boundary, while width or radius at 216 lies entirely on the second line. The earlier ordinary improvement cannot be attributed solely to fewer instructions. Logical neighbors sharing vector headers also does not establish contention without measurements.

### Translation-only preparation

Consider using already published shape fields before adding caches. Shape edits must win when combined with movement and survive rejected batches. Check direct sync, hierarchy, centered and offset circles, registration and mixed scratch reuse.

## Experiments after profiling

Cached-sync staging, the Rigidbody field trial and the churn control are closed. Follow the [current assignment](#current-assignment).

### P5c — Sleep timer resets

[Accepted](README.md#p5c-results). Keep the isolated fast-body guard in [updateSleepingStates](../../engine/src/physics/physicssleep.cpp). Preserve [transition tests](../../engine/tests/physics_bookkeeping_test.cpp) for quiet thresholds, genuine resets, accumulation, sleeping and wake-up.

### P5c-2 — Parallel isolated-body sleep

**Local trial on `fe2e7cf7` (isolated scratch under `build/physics-p5c-2/`).** From the [movement/sleep design review](README.md#p6-movement-and-sleep-design-review):

1. **Production scope (3 internal files only, zero API/ABI change):**
   - [constants.h](../../engine/src/core/constants.h): add `constexpr size_t SLEEP_PARALLEL_THRESHOLD = 1024;`.
   - [physicssolvertypes.h](../../engine/src/physics/physicssolvertypes.h): add reusable `std::vector<std::vector<Rigidbody*>> sleepToSleepChunks;` to `PhysicsScratch` and clear it in `PhysicsScratch::clear()`.
   - [physicssleep.cpp](../../engine/src/physics/physicssleep.cpp): keep `benchmarkSleepingDisabled`, `PLATFORMATOR_WORK_ADD(sleepBodies, ...)`, empty check, and serial `activeIslandIds` evaluation unchanged. When `awakeDynamicBodies.size() >= SLEEP_PARALLEL_THRESHOLD && hasParallelPhysicsWorkers() && timeDelta >= 0.0`, evaluate isolated bodies (`body->islandId == ColliderPair::INVALID_ISLAND_ID`) in parallel using `balancedChunkCount(awakeDynamicBodies.size(), 256)` and `balancedChunkRange`, clearing `sleepToSleepChunks[chunk]` per chunk, preserving the P5c `else if (body->getSleepTimer() != 0.0)` guard, and appending chunks to `bodiesToSleep` after the join before the existing `handle.slot` sort. Keep the serial loop for small worlds, single-worker runs, or invalid (`!(timeDelta >= 0.0)`) direct calls.
2. **Correctness & negative controls:** Extend [physics_bookkeeping_test.cpp](../../engine/tests/physics_bookkeeping_test.cpp) with a `>= 1,280`-body mixed population (isolated staggered quiet bodies, fast zero-timer bodies, fast nonzero-timer bodies, contact-island pairs both quiet and moving-partner, wake/re-sleep cycle, and negative `timeDelta` throw control) asserting exact 1-worker vs. 6-worker parity on sleep flags, timers, and remaining `awakeDynamicBodies` order. Run all 13 Debug physics tests (`-L '^physics$'`), plus two disposable mutations (dropping the `islandId == INVALID_ISLAND_ID` guard; skipping `handle.slot` sort with reversed chunk merge) confirming the new test catches both.
3. **Timer-off Release comparison (`build/physics-reports/P5c-2/`):**
   - **Arm A**: Reuse preserved `build/physics-p5a-s/release-B/platformator_benchmark_runner` (`3973cf279ff804e272cfbef287a190f6aafa8e8f1bdcbda146c2b512055d42b3`) after verifying its hash and confirming its production files match `fe2e7cf7` byte for byte. Leave that build untouched.
   - **Arm B**: Build clean Release (`fe2e7cf7` + `p5c-2-impl.patch` only, phase timings and work probes OFF) and pass the 3 Release benchmark contract tests.
   - Run 4 rotated blocks of `ABBA, BAAB, BAAB, ABBA` across **lanes (`broad_phase_dynamic`)**, **clusters (`broad_phase_clusters`)**, and **churn (`broad_phase_churn`)** — 65,536 bodies, 120 Hz, 144 warmup + 384 measured steps, 6 workers on CPUs `0,2,4,6,8,10` (`performance`), 48 fresh sequential processes under one 600 s / 50 MiB budget. Validate all 16 counters and boundary states against `build/physics-reports/P4b-4e/<scenario>-b0-s1-E.json`.
   - Export separate `build/physics-p5c-2/p5c-2-impl.patch` and `build/physics-p5c-2/p5c-2-test.patch`. Stop for review before integration. No commits or pushes.

### P5b — Pair queue

**[P5b-1 reviewed](README.md#p5b-1-results).** The integration inputs against `fcfabb3b` or documentation-only successor `31d247aa` are `build/physics-p5b-1/p5b-1-impl.patch` (SHA-256 `6a01fd86d84107e98a850b190e5c3674140a31b866661ecc4c2770a982812649`) followed by `build/physics-p5b-1-review.LwGKae/verification.patch` (SHA-256 `6256b049ead7796c4e0998074fecbc78d595725115b32acef430a04f3fb804db`). The latter replaces the entire returned test patch. Both inputs passed strict application checks. All 13 Debug physics tests passed in scratch with the corrected grid test linked to the candidate library. The review directory includes the timing audit, stock and candidate oracle logs, trace and negative control. The original Release logs show three selected benchmark tests passed per arm.

**Historical P5b-1 trial.** Prepare a scratch variant of `fcfabb3b` under `build/`. In [queuePairsForNarrowPhase](../../engine/src/physics/broadphase/grid.cpp) retain the zero-operation return. When `candidateCollisions.empty()` **after** cell processing, serially call `ColliderChangeQueue::markConsumed` on each entry of `colliderChanges.immediate()`, retaining the registration assertion. Return to the existing `finishImmediate()` call. Leave the deferred prefix, pending exits, candidate paths, thresholds and scheduling intact. Limit production changes to `grid.cpp`. Do not combine this experiment with a parallel clear.

1. Check first insertion and final witness removal against the adjacency invariant. Run the [Debug physics tests](testing.md#correctness), including the grid oracle with one and six workers. Check repeated movement after an empty pass, creation and removal of the first and last pair, and isolated movers alongside one persistent pair. Use a fixture under `engine/tests/` if needed. Check Release benchmark contracts and inspect optimized code for the skipped adjacency call and retained stores.
2. Compare A (stock) with B (serial shortcut) using equivalent Release builds with timers and probes off. Use the [capture limits](testing.md#boundaries) once across lanes, churn and the cluster control in `build/physics-reports/P5b-1/`. Follow [P4L-1](testing.md#p4l-1-validation) settings for 65,536 bodies, 144 warmup and 384 measured steps, six workers and 120 Hz. Rotate scene order across four blocks of ABBA, BAAB, BAAB, ABBA per scene. Check all 16 counter series and boundary states against `P4b-4e/<scenario>-b0-s1-E.json`, including the churn history. Record exact build identities, commands and host conditions. Stop at the first failure or budget breach.
3. Return separate implementation and test patches if tests changed, a diff summary, commands, test outcomes, report paths, process means and nearest-rank p95, block changes, order sensitivity and uncertainties. Stop for review before integration. A separate parallel-clear trial would need to include dispatch and join costs.

**Later investigations.**
- A single unrelated candidate disables the shortcut. Include a mixed fixture with isolated movers and a persistent pair. Consider a per-collider adjacency bit only if such workloads demonstrate material unnecessary traversal. Audit insert, final removal, swap removal, retirement, reset and both clearAll paths. In Debug check equality with adjacency non-emptiness at stable boundaries. Avoid duplicating state without a measured benefit.
- Verify zero-to-nonzero and nonzero-to-zero transitions, pending exits, deferred edits, failed projection and callback changes. Preserve order and the earliest eligible endpoint rule. Never clear indices while pair workers can still read them.

### P8 — Check world sizing early

**P8b is deferred.** Keep the width fixed during play. If exposing manual control, prefer an optional `RuntimeOptions::gridCellSize` in world units, supplied before constructing the runtime. No live setter, automatic rebuilding or general mutation batching in this trial. Preserve [automatic selection](README.md#4-initial-grid-sizing-depends-on-how-the-world-is-built) when unset. The 13-unit floor belongs to the heuristic. Explicit values below it are meaningful for small worlds.

- Validate a finite positive override once at the options boundary. Keep the configured value for the runtime lifetime and the selected width for the current scene. Use the same selection rule for first procedural publication and [staged scene validation](../../engine/src/scene/scenebuilder.cpp). [Scene commit](../../engine/src/core/gamemanagerscene.cpp) installs the validated width after clearing the old grid. Avoid initializing twice or silently losing the override after a clear. Keep idle attachments queryable immediately.
- Test automatic and explicit modes, an idle first attachment, negative coordinates, multi-cell queries, first scene via constructor, reload, failed scene preparation preserving the live scene, clear and repopulation. Preserve existing projection errors. Extremely small widths can produce expensive cell spans even when the projected indices fit.
- Keep [Swarm Relay](../../examples/swarm_relay/README.md) tuning separate. The [P8a diagnostic](README.md#p8a-results) supports comparing 13 and 5 with the default in a future timer-off trial.

### Large-world profile

[Reviewed](README.md#p5-profile-65k-results). Historical protocol follows.

The [thesis rerun](README.md#thesis-rerun-at-1b92406b) shows a periodic cost at 65,536 bodies. The earlier sleep shares describe B1 at 16,384 bodies before P5c. Recheck the current costs before choosing P4b, additional sleep work or changes to the grid.

Use a Release diagnostic runner matching the reviewed baseline. Adapt the [focused capture](testing.md#focused-capture) for lanes and clusters at 65,536 bodies, six physical cores, 120 Hz, 48 warmup and 96 measured steps, three processes each. Use one fresh report directory under the shared limits. Verify the actual replacement schedule and compare per-step counters with the matching timer-off rerun where available. Report any partial refreshes separately. Identify direction reversals so their input edits can be distinguished from other refreshes.

Report phase means, process ranges and contributions to whole-step time weighted by step frequency. Separate movement, sleep, preparation, publication, grid structure, cell work, reduction and queueing where supported by existing timers. Avoid double counting nested phases. Use diagnostic times only for attribution. Pick one follow-up based on the largest actionable cost and include a less synchronized workload as a control for any proposed optimization. Preserve timer precision, contact and query visibility, and deterministic ordering.

Check the [offline work estimates](README.md#refresh-work-before-p5-profile-65k) against the lane diagnostics. Report reclamation separately and break reduction down into gathering, sorting and applying deltas. Compare raw and unique deltas with the candidate population. The occupancy bins describe final occupancy and group one through four together. They cannot identify pre-flush singletons. If staging dominates, separate changes to buffer layout from any sync shortcut. No implementation is assigned.

### P5d-1 — Cached cell syncs

[Reviewed](README.md#p5d-1-results). Original experiment follows for reference.

Test one hypothesis from the [65k profile](README.md#p5-profile-65k-results). During a refresh, the serial [structural loop](../../engine/src/physics/broadphase/grid.cpp) revisits each collider after publication. For registered colliders retaining their entire cached range, let the existing publication worker collect the target pointers and finish the collider-local flag update. Keep all shared cell work serial until the existing cell flush.

1. Limit production edits to [grid.h](../../engine/src/physics/broadphase/grid.h) and [grid.cpp](../../engine/src/physics/broadphase/grid.cpp). Keep the all-chunks preparation barrier. In `publishGeometryRange`, classify only work that already requires structural processing, after publishing any geometry. Require existing grid registration, a pending broad-phase sync, no filter edit, an unchanged projected range and a nonempty complete cache. Use the actual projected range even on pending resyncs. Keep the original path for every other case, including uncached ranges, additions, filter rebuilds and migrations.
2. In the existing ordered chunk output, distinguish normal range work from a cached sync. One possible representation is a tagged choice between the old range operation and a (collider pointer, cell pointer) sync operation per cached cell. Use a simple value type, preserve cache order and avoid per-item allocation. Measure the record size and additional scratch traffic. Never read unused cache slots. Emit all sync operations before clearing the collider's own `BROADPHASE_SYNC_NEEDED` at the end of that branch. Establish that no reader depends on the flag between publication and serial staging. Preserve the existing failure boundary for invalid projections.
3. Workers may read the target pointers from their own collider. They must leave the cell objects, pending indices, shared queues and map untouched. After the join, stage retirements first as today. Consume the mixed command stream in the original chunk and collider order. A cached sync only calls `ensureCellPendingOps(cell).collidersToSync.push_back(collider)`. Avoid dereferencing that collider again in the Release structural loop. Keep the normal path intact for the other commands. Verify pointer lifetime through retirement, reactivation, map growth and reclamation.
4. Every retained membership still needs its sync, including singleton cells. Replacing the fat bounds can create or end a candidate inside an unchanged cell range. Preserve cell order, dense repairs, pair witnesses and callbacks. Keep existing pending buffers, sort, sleep, padding, public APIs and diagnostics. Do not combine with a singleton shortcut, buffer redesign or another optimization. Judge the full step including the extra publication work.

### P5d-2 — Ordered cached syncs

[Rejected](README.md#p5d-2-results). Historical design follows.

Test whether compact records and sequential processing of cached syncs retain the cluster gain without the lane regression. Edit only `grid.h` and `grid.cpp` in production. Replace P5d-1's tagged pointer, union and fixed size assertions. Keep the preparation barrier, classification, flag timing, registration checks, migration path and existing pending buffers unchanged.

Each publication chunk owns two reusable vectors. A cached sync holds a collider pointer and cell pointer. A range record holds the collider, projected range and a `size_t syncEnd` equal to the number of sync entries already emitted in that chunk. Clear both vectors before filling the chunk. Emit every eligible cached membership in its original order, then clear the collider-local flag. Record each other structural operation with the current sync count. Store indices so growth cannot invalidate a boundary.

After staging retirements, consume active chunks in order. Start the sync cursor at zero per chunk. Before each range record, append all remaining cached syncs up to its exclusive `syncEnd` to their cells, then run the original range operation. Drain the remaining syncs at the end of each chunk. Consecutive range records may have equal boundaries. A chunk with no ranges can still contain syncs. Never group all syncs ahead of all ranges. Preserve first cell touch, per-cell operation order and the existing worker ownership boundaries.

No cell-density heuristics, workload switches, forced inlining, different padding, skipped syncs, new public API or unrelated tuning. Report observed record sizes, expected live payload and the cost of maintaining two vectors. If the split persists, close this line of experiments and prefer P5c.

## Larger experiments

**P4L-0.** [Reviewed](README.md#p4l-0-results). The model uses observed P5c addresses for both candidates. Actual allocations could differ.

**P4L-1.** Use `worldDirty, active, rotation, sinRotation, cosRotation, worldPosition, scale, position, children, parent, transformQueueIndex, components, transformStamp, parentIndex, gameManagerIndex, tag, name`. The P4L-0 mirrors placed name first. The [placement model](README.md#field-layout-candidates) is independent of the final string order. Preserve qualifiers, default initializers, component indices, serialization and behavior. Keep explicit initialization of `components()` and all constructor values. Match declaration order. No padding, platform-specific assertions, API additions or unrelated changes. This changes the ABI. Rebuild consumers with matching headers.

**P4L-R1a.** [Rejected](README.md#p4l-r1d-results). Historical declaration order, retaining types, qualifiers and default member initializers.

```text
inverseMass, inverseMomentOfInertia, force, torque,
velocity, angularVelocity, gravity, bodyType, sleeping, activeBodyList,
sleepTimer, islandId, activeBodyIndex, islandBodyIndex,
friction, restitution, solverColorMask, participationQueueIndex, mass
```

Keep the existing constructor values and `refreshMassProperties()`, including both delegating constructors. Preserve the double timer, invalid indices, mask initialization, existing size bound, physics operations, serialization and participation order. Replace stale cache-line comments with short access-group descriptions. No new padding, alignment, flags, accessors, allocator changes or optimization of other paths. This changes the ABI even though size stays constant. Rebuild consumers with matching headers. Do not automatically switch to a second candidate.

Write a focused design before any storage or ownership change. Keep the [gameplay ECS study](README.md#architecture-decision) separate from physics.

| ID | Implementation boundary | Checks and decision |
|---|---|---|
| P4b | Optional trial of [type-specific stable blocks](../../engine/src/core/slotpool.h) if fresh measurements implicate scattered object access. First inventory allocation, clone, user-owned attachment, failed attachment, deletion and retirement routes. Pair allocation and destruction by provenance. Keep external components and typed deletes safe. Preserve iteration order and math. | Run lifecycle, scene, reference and template tests plus P1. Compare lanes and churn. Pool storage must outlive every object. Abandon if pointer stability or teardown cannot be preserved. |
| P6 | Pick one measured pass. Start with persistent dense proxies for published bounds or active movement data. Use stable handles at boundaries, owner-maintained dense indices internally, and repair moved indices on swap removal. Keep one authority per field and publish changed poses only. | Prove spawn, retire, sleep/wake, body type changes, nested translation, teleport and raycast visibility. Include handoff and scatter costs in full-step time. Avoid copying the entire world every tick. |
| P7 | If candidate traversal dominates and measurements implicate record density, move optional collision storage to a stable pool. Account for [parallel contact creation](../../engine/src/physics/physicsnarrowphase.cpp), e.g. worker-owned staging and serial commit. Preserve existing contacts across frames. | Verify warm-start impulses, triggers, loss of final witness, sleep, removal, event order and reuse. Compare clustered circles with a real contact container. |
