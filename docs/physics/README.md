# Physics performance findings and roadmap

25 December 2026 · Initial review at `a7ded760` on `branch-for-testing-new-approach` · P4L-C1 accepted

**Retain C1a, P4b-3l, and P4b-4e–4f.** [P5a-R](#p5a-r-results) improved lanes and clusters but the independent churn control was inconclusive. [P4b-3l](#p4b-3l-results) adds grouped allocation for serialized scene loads to C1a, and [P4b-4e–4f](#p4b-4e-audit-review-and-local-integration) adds runtime-owned typed procedural storage and the updated retirement boundary. The accepted baseline keeps the [GameObject reorder](#p4l-2-results) and [direct Collider dispatch](#p4l-c1c-results). The [Rigidbody trial](#p4l-r1d-results) was removed. Despite its commit subject, `257929d6` is the baseline with the original Rigidbody layout and virtual shape dispatch.

Start with the [roadmap](#roadmap), [implementation handoff](implementation.md) and [test and measurement guide](testing.md). The initial measurements and memory model below predate the small-cell change. See the [thesis rerun](#thesis-rerun-at-1b92406b) for the current comparison.

## What the measurements say

### The average hides a periodic spike

The [dynamic lanes workload](../../engine/src/benchmark/broadphaseworkload.h) has awake, gravity-free 32 × 32 boxes translating five units per step and reversing every 48 steps. The grid indexes a padded or **fat** axis-aligned bounding box (AABB). The **tight** AABB follows the shape at the current pose. An **ordinary step** updates the tight geometry within the existing envelope. A **refresh step** replaces the envelope and schedules structural work, even if the cell range stays the same.

At 120 Hz, [the padding rule](../../engine/src/physics/collider.cpp) adds a 2.5-unit margin and up to 24 units of forward lead for these boxes. Five steps fit in 26.5 units. The sixth exceeds it. Because direction reversals shift the schedule, counting every sixth index would misclassify some steps. The boxes share a motion pattern and refresh together.

**Series A, six workers, milliseconds per complete simulation step.** The rows average three processes per engine, each with 48 warmup and 96 measured steps. The Box2D columns use the same step indices as Platformator, regardless of how Box2D updated its index.

| Bodies | Ordinary, Platformator | Ordinary, Box2D | Refresh, Platformator | Refresh, Box2D | All, Platformator | All, Box2D |
|---:|---:|---:|---:|---:|---:|---:|
| 2,048 | 0.077 | 0.124 | 0.189 | 0.126 | 0.096 | 0.124 |
| 4,096 | 0.139 | 0.247 | 0.452 | 0.245 | 0.192 | 0.247 |
| 8,192 | 0.315 | 0.477 | 1.495 | 0.499 | 0.511 | 0.481 |
| 16,384 | 0.988 | 0.938 | 3.969 | 0.935 | 1.485 | 0.938 |
| 65,536 | 7.414 | 5.322 | 22.741 | 5.312 | 9.969 | 5.320 |

For a group of steps, its contribution to the mean gap is its fraction of steps multiplied by its mean Platformator time minus its mean Box2D time, with the subtraction performed first. At 16,384 bodies, the 16 refresh steps contribute `(16 / 96) × (3.96851 − 0.93470) = 0.50564 ms` of the 0.54697 ms gap. The other 80 contribute 0.04133 ms.

| Six-worker observation | Series A | Series B | Implication |
|---|---:|---:|---|
| 8,192 lanes, overall gap in ms | +0.0307 | −0.0250 | The winner changes between captures. Avoid a fixed crossover claim. |
| 16,384 lanes, share of gap on refresh steps | 92.4% | 87.6% | Start here to investigate structural work. |
| 65,536 lanes, same share | 62.5% | 61.9% | Ordinary movement also needs attention. |
| 65,536 mixed widths, same share | 64.9% | 58.4% | The pattern survives wider and narrower boxes. |
| 65,536 clustered circles, same share | 48.0% | 47.0% | Pair traversal and ordinary movement deserve a separate profile. |

These percentages locate **when** the gap occurs. The captures had internal timers off. They cannot assign that time to grid code alone. Refresh steps include all ordinary work. For example, replacing every refresh step at 65,536 lanes with a step costing the ordinary mean would still leave Platformator at 7.41 ms versus Box2D at 5.32 ms in A. Removing both direction-reversal indices from A leaves 7.39 ms ordinary and 22.64 ms refresh. With one worker, the original means are 12.78 ms and 49.08 ms. The spikes persist without parallel dispatch.

### Why locality remains a plausible cause

Historical Linux perf observations for Platformator in dynamic lanes, one worker, per body per additional step except IPC.

| Bodies | Instructions | Cycles | IPC | Generic cache misses | L1d load misses | dTLB load misses |
|---:|---:|---:|---:|---:|---:|---:|
| 2,048 | 722.7 | 342.4 | 2.11 | 37.74 | 36.69 | 0.010 |
| 8,192 | 695.8 | 702.4 | 0.99 | 44.84 | 39.56 | 2.874 |
| 65,536 | 715.2 | 1,340.7 | 0.53 | 44.13 | 41.13 | 2.959 |

Instructions change little while cycles almost quadruple. The rise in dTLB misses between 2,048 and 8,192 merits investigation. Above 8,192, cycles nearly double again with little further increase in those misses. Memory latency, reuse, bandwidth and dependencies between loads remain possible factors. At 65,536 with six workers the historical comparison is 792 vs 1,514 instructions, 0.35 vs 1.39 IPC and 3.443 vs 0.141 dTLB load misses (Platformator vs Box2D).

The PMU series used separate user-space event groups, three paired estimates and a median of `(long − short) / (bodies × extra steps)`. It includes recurring runner overhead. Worker cycles sum across threads, including user-space waits. The machine exposed generic cache misses as event `0x64`, mask `0x09`. Avoid interpreting this as an LLC miss rate. Use complete-step wall time for decisions. If available, [AMD instruction-based sampling](https://docs.amd.com/r/en-US/57368-uProf-user-guide/1.2.2.-Instruction-Based-Sampling-IBS?contentId=tmYCvKZAk4Q~eS4ywvSXAw) can help locate expensive loads.

An earlier single-worker grid investigation at `7175561c` attributed 56.9% of the **increase in grid time** from 4,096 to 16,384 to geometry preparation. That work predates the current geometry staging and covers a different interval from the complete-step comparison. It motivates measuring both preparation and publication again. Earlier fused prototypes could expose partially updated geometry after an invalid projection. Keep the validation barrier.

## Where the original design spent memory and work

### 1. Small spatial cells carried the full interval infrastructure

[GridCell](../../engine/src/physics/broadphase/gridcell.h) embeds [AABB](../../engine/src/physics/broadphase/aabb.h). Each [segmented list](../../engine/src/physics/broadphase/segmentedintervallist.cpp) immediately allocates one [LocalSortArray](../../engine/src/physics/broadphase/localsortarray.h). On the reviewed x86-64 GCC 16.2.1 build, a cell and its first two chunks occupy `232 + 2 × 576 = 1,384` bytes. A binding is 72 bytes. A pending-operations record is another 72 bytes in reusable scratch.

| Modeled workload, 65,536 bodies | Mean occupied cells | Mean memberships | Peak members per cell | Memberships in cells of ≤4 | Mean base cell storage |
|---|---:|---:|---:|---:|---:|
| Dynamic lanes | 40,161 | 103,031 | 4 | 100% | 53.01 MiB |
| Mixed box widths | 46,049 | 111,642 | 4 | 100% | 60.78 MiB |
| Clustered circles | 6,384 | 99,474 | 28 | 0.24% | 8.43 MiB |

A membership counts a collider once for each cell touched by its padded bounds. These estimates use final occupancy after each modeled step. Transient occupancy may differ. The storage calculation excludes bindings, maps, additional chunks, recycled cells, scratch and allocation overhead. It measures object storage, not cache residency. For scale, the current GameObject, Rigidbody and BoxCollider sizes are 264, 136 and 272 bytes, or 42 MiB for 65,536 triples. An older build reported 680 bytes per triple. The current total is 672.

In the largest lanes case, 69.94% of refreshed colliders retain exactly the same cell range. A modeled refresh averages 91,145 retained memberships, 11,851 removals and 11,851 additions. [AABB::repair](../../engine/src/physics/broadphase/aabb.cpp) visits both axes on retained memberships. Although equal endpoints do not move, the code loads the bindings and endpoints to find that out. These scenes move horizontally.

Four members yield at most six unordered comparisons. Testing those directly and submitting the **net change** in filtered overlapping pairs may beat maintaining two lists. Preserve segmented lists for dense cells. [Tracy, Buss and Woods](https://mathweb.ucsd.edu/~sbuss/ResearchWeb/EnhancedSweepPrune/SAP_paper_online.pdf) describe the value of segmented lists under coherent movement with relatively few insertions and removals. The synchronized benchmark represents one extreme. Also evaluate sparse motion and sleeping bodies before generalizing.

### 2. Movement and geometry repeatedly touch separately allocated objects

[GameObject](../../engine/include/platformator/gameobject.h) already stores transform fields and seven component pointers. Its templated attachment allocates each component separately. Splitting the class into another heap object leaves pointer traversal in place. A useful transform split would group frequently read values in iteration order.

[Movement](../../engine/src/physics/physicsmanager.cpp) follows Rigidbody → GameObject → Collider. The parallel path then publishes movement serially. Independent root objects already bypass the hierarchy queue. [Contact-free solving](../../engine/src/physics/physicssolver.cpp) clears the solver mapping and bypasses [compact solver buffers](../../engine/src/physics/physicssolvertypes.h). This makes lanes a poor test of solver SIMD changes.

[Grid preparation and publication](../../engine/src/physics/broadphase/grid.cpp) revisit changed colliders. [Box publication](../../engine/src/physics/boxcollider.cpp) writes four world vertices even during translation. The final adjacency pass consumes queue entries even with no candidates. [Sleep evaluation](../../engine/src/physics/physicssleep.cpp) also traverses isolated awake bodies serially. These are candidates for profiling. Avoid assuming the transform hierarchy or virtual dispatch dominates.

### 3. Candidate pairs reserve storage for contacts

The cluster captures have 86,016–92,160 candidates and zero physical contacts at 65,536 bodies. Each [ColliderPair](../../engine/src/physics/colliderpair.h) embeds an 80-byte Collision in a 160-byte record. That reserves 6.56–7.03 MiB for collision fields alone. It also avoids allocation on contact creation. In the local Debug build, GDB reports a byte offset of 56 for `collisionStorage`. The source's cache-line labels are approximate. Non-contact dispatch can check `hasCollision` without reading the payload. A separate pool could reduce candidate stride but increase cost for real contacts. Require evidence of a density bottleneck and a solver-active box control. Check the existing [box scenes](../../engine/src/benchmark/benchmark_scenarios.cpp) before adding one.

### 4. Initial grid sizing depends on how the world is built

[Initial sizing](../../engine/src/physics/broadphase/grid.cpp) falls back to 200 units for fewer than 32 colliders. A larger first batch uses a sampled median extent, multiplied by 7.1, rounded up and clamped to at least 13. Both [scene loading](../../engine/src/scene/scenebuilder.cpp) and procedural batches can reach the sampling path. The [fixed-size test](../../engine/tests/physics_bookkeeping_test.cpp) creates 130 eight-unit boxes in one callback and gets a width of 57. Deactivating every collider preserves the chosen width. Clearing the scene resets it.

[Swarm Relay](../../examples/swarm_relay/game.cpp) attaches its active pilot while idle, before the drones and sparks. [Immediate reconciliation](../../engine/src/core/gamemanagermutations.cpp) therefore selects 200 for a [78 × 48 arena](../../examples/swarm_relay/presentation.h). Only the pilot can form pairs with drones and sparks. [P8a](#p8a-results) confirmed that almost all colliders shared a cell even though there were few candidates.

The [P8 proposal](implementation.md#p8--check-world-sizing-early) keeps cell width fixed during play. If manual control is useful, expose an optional startup setting. Defer live resizing and mutation batching.

## Architecture decision

Keep object identity, public component pointers, editor and file formats stable during the physics work. For persistent references, retain [runtime-scoped generational handles](../../engine/src/core/objectregistry.h). Use dense indices only where the owner can repair them on removal. [Box2D's active-body storage and move events](https://box2d.org/documentation/md_simulation.html) and its [bundled solver sets](../../engine/benchmarks/box2d/box2d-3.2.0/src/solver_set.h) provide a useful model for a specialized simulation layer.

| Option | What it could solve | Cost or decision trigger |
|---|---|---|
| Incremental storage changes | Cell overhead, repeated pointer walks and active-body locality | First choice. Measure one change at a time. |
| Flecs for gameplay | User-defined components, [cached archetype queries](https://www.flecs.dev/flecs/Queries.html), prefabs and relationships | Current Rigidbody, BoxCollider and CircleCollider failed local move-constructibility checks. Flecs automatically uses [sparse storage](https://www.flecs.dev/flecs/ComponentTraits.html) for such types. Query change detection is table-level. Retain exact collider tracking. |
| EnTT | Per-type C++ pools and views | [Stable deletion excludes groups on that storage](https://github.com/skypjack/entt/blob/master/docs/md/entity.md). Useful if pool management becomes the main requirement. |
| Dynamic tree or sorted cell memberships | Alternative spatial index for size variation or high churn | Compare only if profiling still points to the index. [Tree queries](https://box2d.org/documentation/group__tree.html) and [sorted cell lists](https://developer.nvidia.com/gpugems/gpugems3/part-v-physics-simulation/chapter-32-broad-phase-collision-detection-cuda) change update and pair-discovery costs together. |

A Flecs evaluation should use movable gameplay records, for example drone steering in Swarm Relay. Compare the same behavior including entity recycling and velocity handoff. Evaluate [hierarchy storage](https://www.flecs.dev/flecs/HierarchiesManual.html), [command visibility](https://www.flecs.dev/flecs/Systems.html), [editor component choices](../../editor/src/componenttypes.h), [scene I/O](../../engine/src/scene/scenecomponentio.cpp), template remapping and script references. Require a gameplay or tooling benefit that pays for migration. Leave physics scheduling under oneTBB for that comparison.

## Roadmap

**Resume at the [current handoff](implementation.md#current-assignment).** Check the user's latest handoff and working tree before assigning work. Preserve the [P5c baseline](testing.md#p5c-validation) and earlier runners and reports.

| Task | Deliverable | Decision after review |
|---|---|---|
| P0–P1 | Stage diagnostics and a dynamic pair and witness oracle | Retained. Use both to assess subsequent changes. |
| P2 | Skip unchanged interval axes | Rejected. Exclude this trial from later baselines. |
| P3a–P3c | Inline cells for up to four members, dense promotion | Accepted. Preserve deferred geometry and filter visibility during promotion. |
| P3d | Measure dense-cell work and witness cancellation | Diagnostics accepted. The reconstruction below motivates a repair-only experiment. |
| P3e | Suppress temporary overlap endings during dense interval repair | Accepted. Keep unconditional removal on structural exits. |
| P3f-1, P3f-2 | Longer lane control and mixed-size, opposing-motion clusters | Completed. Keep P3e within the tested scope. |
| P3g | Per-cell reconciliation of affected pairs after the batch | Deferred. Reopen if a workload shows expensive residual same-cell churn. |
| P4a and P4a-fix | Separate parallel integration, serial publication and fallback costs | Diagnostics accepted. Isolated sync counts and whole-step counts have different scopes. |
| P4a-1 and P4a-1-fix | Skip repeated visibility checks on isolated movers once visibility is dirty | Accepted with the rendered and mixed-body test corrections. |
| P4a-2a | Batch benchmark accounting for successful isolated sync insertions | Accepted as A1. Production code generation remained unchanged in the two reviewed objects. |
| P4a-2b | Simplify serial insertion while assigning queue indices immediately | Keep B1. Lane means improved. Cluster effects remain uncertain. |
| P4a-2b-fix | Exercise existing candidates and compare order before event sorting | Accepted. Reversing ownership failed the new raw event comparison. |
| P4a-2c | Assign eligible indices during geometry publication | Reject C1 production changes. Keep the post-solve recovery coverage on B1. |
| P4a-2d | Bulk transfer of contiguous collider pointers | Shelved without a trial. No evidence yet that further queue complexity pays. |
| P5a-1 | Compute box corners and face endpoints from published geometry on demand | [Rejected](#why-keep-stored-box-corners). Preserve B1's reference-returning API and the improved tests. |
| P5-profile | [Profile B1](testing.md#post-p5a-1-diagnostics) | [Reviewed](#why-try-p5c-first). Sleep accounts for 15.93% of lane time and 19.80% of cluster time. |
| P5c | Avoid redundant isolated-body sleep timer resets | [Accepted](#p5c-results). Retain the isolated sleep transition tests. |
| P8a | Check Swarm Relay sizing and occupancy | [Reviewed](#p8a-results). A fixed startup override is worth a separate trial. Leave automatic sizing intact. |
| P5-profile-65k | [Separate ordinary and refresh costs at 65,536 bodies](#p5-profile-65k-results) | Reviewed. Structure accounts for 59% of the additional time on lanes and 30% on clusters. |
| P5d-1 | [Stage unchanged-range cached syncs during publication](implementation.md#p5d-1--cached-cell-syncs) | [Reject as submitted](#p5d-1-results). Opposite effects on lanes and clusters. |
| P5d-1 review | [Repair the test and compare existing diagnostic builds](#p5d-1-attribution) | Keep the fixture. Publication cost rose in both scenes. Structural time diverged. |
| P5d-2 | [Ordered cached syncs](implementation.md#p5d-2--ordered-cached-syncs) | [Rejected](#p5d-2-results). Restored P5c and retained the extended fixture. |
| P8b | Optional startup width | Deferred. Test the runtime and scene lifecycle separately from tuning the example. |
| P5b-1 | [Serial consumption with zero candidates](#p5b-1-results) | Published in `3ee3b126` with the corrected test. One unrelated candidate disables the shortcut. |
| Later P5a | Consider range reads and translation-specific shape work independently | Preserve the validation barrier. |
| P4L-0 | [Measure object placement](#p4l-0-results) | Reviewed. Both layouts reduce modeled movement and geometry lines. Children before parent costs less on the modeled hierarchy paths. |
| P4L-1 | [GameObject field ordering](#p4l-1-results) | Accepted after controls. Median paired mean reductions of 3.04–5.11% across the three 65k scenes. |
| P4L-H | [Hierarchy fixture](#p4l-h-review) | Use the standalone prototype as a control. No new CTest target. |
| P4L-2 | [Layout regression controls](#p4l-2-results) | Keep P4L-1. Record slower sibling updates and sprite simulation. |
| P4L-R1a | [Rigidbody field order](#p4l-r1a-results) | [Rejected after controls](#p4l-r1d-results). The clearest gain was on churn. |
| P4L-R1b | [Sleep and wake control](#p4l-r1b-results) | Correctness passed. The second process was slower in all six pairs on complete cycles. |
| P4L-R1c | [Sleep timing stability](#p4l-r1c-results) | B took 1.56% longer per cycle at the median. Quiet active steps account for most of the average difference. |
| P4L-R1d | [Smash](#p4l-r1d-results) | B took 1.61% longer per step at the median. Keep the P4L-1 baseline. |
| P4L-C | [Collider review](#p4l-c-review) | Defer field changes. Keep grid range selection separate. |
| P4L-C1a | [Direct shape dispatch](#p4l-c1a-results) | Accepted after controls. Median block mean changes of −8.69% on lanes, −4.18% on clusters and −4.26% on churn. |
| P4L-C1b | [Mixed-shape control](#mixed-shape-dispatch-review) | Advance. Median −1.38% under the performance governor, with weaker refresh and p95 results. |
| P4L-C1c | [Contact control](#p4l-c1c-results) | Keep C1a. Seven of eight blocks faster on many pyramids, median −1.64%. |
| P5a-R | [Range selection](#p5a-r-results) | Close without adopting. Churn slowdown failed to repeat, but the control was inconclusive. Keep the regression. |
| P4L-M / P5e | [Collider membership](#collider-membership-research) | Keep four cached pointers. Defer sparse coverage. Static rotations can change membership without changing bounds. |
| P4b-0 | [Placement and parity](#p4b-0-results) | All four orders matched. The three object types touched 44.5% fewer pages in clusters with B. |
| P4b-1 | [Allocation order results](#p4b-1-results) | C was fastest overall. Reject the Rigidbody-only trial. Original fixture source recovered. |
| P4b-2a | [Placement under normal creation](#p4b-2a-results) | jemalloc grouped all three types with matching physics and identities. The page union fell in clusters and grew in lanes. |
| P4b-2b | [Typed construction order](#p4b-2b-results) | Cloud probe G grouped the three types. Keep as a procedural control. |
| P4b-2c | [Allocator timing results](#p4b-2c-results) | jemalloc cut cluster mean time 31.38%. Lane ordinary steps slowed while refresh steps improved. |
| P4b-2d | [Scene loading](#p4b-2d-results) | Staging already separates grid registration. Cloud measurements used 60 Hz and counted start pages. |
| P4b-2e | [Allocator controls](#p4b-2e-results) | Pyramids improved 9.01%. Churn leaned slower. Keep the default allocator. |
| P4b-2f | [Scene ordering and placement](#p4b-2f-results) | Reject grouped registry assignment. It changes which objects survive callbacks. |
| P4b-3a | [Loaded scene placement](#p4b-3a-results) | Per-type coverage fell 55–77%. Objects belonging to the same body stopped sharing a starting page. |
| P4b-3b | [Scene preallocation prototype](#p4b-3b-results) | Local correctness passed. Keep the original vector reserve. |
| P4b-3c | [Loaded scene timing](#p4b-3c-results) | jemalloc lowered step time by 16.87% in clusters and 11.42% in lanes at 16,384 bodies. |
| P4b-3d | [Procedural control](#p4b-3d-results) | jemalloc improved mean step time by 11.69% on lanes and 35.07% in clusters at 16,384 bodies. |
| P4b-3e | [Isolated scene preallocation](#p4b-3e-results) | Variant C reduced median block mean time by 11.50% in clusters and 11.12% in lanes. |
| P4b-3f | [Scene loading cost](#p4b-3f-results) | Initial loading improved. Verification allocated between loads, so replacement results need confirmation. |
| P4b-3f-1 | [Replacement control](#p4b-3f-1-results) | C improved initial loading and first replacement. The second replacement was less consistent. |
| P4b-3g | [Scene builder simplification](#p4b-3g-results) | G passed local parity checks. Use this version for further trials. |
| P4b-3h | [Serialized contact control](#p4b-3h-results) | G reduced mean step time by 9.46% at the block median. All eight blocks favored G. |
| P4b-3i | [Regression tests](#p4b-3i-results) | Accept revision 2 with the neutral filename fix. |
| P4b-3j | [Contact-free confirmation](#p4b-3j-results) | G improved clusters by 16.65% and lanes by 10.79% at the block median. |
| P4b-3k | [Loading and peak RSS](#p4b-3k-results) | Initial loading improved, second replacement slowed, three-call total roughly flat. |
| P4b-3l | [Local integration](#p4b-3l-results) | Accepted G and the corrected scene tests. All 37 Debug tests passed. |
| P4b-4a–4d | [Ownership across creation paths](implementation.md#larger-refactor-direction) | [Stock controls](#p4b-4d-results) favor typed storage on all four workloads. Park the idle batch helper. |
| **P4b-4e–4f** | [Combined candidate](#p4b-4e-results) and [audit review](#p4b-4e-audit-review-and-local-integration) | Published in `fcfabb3b`. Performance passed all four controls, [pooled replacement regression accepted](#p4b-4f-results), both audits passed, and 38/38 Debug tests passed. |
| P5-profile-p4b4e | [Profile the pooled baseline](#post-p4b-4e-profile) | Reviewed. Split ordinary throughput from refresh spikes. Queue consumption and geometry are independent experiments. |
| P5a-S | [Geometry scratch split](#p5a-s-results) | Published in `fe2e7cf7` (−5.62% lanes, −2.45% clusters, 4/4 blocks each; 14/14 Debug tests passed). |
| **P5c-2** | [Parallel isolated sleep](#p5c-2-results) | Published in `75a226f3` (−5.60% lanes, −3.77% churn, 4/4 blocks each; −4.29% median clusters with clean B0–B2 −5.07%). |
| **P5b-2** | [Pair queue diagnostics](#p5b-2-review) | Published in `75a226f3` (byte-identical timer-off `grid.cpp.o`). [Local profile](#post-p5c-2-diagnostic-profile) confirmed 80–83% of `pair_queue_ns` is collection (`1.100 ms` clusters, `0.655 ms` `many_pyramids`). |
| **P4b-5** | [Pooled template instantiation](#p4b-5-review) | Integrated & verified (zero API/ABI change; Debug CTest + local ASan/UBSan/LSan passed, `procedural_storage_design_test` unsuppressed). |
| **P5d-MC** | [Pooled `MediumCell` (5–32 members)](#p5d-mc-results) | **Integrated (`P5d-MC-fix2`, verified 4/4 byte parity).** 65k clusters **−16.30% mean (−1.05 ms) / −30.58% p95 (−4.77 ms)** (4/4 blocks), 65k lanes **−0.68% (4/4 blocks)**; churn +2.51% median (+0.87% excluding noisy B2 — small residual regression still possible). |
| **P5d-RA** | [`reduce_apply_ns` Tier A](#p5d-ra-results) | **Integrated (verified 7/7 byte parity).** Modest cluster refresh win (**−3.20% / −361 µs**, 3/4 blocks; overall clusters −0.35%, churn −2.49% median, lanes −0.34% excluding outlier `#32`). |
| **P6-BP1** | [Proxy & candidate pair SoA (`rev2`)](#p6-bp1-results) | **Rejected after local timing.** Regressed lanes **+5.79% (+225 µs, 0/4 blocks)** and churn **+7.81% (+398 µs, 0/4 blocks, 0/8 pairs)** while only netting −1.93% (4/8 pairs) on clusters (primary hypothesis: unconditional 1.06 MiB dual-write/flag-clear tax + proxy churn scatter). |
| **P5d-1DSAP** | [1D-X-only `SegmentedIntervalList`](#p5d-and-p6-bp1-prototype-reviews) | Prototype passed review (−22 LOC, 176 B `AABB`, 48 B `ColliderBinding`, 2/2 mutation kills). **Next local timing on Helium** directly on `broad_phase_dense` (`>32` members/cell) + `broad_phase_clusters` control. |
| **P5d-SG** | [Parallel `ShardedCellMap<K=32>`](#p5d-sg-results) | **Integrated (with 4 pre-merge fixes + UBSan shift fix, verified 6/6 byte parity + ASan/UBSan).** 12/12 blocks & 24/24 pairs faster: lanes **−10.75% (`3.947 ms`) / −24.44% refresh / −26.62% p95**, clusters **−2.60% (`5.405 ms`) / −8.27% refresh / −8.39% p95**, churn **−9.03% (`5.344 ms` → `5.168 ms` with fixes) / −9.95% p95**. Conditional P0/P1 OOM unwind gaps tracked in [P5d-SG-unwind-fix](../neon/tasks/p5d-sg-unwind-fix.md). |
| **P5d-SG-unwind-fix** | [Grid & movement exception-recovery boundary + `P6-MG1` follow-ups](../neon/tasks/p5d-sg-unwind-fix.md) | **Launching on Web Neon (Build #1).** Astra-designed fail-closed transaction boundary closing conditional P0 parallel-retirement UAF, P1 MediumCell/table/movement unwind gaps, `queueAddCollider` reactivation invalidation, and mixed-hierarchy publication ordering. |
| **P6-MG1** | [Zero-RFO publish, fused empty-clear & translation-only geometry (`rev2`)](#p6-mg1-results) | **Integrated & independently verified (`7d383741`).** 12/12 blocks & 23/24 pairs faster: lanes **−13.98% (`3.713 ms`; ordinary avg `2.948 ms` −18.38%, 8/8 pairs)**, clusters **−11.69% (`4.922 ms`, 8/8 pairs)**, churn **−14.50% (`4.771 ms`, 8/8 pairs)**, 0/48 mismatches. Astra audit confirmed Keep; P1 follow-ups folded into `P5d-SG-unwind-fix`. |
| **P6-MG2** | [SoA authority strategy (`get-more-perspectives`)](#p6-mg2-strategic-perspectives-decision) | **Reviewed (confirmed by rev2 & Astra).** Unanimously retired eager writeback (B1) & lazy `mutable aosStale` (B2); stop movement/geom work at `P6-MG1`, pivot to `P10` solver; keep value-returning `P6-CleanSoA` (Option C) for unified `P6-MG3`. |
| **P5d-Dense-Bench** | [`broad_phase_dense` (`>32` members/cell) workload](#p5d-dense-bench-review) | **Passed review — integrating now on Helium.** `cellSize = 171.0`, **95.93%** dirty `Dense` cells / **98.18%** ops in `33+` cells at 65k, 2D `(dx, dy)` motion, `active_contacts == 0`, Box2D v3.2.0 verified, 3/3 mutation kills, applies cleanly onto `7d383741`. |
| **P5d-Reduce-P** | Witness-parallel delta reduction (Astra design) | **Secondary experiment after `P10`.** 75% of cluster refresh steps have 0 pair add/removes (92% surviving-pair witness updates); parallel sort + unique-pair boundary reduction with serial lifecycle commits only. |
| **P10** | [Solver sub-phase attribution profile (`rev2`)](#p10-local-solver-profile) | **Integrated & independently verified (`a398bcfd`).** `many_pyramids` (`11.848 ms`): `resolve_collisions = 9.540 ms` (80.53%, `0.02%` residual) is dominated by **`solver_map_ns = 5.703 ms` (59.78%)**, **`solver_prepare_ns = 1.929 ms` (20.22%)**, and **`solver_writeback_ns = 0.404 ms` (4.23%)** — while all AVX2 constraint iterations total `1.463 ms`. |
| **P10-1** | [Parallel solver map, within-color prepare & writeback](../neon/tasks/p10-1-parallel-solver-map-prep.md) | **Underway on Web Neon (Build #2).** Targets the `8.036 ms` (`67.8%` of `many_pyramids`) setup/teardown bottleneck. Followed by `P10-2a` diagnostic split → `P10-2` (dense contact descriptors) / `P10-3` (direct packing) / `P10-4` (dispatch). |
| **P10** | [Solver sub-phase profile (`rev2`)](../neon/tasks/p10-solver-profile-rev2.md) | Unparked per `p6-mg2-perspectives` consensus; Build #2 on Web Neon (`ac551141`, 97 keys with P5b-2 + timer-off parity + tests). |
| P9 | [Optional gameplay ECS trial](#architecture-decision) | Separate backlog. Compare gameplay ergonomics, compatibility and end-to-end cost. |

### Why keep P3e?

P3c compared the corrected small cells against P3a at 16,384 bodies on six workers. Across three timer-off pairs, the median change in mean complete-step time was −52.19% in lanes and −5.50% in clusters. The cluster effect was small relative to variation. Keep the four-member threshold. P3d found only 5.57% of clustered pending cell operations in cells ending with 5–8 members.

During dense repair, one collider's interval can move before its neighbor's. A pair that overlaps both before and after the batch can briefly separate in the lists. Erasing and reinserting it sends two changes through the global sort. P3e skips that repair-generated ending when the published fat bounds still overlap and both filters permit the pair.

| P3d clustered workload, one 96-step run | Witness units | Share of raw volume |
|---|---:|---:|
| Inferred temporary changes within a cell | 221,280 | 70.75% |
| Inferred changes cancelling across cells | 14,960 | 4.78% |
| Measured absolute net changes | 76,532 | 24.47% |
| Measured raw changes | 312,772 | 100% |

The offline model reconstructed the set of (cell, pair) witnesses before and after each refresh. Their symmetric difference totaled 91,492. Subtracting that from raw volume estimates same-cell churn. Subtracting absolute net changes from 91,492 estimates cross-cell cancellation. Predicting temporary separations using the first body's new X interval and the second body's old one reproduced the raw counts and unique pair groups on all 16 refreshes. Candidate membership changed on four of them (zero-based steps 23, 24, 71 and 72). The original P3d report undercounted those steps.

P3e produced exactly 91,492 raw changes in the original clusters, preserving absolute net changes and candidate transitions. Mixed clusters exercised the opposite case. Both implementations produced 96,836 raw changes with zero cancellation and 134,020 dense sync operations per 96 measured steps.

| Timer-off P3d → P3e comparison, 16,384 bodies, six workers | Pairs × measured steps per process | Median change in mean step | Median change in p95 |
|---|---:|---:|---:|
| P3e clustered circles | 3 × 96 | −11.53% | −22.43% |
| P3f-1 lanes | 6 × 960 | −0.61% | −1.52% |
| P3f-2 mixed clusters | 6 × 960 | −1.71% | −1.12% |

The short lane comparison's +6.44% median slowdown did not recur. The mixed result is inconclusive for small effects. Its ratio of process means rose 2.71%, with one candidate process 27.07% slower than its baseline. Full refreshes alone were 1.95% slower at the median and comprised 20 of 960 steps per process. Retain all pairs. These contact-free workloads do not establish performance in arbitrary gameplay.

### What did movement profiling reveal?

The following diagnostic shares use the accepted P3e implementation. Each share divides pooled stage time by pooled complete-step time. Publication is included in movement.

| Workload | Diagnostic source under `build/physics-reports/` | Movement | Serial movement publication |
|---|---|---:|---:|
| Lanes | P3e-diag, three runs | 32.22% | 16.62% |
| Clusters | P3e-diag, three runs | 27.42% | 12.88% |
| Mixed clusters | P3f-2-diag, B only | 27.98% | 11.99% |

All three recorded 16,384 successful collider sync enqueues per measured step. These shares predate P4a-1. The timer covers the entire serial loop, including benchmark accounting.

In `build/physics-reports/P4a/`, all 576 measured steps across lanes and clusters had one parallel batch of 16,384 changed, translation-only, isolated movers. All 16,384 requested collider syncs entered the queue. Visibility was already dirty on every visit, with zero sprite lookups or invalidations. The instrumented serial loop took 57.03% of movement time in lanes and 54.87% in clusters. The additional per-body diagnostics and different capture sessions limit comparisons with P3e.

### Why keep P4a-1?

Only rendering can clear dirty sprite visibility. Once visibility is dirty, [movement publication](../../engine/src/physics/physicsmanager.cpp) can use the existing flags and collider pointers for isolated bodies without resolving each Rigidbody and GameObject again. While visibility is clean, the first moving registered sprite can invalidate it. Hierarchy fallback still runs in order. The [rendering fixture](../../engine/tests/render_culling_worker_test.cpp) exercises both transitions and collider-free sprites above the 256-body threshold.

The timer-off comparison in `build/physics-reports/P4a-1/` used 16,384 bodies, six workers, 192 warmup and 960 measured steps per process at 120 Hz. Each workload had six balanced pairs. Times are averages of process means. Percentages are medians of paired changes in complete-step time, with negative values indicating faster execution.

| Workload | Before → after (ms) | Mean change | p95 change | Faster mean |
|---|---:|---:|---:|---:|
| Dynamic lanes | 0.6784 → 0.6431 | −5.53% | −1.94% | 6/6 |
| Clusters | 1.6676 → 1.6250 | −3.77% | +0.49% | 5/6 |

The wrapper paused between the first lane pair's processes. Retaining all pairs gives −5.53%, and omitting that pair for sensitivity gives −5.58%. Cluster p95 and refresh effects remain inconclusive. These headless, contact-free scenes establish the benefit for the measured workloads only.

### Why separate accounting from queue changes?

All 11,520 measured candidate steps in P4a-1 recorded exactly 16,384 successful sync insertions. That timer-off runner (A0) called [the recorder](../../engine/src/benchmark/benchmark.h) for each insertion. A1 tallies successful isolated insertions and flushes once per nonempty tally. Other sources still record individually. The benchmark-disabled Release objects for `grid.cpp` and `physicsmanager.cpp` were byte-identical before and after.

P4a-2a repeated the P4a-1 protocol. All 23,040 measured steps matched the expected sync count and all per-step counters matched within each workload. These differences measure benchmark overhead including compiler effects. Exclude them from production speedup totals.

| A0 → A1 | Average step (ms) | Median paired mean change | Ratio of means change | Median paired p95 change |
|---|---:|---:|---:|---:|
| Dynamic lanes | 0.6587 → 0.6341 | −4.17% | −3.73% | −0.83% |
| Clusters | 1.5735 → 1.5789 | −1.74% | +0.34% | −0.47% |

All six lane pairs improved, saving 24.57 µs per step on average. Cluster timing was inconclusive. Retain A1 to keep recorder costs comparable between queue designs. Do not extrapolate the lane saving to other workloads or subtract it from older instrumented phase times.

Both Neon reviews favored assigning isolated collider indices in [geometry publication](../../engine/src/physics/broadphase/grid.cpp), where workers already write bounds after validating the full batch. This could remove scattered writes from the serial loop without another parallel launch. The number of cache-line transfers and the remaining cost after P4a-1 are unknown. The [queue design notes](history.md#p4a-2-queue-design) explain the alternatives, failure boundary and criteria for continuing.

### Why keep immediate insertion in B1?

The already-dirty isolated branch now appends a known unique pointer and assigns its queue index immediately after insertion. Both Release builds inline the common case and retain the vector growth path. A1 and B1 use the same batched accounting. The P4a-2b capture matched all counters across 23,040 measured steps using the P4a-1 protocol.

| A1 → B1 | Average step (ms) | Median paired mean change | Median paired p95 change | Faster mean |
|---|---:|---:|---:|---:|
| Dynamic lanes | 0.7114 → 0.6710 | −5.36% | −4.24% | 5/6 |
| Clusters | 1.7360 → 1.6747 | −1.32% | +3.47% | 4/6 |

All six lane pairs improved on ordinary steps (median −6.06%, inferred by matching all counters to the aligned P3e diagnostic schedule). Cluster mean changes ranged from −14.40% to +10.50%. Host load varied. Preserve all pairs and avoid claiming a cluster or tail-latency benefit.

The corrected [pair-order fixture](testing.md#p4a-2b-fix) detects a reversed endpoint comparison. B1 still writes one index per eligible collider from the calling thread. [P4a-2c](testing.md#p4a-2c-validation) tests whether moving that write to the existing geometry workers saves enough time to justify the recovery code. The B1 comparison did not isolate the cost of those writes.

### Why reject C1?

The P4a-2c timer-off comparison used six balanced pairs per workload at 16,384 bodies and six workers. Both manifests and all 23,040 measured steps checked out. Generated code moved the targeted index store. Negative changes favor C1.

| Workload | B1 → C1 mean (ms) | Median paired mean | Ratio of means change | AB / BA median | Median paired p95 |
|---|---:|---:|---:|---:|---:|
| Dynamic lanes | 0.7032 → 0.6984 | −5.47% | −0.68% | −5.99% / +13.56% | −4.16% |
| Clusters | 1.5473 → 1.6365 | +1.28% | +5.76% | +3.82% / −1.25% | +1.21% |

Leaving out any one pair in turn gives ratio-of-means changes from −3.84% to +1.35% on lanes and +2.54% to +8.14% on clusters. All pairs remain in the primary result. Host load varied, and the capture cannot explain the spikes. The result fails to justify a period of invalid membership, a recovery guard and extra publication logic. Retain the new integration-failure tests, which also cover immediate indexing. No repeat capture planned.

### Geometry work before P5a-1

The retained **P4a** diagnostics predate B1. At six workers and 16,384 bodies, each workload has three 96-step processes. These are pooled calling-thread times including worker waits. Shares divide summed preparation and publication time by summed complete-step time within the same diagnostic runs.

| Workload | Steps | Prepare (µs) | Publish (µs) | Combined share |
|---|---:|---:|---:|---:|
| Dynamic lanes | 288 | 109.16 | 57.03 | 18.56% |
| Lanes with no fat-bound replacements | 240 | 106.64 | 56.22 | 24.31% |
| Clusters | 288 | 199.42 | 71.10 | 13.90% |

These totals include work that P5a-1 cannot remove. They motivate a trial without predicting a B1 speedup. The website review identified a 32-byte corner array written on every box publication. The [separating axis tests](../../engine/src/physics/physicsgeometry.cpp) use the published center, axes and dimensions. Box clipping needs two face endpoints per box after overlap, and [debug drawing](../../engine/src/rendering/debugdraw.cpp) needs four corners. Computing these on demand can save writes on lanes and add work to each contact.

The Debug layouts changed from 272 to 240 bytes per box, 32 to 16 bytes per box frame and 92 to 76 bytes per prepared geometry slot. At 16,384 boxes and slots this saves 512 KiB of box payload and 256 KiB of staging payload. These are size calculations. Allocator overhead, cache misses and writebacks were not measured.

Both cluster variants use circles with zero contacts. Use the moving trigger boxes in [narrow_phase](../../engine/src/benchmark/benchmark_scenarios.cpp) to exercise [contact geometry](../../engine/src/physics/physicsnarrowphase.cpp) and clipping repeatedly. This control excludes solver costs. See [P5a-1 validation](testing.md#p5a-1-validation).

### Why keep stored box corners?

The timer-off P5a-1 capture compared B1 with on-demand vertices over six balanced process pairs per workload, six workers, 192 warmup and 960 measured steps per process. The reviewed source manifests and runner hashes matched. All 23,040 measured steps had identical counters within each workload. Positive changes favor B1.

| Workload | B1 → P5a-1 mean (µs) | Median paired mean | Ratio of means change | Median paired p95 | Slower means |
|---|---:|---:|---:|---:|---:|
| Dynamic lanes, 16,384 boxes | 578.72 → 568.34 | −2.60% | −1.79% | +0.79% | 1/6 |
| Narrow phase, 256 trigger boxes | 205.66 → 221.66 | +7.53% | +7.78% | +9.69% | 6/6 |

Each contact step processed 14,044–14,134 post-solve geometry pairs with 128 syncs. B1 computes corners once per updated box. The candidate recomputed two face endpoints per box during clipping, so one box could pay that cost many times. All six contact pairs were slower on mean, p95 and median step time (median paired change in step medians +6.42%). The exact magnitude varies, but this fails the contact control. The trigger workload stresses repeated clipping and does not establish a regression of the same size in typical gameplay.

Use the saved `P5a-1/runs.jsonl` for the capture boundaries. Its one-minute load averages were 2.90 and 3.88. The report lists a different starting observation. The candidate Debug layout puts published half-width at byte 224 and X axis at 232, reversed in the report's assembly notes. Static instruction counts do not measure executed instructions per contact.

### Sleep and pair queue costs

The same historical six-worker P4a captures include [sleep evaluation](../../engine/src/physics/physicssleep.cpp) and [pair queueing](../../engine/src/physics/broadphase/grid.cpp). Shares use the same pooled complete-step denominator as the geometry table above.

| Workload | Sleep (µs) | Sleep share | Pair queue (µs) | Pair queue share |
|---|---:|---:|---:|---:|
| Dynamic lanes | 121.81 | 13.61% | 75.68 | 8.45% |
| Lanes with no fat-bound replacements | 111.32 | 16.62% | 72.10 | 10.76% |
| Clusters | 317.69 | 16.33% | 203.47 | 10.46% |

These times include the entire stages. The B1 timer-off Release object calls `advanceSleepTimer`, which calls the validating setter below the sleep threshold. A moving isolated body can reset an already-zero timer. The cost of that specific call and store is unknown. With zero candidates, the grid still visits each immediate entry serially to check adjacent pairs and clear membership. The clustered path uses workers and has different costs.

### Why try P5c first?

The B1 diagnostic profile in `build/physics-reports/P5-profile/` covers 16,384 bodies on six workers at 120 Hz. Each scene has three processes with 48 warmup and 96 measured steps each. Per scene the replacement counter identified 240 ordinary and 48 full-refresh steps. The source manifest matched the restored engine. All 576 measured steps had 16,384 awake bodies, 16,384 syncs and zero active contacts.

| Workload | Step (µs) | Movement (µs) | Sleep (µs) | Sleep share | Pair queue (µs) | Geometry prepare + publish (µs) |
|---|---:|---:|---:|---:|---:|---:|
| Dynamic lanes | 727.26 | 193.85 | 115.82 | 15.93% | 71.68 | 93.35 + 50.03 |
| Ordinary lanes | 513.30 | 195.13 | 107.34 | 20.91% | 66.91 | 90.20 + 48.46 |
| Clusters | 1,604.88 | 350.14 | 317.81 | 19.80% | 186.55 | 177.23 + 61.15 |
| Ordinary clusters | 1,114.19 | 352.97 | 297.74 | 26.72% | 168.29 | 159.75 + 59.38 |

Sleep means ranged from 113.10 to 117.80 µs on lanes and 312.49 to 327.63 µs on clusters. The [workload speeds](../../engine/src/benchmark/broadphaseworkload.h) and [velocity conversion](../../engine/src/benchmark/benchmark_scenarios.cpp) imply 600 units/s on lanes and 420 or 540 on clusters. Both exceed the quiet threshold of 5. The timer does not directly count redundant writes. On the local Debug layout velocity starts at byte 64 and the sleep timer at byte 128. A guard still reads the timer. Measure the full-step effect against B1 before keeping it.

Refresh costs deserve separate investigation. Structure averaged 788.62 µs on lane refreshes. Cell processing and reduction averaged 1,163.63 and 660.84 µs on cluster refreshes. The workloads differ in shape, occupancy and adjacency, so their timing gap alone cannot establish an allocation or cache bottleneck.

### P5c results

Commit `1b92406b` keeps quiet accumulation and island handling unchanged. For isolated bodies above a quiet threshold, the [sleep loop](../../engine/src/physics/physicssleep.cpp) skips resetting a timer that is already zero. The timer-off Release code reads the timer and branches around the helper call and store. The measurements cannot separate the effects of calls, validation and memory traffic.

All 24 timer-off processes in `build/physics-reports/P5c/` matched their source and executable identities and all per-step counters within each workload. Six balanced pairs per scene used 16,384 bodies, six physical cores and 192 warmup plus 960 measured steps at 120 Hz. Negative changes favor P5c.

| Workload | B1 → P5c mean (µs) | Median paired mean | Ratio of means change | Median paired p95 | Faster means |
|---|---:|---:|---:|---:|---:|
| Dynamic lanes | 615.01 → 594.23 | −3.62% | −3.38% | −0.17% | 6/6 |
| Clusters | 1,582.49 → 1,363.58 | −12.48% | −13.83% | −7.11% | 6/6 |

Omitting one pair at a time gives ratio-of-means changes of −3.96% to −3.10% on lanes and −15.31% to −11.41% on clusters. All pairs remain in the main comparison. Lane p95 was mixed. The cluster effect persisted despite rising load and an elevated baseline in pair 3.

Ordinary steps showed median paired mean changes of −4.89% on lanes and −17.36% on clusters. Full refreshes showed −1.94% and −5.92%. These splits are inferred from the B1 diagnostic schedule shifted by 48 steps within its 96-step cycle. All per-step counters matched the aligned schedule. Both scenes are contact-free with fast awake bodies, so the result does not establish gains for sleeping or contact-rich worlds.

### Thesis rerun at 1b92406b

The local capture in `build/diplomski-compare-1b92406b/` repeats [thesis](../../diplomski/diplomski.pdf) Tables 5.1–5.3 at six workers. The broad-phase comparison covers four workloads, eight populations and three processes per engine with 48 warmup and 96 measured steps each. All 192 raw file hashes and step means checked against `broad/cross_engine_comparison.json`. The Release build used GCC 16.2.1 and `-O3 -DNDEBUG`. The Box2D v3 runner link used LTO. The Platformator engine compilation and runner link omitted it.

Platformator's mean fell at all 32 points by 5.4% to 65.2% relative to the published values. It beat Box2D at 22 points, up from 10. At 65,536 bodies the Platformator/Box2D ratios went from 1.86 to 1.02 on lanes, 2.00 to 1.05 on mixed widths, 2.38 to 1.15 on churn and 2.33 to 1.62 on clusters. Box2D itself took 8–9% longer at that population. These are cross-session observations across many changes. Use the paired experiments above for individual decisions.

**At 65,536 bodies, synchronized refreshes erase the ordinary-step advantage on lanes and mixed widths.** Each cell below gives Platformator / Box2D complete-step means in ms, except the last column which counts steps longer than one 120 Hz interval out of 288 per engine.

| Workload | Ordinary indices | Refresh indices | All steps | Steps over 8.33 ms |
|---|---:|---:|---:|---:|
| Dynamic lanes | 4.736 / 5.681 | 11.247 / 5.830 | 5.821 / 5.706 | 49 / 0 |
| Mixed widths | 4.621 / 5.623 | 12.299 / 5.661 | 5.901 / 5.629 | 48 / 1 |
| Clusters | 7.420 / 5.987 | 21.100 / 5.930 | 9.700 / 5.978 | 63 / 1 |

The split is inferred from [motion](../../engine/src/benchmark/broadphaseworkload.h) and [padding](../../engine/src/physics/collider.cpp), independently of elapsed time. Zero-based refresh indices are 0 through 42 and 53 through 95 in strides of six for lanes and mixed widths. Clusters use 5, 11, 17, 23, 24, 30, 36, 42 and the same eight indices plus 48. The 16,384-body lane and cluster schedules match P5-profile replacement counts and the rerun's ordinary counters match that profile. At 65,536 all observed changes in occupied cell count fall on predicted refreshes. Box2D uses the same sample indices for comparison. Churn replaces bodies and is excluded from this split.

Across the three processes, all 48 inferred refreshes per workload exceeded 1/120 s in Platformator. On lanes, weighting the two groups by 80/96 and 16/96 gives −0.788 and +0.903 ms toward the +0.115 ms mean gap. On clusters the refresh indices account for 2.528 ms of the 3.722 ms gap. These are complete steps, including any direction changes. The split alone cannot assign the excess to grid work or predict rendered frame drops.

The 24 raw PMU long/short pairs reproduce the reported medians for lanes. Platformator dTLB load misses per body per step fell from 1.34 to 0.03 at 4,096 and 2.67 to 0.15 at 8,192. At 65,536, Platformator / Box2D recorded 592 / 1,514 instructions, 1,414 / 1,093 cycles and 1.18 / 0.14 dTLB load misses. These process-wide counts motivate a locality investigation. They cannot identify a particular object type, quantify memory stall time or distinguish ordinary from refresh costs. No PMU points cover 16,384 or 32,768.

The five-process `many_pyramids` median of step medians was 11.147 ms versus Box2D's 2.893 ms. Platformator's thesis median was 10.599 ms with a 10.465–11.811 ms range. A matched comparison would be needed to resolve the difference.

### Refresh work before P5-profile-65k

An offline replay of the [workload](../../engine/src/benchmark/broadphaseworkload.h) estimates the maximum reach of skipping retained syncs in single-member small cells. The P5c baseline still uses automatic sizing. P8a's temporary width overrides were confined to Swarm Relay. A 200-unit grid reproduced the occupied counts at all 16 inferred refreshes for both 65,536-body workloads below. The same model at 16,384 lanes matched each P5-profile refresh's dirty-cell, sync, add and removal counts.

Starting at spawn, replay 48 warmup and 96 measured steps with the published padding rule. At a refresh, intersect the old and new sets of (cell, collider) memberships to count retained syncs. Count a sync as potentially skippable when the old cell population was one. Count the entire cell flush as avoidable only when the retained collider also remains alone. These are upper bounds because a cell previously promoted to dense storage can still have one occupant.

| 65,536 bodies, mean per refresh | Dirty cells | Syncs | Adds | Removals | At most this share of syncs skipped | At most this share of flushes avoided |
|---|---:|---:|---:|---:|---:|---:|
| Lanes | 43,086.75 | 91,145.25 | 11,851.38 | 11,851.38 | 3.13% | 5.78% |
| Mixed widths | 48,478.69 | 99,789.63 | 11,754.88 | 11,754.88 | 7.72% | 11.65% |

Shares use totals over the 16 refreshes. They describe operation counts only. [Pending buffers](../../engine/src/physics/broadphase/gridcell.h) retain capacity after each [flush](../../engine/src/physics/broadphase/gridcell.cpp). Three vector objects per scratch slot do not imply three allocations per dirty cell per refresh. A contiguous layout may improve locality but adds counting and scatter work. Evaluate staging and a single-member shortcut independently if the profile warrants either.

In the earlier 16,384-body B1 cluster profile, the 48 refreshes averaged 5,718 raw deltas, 14.65 µs gathering, 144.84 µs sorting and 501.01 µs applying changes. Check the 65,536-body split before proposing parallel sorting. Candidate population alone does not give the number of deltas sorted.

### P5-profile-65k results

The six P5c diagnostic runs in `build/physics-reports/P5-profile-65k/` matched all 16 standard per-step counters in the corresponding [timer-off runs](#thesis-rerun-at-1b92406b). Each process had 80 ordinary steps and 16 full refreshes at exactly the predicted indices. The four lane operation means above matched the diagnostic counts. The table gives means across three processes per workload in milliseconds per step, with timers enabled.

| Phase | Ordinary lanes | Refresh lanes | Ordinary clusters | Refresh clusters |
|---|---:|---:|---:|---:|
| Complete step | 4.726 | 11.448 | 8.020 | 22.036 |
| Movement | 1.819 | 1.831 | 2.956 | 2.899 |
| Geometry preparation | 1.072 | 1.264 | 1.335 | 2.457 |
| Geometry publication | 0.663 | 0.740 | 0.677 | 0.804 |
| Structural changes | <0.001 | 3.975 | <0.001 | 4.145 |
| Cell work | 0 | 1.199 | 0 | 5.273 |
| Witness reduction | 0 | 0.001 | 0 | 2.752 |
| Reclamation | <0.001 | 0.377 | <0.001 | 0.064 |
| Pair queue | 0.515 | 0.529 | 1.367 | 1.504 |
| Sleep | 0.636 | 0.641 | 1.020 | 0.939 |

Excluding direction reversals leaves 3.925 ms and 4.167 ms of structural work per refresh. Structure accounts for 11.34% and 6.67% of all measured step time respectively. The table omits some scopes. In particular, broad-phase time outside its measured children averages 0.827 ms and 0.158 ms on refreshes. Diagnostic-only cell scans run outside the cell timer. Use timer-off comparisons for decisions.

Clusters averaged 23,050 raw deltas and 20,131.5 unique pairs per refresh. Gathering, sorting and applying took 0.059, 0.613 and 2.080 ms respectively. Reclamation spikes coincided with empty cells. Neither sorting nor reclamation explains the common 4 ms cost. The 16k to 65k ratios in the local report compare all steps. Restricting both profiles to ordinary steps gives 9.32× / 8.37× for movement, 11.89× / 8.35× for preparation and 13.68× / 11.41× for publication (lanes / clusters). These observations span B1 and P5c.

**Why test cached syncs first?** Lanes and clusters averaged 43,087 and 6,388 dirty cells respectively, yet both staged about 90,000 syncs and processed 65,536 colliders per refresh. The timer covers several operations and cannot locate the cost within this pass. Extending the [offline replay](#refresh-work-before-p5-profile-65k) to 30-unit clustered circles with alternating row speeds and a 24-step half-period reproduced dirty, sync, add and removal counts at every refresh in both workloads. Comparing the old and new cell ranges gives these estimates.

| Mean per full refresh | Colliders keeping their range | Sync operations from those colliders | Share of all syncs |
|---|---:|---:|---:|
| Lanes | 45,834.5 (69.94%) | 67,442.5 | 73.99% |
| Clusters | 50,287 (76.73%) | 72,035.5 | 79.80% |

These ranges cover at most four cells and fit the existing cache. The proposed experiment retains every sync. It tests whether workers can supply the cell pointers more cheaply than the serial pass can reread and update the collider. Additional scratch traffic and publication work may outweigh any saving.

### P5d-1 results

The 36 timer-off processes in `build/physics-reports/P5d-1/` used six workers, 144 warmup and 384 measured steps, six pairs per scene in AB BA BA AB AB BA order. Both 65k workloads matched four repetitions of the diagnostic counter cycle. All standard counters matched between builds. Negative paired changes favor the candidate.

| Workload | Mean ms A → B | Median paired mean | Median paired p95 | Median paired refresh | Faster means |
|---|---:|---:|---:|---:|---:|
| Lanes 65,536 | 5.631 → 5.816 | +2.61% | +5.09% | +6.03% | 0/6 |
| Clusters 65,536 | 10.109 → 9.802 | −2.84% | −8.46% | −7.30% | 6/6 |
| Mixed clusters 16,384 | 1.200 → 1.232 | +1.33% | −1.10% | — | 1/6 |

The mean refresh difference was +666 µs on lanes and −1,609 µs on clusters. Excluding reversals gives median paired refresh changes of +6.17% and −7.44%. At each of the 16 refresh indices, the median paired time difference had the same sign as the scene's overall refresh result. Mixed means were order-sensitive (AB +9.81%, BA +1.23%). Both 65k results held in both orders.

**The cause remains open.** In the retained timer-off objects, P5c calls `ensureCellPendingOps` from its cached-cell loop in `updateColliderInCurrentCells` (relocation 0x5495). P5d-1 calls it from `applyStructuralChanges` (0x8c38). Both calls are out of line. The replay above predicts about 21,608 extra 24-byte commands per lane refresh and 21,749 per cluster refresh. Similar extra command counts do not establish why the timings diverged. Measure publication, structural work and downstream effects before a redesign. The tagged pointer and fixed 24-byte size assertion are experimental.

**Test gap.** Isolated Debug probes of the submitted `runCachedCellSyncBatchTest` found batches of 494, 34 and 260 changes. None reached the parallel geometry threshold of 512. The test checked stationary A endpoints while the moved B endpoints migrated between 1 and 2 or 2 and 4 cells. Deliberately emitting only the first cached cell still passed that fixture. The [revised geometry](testing.md#p5d-1-review) passed unmodified P5d-1 in a scratch build, exercised parallel publication with six workers and caught the same mutation. The scratch probe and mutation were discarded.

### P5d-1 attribution

The corrected [fixture](../../engine/tests/grid_pairs_test.cpp) now checks the moving endpoints, unchanged ranges, changed fat bounds, 1/2/4 witnesses, two-cell reversal and exact membership and raw order of the 20 pending enter events. The 520 isolated movers alone exceed the geometry threshold. The recorded Debug suite passed 13/13 with the oracle at one and six workers. Keep this test independently of the production decision.

All 12 preserved diagnostic runs in `build/physics-reports/P5d-1-diag/` matched the reference on 16 standard counter arrays and all 56 non-timing diagnostic arrays. Each row below averages three pairs of 16 full refreshes at 65,536 bodies. Times are P5d-1 minus P5c in µs per refresh.

| Scene | Publication | Structure | Combined | Combined excluding reversals | Complete step |
|---|---:|---:|---:|---:|---:|
| Lanes | +250.3 | +347.9 | +598.2 | +613.9 | +775.7 |
| Clusters | +199.6 | −1,777.7 | −1,578.0 | −1,582.4 | −1,713.8 |

Publication plus structure cost more in 43/48 paired lane refreshes and less in 48/48 cluster refreshes. Structure alone cost more in 39/48 lane refreshes. The two stages explain the direction of the split in these diagnostic runs. The timer-off runs establish performance separately. The timings do not distinguish cache traffic from branching or other processor effects.

The [membership replay](#p5-profile-65k-results) predicts one P5d-1 command per eligible cached cell and one per remaining collider. This gives 87,144 commands on lanes and about 87,285 on clusters against 65,536 for P5c, **1.33×** in both scenes. At the observed 24 bytes per command the estimated payload rises from 1,536 KiB to 2,042 and 2,046 KiB. With 16-byte syncs and 32-byte range records, P5d-2 would use about 1,669 and 1,602 KiB respectively. These are live record sizes, excluding retained capacity and vector metadata. A smaller payload alone does not guarantee a faster serial pass.

### P5d-2 results

Reject the split command buffers. The 36 timer-off runs in `build/physics-reports/P5d-2/` repeated the [P5d-1 protocol](#p5d-1-results) against preserved P5c. All counters matched between builds and both 65k workloads matched four diagnostic cycles. The reported changes are medians of six paired percentages. Negative favors P5d-2.

| Workload | Mean ms A → B | Mean change | p95 change | Ordinary | Refresh | Faster means |
|---|---:|---:|---:|---:|---:|---:|
| Lanes 65,536 | 5.857 → 6.064 | +4.16% | +6.81% | +2.54% | +6.79% | 1/6 |
| Clusters 65,536 | 10.330 → 10.004 | −3.40% | −7.65% | −0.55% | −8.49% | 5/6 |
| Mixed clusters 16,384 | 1.271 → 1.252 | −0.69% | −9.37% | — | — | 3/6 |

All six lane refresh pairs were slower and all six cluster refresh pairs were faster. Omitting direction reversals gives +7.03% and −8.79%. Mixed means depended on order (AB −5.95%, BA +5.77%). The split persisted with smaller records and no tagged pointer. Separate sessions against P5c cannot rank P5d-1 against P5d-2 directly. Keep the mixed-batch and scratch-reuse tests even after removing the implementation.

### Locality review before P4b

**Defer ownership changes.** The [typed attachment path](../../engine/include/platformator/gameobject.h) uses separate allocations. External attachments can be derived objects such as [InspectedBox](../../engine/tests/contact_events_test.cpp). [Staged replacements](../../engine/src/core/gameobject.cpp), [live retirement](../../engine/src/core/gamemanagermutations.cpp), deserialization and cloning follow different lifetime paths. [Template prototypes](../../engine/src/scene/template.cpp) can outlive scene clearing because [shutdown](../../engine/src/core/gamemanagerscene.cpp) releases assets later. A pool would need matching destruction on each route, stable addresses and a lifetime extending past every use. These constraints make an engine-wide pool expensive to trial. They do not rule out private pools for one type.

The [benchmark](../../engine/src/benchmark/benchmark_scenarios.cpp) creates a GameObject, a Rigidbody and then a shape per body. Registration and container growth can intervene. No retained measurement establishes a fixed 704-byte allocation stride, heap fragmentation, actual backing page sizes or cache residency. The local Debug layout gives 264 + 136 + 272 bytes for boxes and 264 + 136 + 224 for circles. At 65,536 bodies, that is 42 MiB of box triples on lanes and 39 MiB of circle triples on clusters. Each pass reads a subset, and scratch and grid storage also compete for cache.

For [isolated sleep evaluation](../../engine/src/physics/physicssleep.cpp), local Debug offsets in bytes are 60 for island ID, 64 for velocity, 72 for angular velocity and 128 for the double timer. With 64-byte lines the fields span three lines for an aligned base and two for bases offset by 16, 32 or 48. This describes potential line touches, not misses. Simply moving the two 32-byte strings in GameObject past the component and child arrays shifts both arrays by one full line. Check overlap with the actual movement reads, including `children.empty()`, before predicting a saving.

Preserve the double timer. Simulating the existing threshold comparison before storing each intermediate sum, a quiet body starting at zero reaches 0.25 seconds on step 31 at 120 Hz with double storage and step 30 with float storage. At 60 Hz the corresponding steps are 16 and 15. Reordering the current fields alone cannot reach 128 bytes on this build. The derived fields start at byte 60 and occupy 74 bytes excluding padding.

The review host reported a 16 MiB L3, THP mode `always` and zero reserved HugeTLB pages. This cannot establish page coverage in a past process. The [glibc manual](https://sourceware.org/glibc/manual/latest/html_node/Memory-Allocation-Tunables.html) distinguishes `glibc.malloc.hugetlb=1` (THP advice) from `=2` (explicit HugeTLB requests). Neither an allocator swap nor a tunable alone isolates TLB cost. A dense sleep mirror would also need to charge population, updates, writeback and membership maintenance to the full step.

### Field layout candidates

Scratch compilation with the preserved P5c Release flags verified the current 264-byte GameObject and two 256-byte alternatives on local GCC, all with alignment 8. Each candidate moves the two flags and transform fields forward and the strings to the tail. The component array retains its serialized order. The second candidate places `children` before `parent` and `transformQueueIndex`. The collider slot stays at offset 136. The following counts model distinct 64-byte lines containing the requested GameObject fields at base offsets 0, 16, 32 and 48, respectively.

| Pass | P5c | Neon Alt-1 | Children before parent |
|---|---|---|---|
| [Isolated translation](../../engine/src/physics/physicsmanager.cpp) | 4, 3, 3, 4 | 3, 3, 2, 2 | 3, 3, 2, 2 |
| [Box geometry](../../engine/src/physics/boxcollider.cpp) | 2, 2, 2, 2 | 1, 2, 1, 1 | 1, 2, 1, 1 |
| [Centered circle geometry](../../engine/src/physics/circlecollider.cpp) | 1, 1, 2, 2 | 1, 1, 1, 1 | 1, 1, 1, 1 |
| [Dirty ancestor traversal](../../engine/src/core/gamemanagermutations.cpp) | 2, 1, 1, 2 | 2, 2, 2, 3 | 2, 2, 2, 2 |
| [Dirty propagation](../../engine/src/core/gameobject.cpp) on first visit | 2, 2, 1, 1 | 2, 2, 2, 2 | 2, 2, 1, 2 |
| [Textured sprite submission](../../engine/src/rendering/spriterenderer.cpp) with clean position | 3, 3, 3, 3 | 1, 2, 1, 1 | 1, 2, 1, 1 |

These are field spans per object per pass. They do not count misses or memory transfers. Equal weighting assumes uniformly distributed base offsets. The children-first variant retains the modeled isolated benefits while saving one line at offset 48 on the ancestor path relative to Alt-1. Both candidates can lose to P5c for hierarchies. The field order changes binary layout, so rebuild every dependent target for a trial. Do not add platform-specific size assertions to the public header.

The sprite estimate covers only the owner's scale, clean position lookup and rotation fields. Submission returns early for a null texture. Dirty propagation reads the children only on the first visit. A scratch layout placing `children` at 64 and `position` at 88 restores P5c's propagation counts, but [integration with rotation](../../engine/src/physics/rigidbody.cpp) then touches an extra line at base offset 48 before movement preparation. Keep position at 64 for the first trial.

String order leaves these passes unchanged. With the full 32-byte string object and the collider pointer at 136, tag offsets 192 and 224 each average 2.25 lines over the four bases. The [gameplay lookup](../../engine/include/platformator/behaviorquery.h) in [Citadel](../../examples/crystal_citadel/assets/behaviors/citadel_projectile.cpp) instead reads the script slot at 152 before some tag comparisons. This model gives 2.00 and 2.25 lines respectively for that combination. Prefer tag first as a tie-breaker only. Actual string comparisons can read fewer bytes or follow a separate allocation.

### P4L-0 results

Production sources and headers matched `1b92406b` after rollback and removal of the temporary probe. The [grid test](../../engine/tests/grid_pairs_test.cpp) retains the mixed batch and smaller follow-up. All 13 Debug physics tests passed, including the one- and six-worker oracle.

The placement probe in `build/physics-reports/P4L-0/` sampled 65,536 awake isolated bodies per workload after 48 warmup and 96 measured steps on six workers. All 16 counter series matched the corresponding P5c thesis reruns. The analysis wrapper initially selected the Box2D reference after lanes. The log records a corrected reference and one launch per workload. No timing conclusions follow from this capture.

| Snapshot | Largest GameObject stride group in awake order | Three base addresses on one 4 KiB page | Translation pages P5c → proposed | Translation lines per object | Geometry lines per object |
|---|---|---:|---:|---:|---:|
| Lanes | +704 B × 65,248 | 89.74% | 11,448 → 11,444 | 3.479 → 2.490 | 2.000 → 1.252 |
| Clusters | +656 B × 14,442 | 69.50% | 18,777 → 18,756 | 3.502 → 2.531 | 1.469 → 1.000 |
| Churn | −704 B × 35,098 | 89.58% | 11,465 → 11,462 | 3.472 → 2.480 | 2.000 → 1.255 |

Each snapshot has 65,535 successive strides. Lanes and clusters followed scenario slot order. Churn matched zero slot indices, yet 29,815 strides still ran forward by 704 B. In slot order 63,460 ran forward by 704 B. The churn snapshot shows mixed directions. It cannot establish the ordering throughout the run. Cluster placement was more dispersed, with 4,036 distinct strides. Shapes and registration work also differ between scenes, so this comparison cannot isolate allocator effects.

Reweighting the [compiled layouts](#field-layout-candidates) by the recorded base histograms reproduces the per-object line counts. Both alternatives save roughly one GameObject line on translation with little change in virtual page coverage at fixed addresses. The children-first order models 2.00 lines per full ancestor visit against 2.23–2.25 for Alt-1 and 1.47–1.50 for P5c. All three scenes are flat. Check the [hierarchy control](testing.md#hierarchy-control-design) before adoption. The snapshots retain aggregate counts only. They establish neither hardware misses nor individual allocations' huge-page backing.

### P4b allocation order probe

**Use C1a for the placement study.** The [P4L-0 snapshots](#p4l-0-results) predate the GameObject reorder. They show dispersion in clusters but cannot identify its cause. The 11,448 and 18,777 page counts describe the GameObject translation fields. The Rigidbody sleep fields covered 11,438 and 18,906 distinct virtual 4 KiB pages respectively. Neither count measures TLB misses. Interleaved grid and pair allocations during idle attachment are one possible cause.

**Keep the grid width fixed.** Creating the whole world in one simulation callback changes [initial sizing](../../engine/src/physics/broadphase/grid.cpp). A first batch of 65,536 colliders selects 228 for 32-unit boxes and 213 for 30-unit circles. The existing idle loop selects 200 on its first attachment. The callback also advances physics during setup. These changes would confound an allocation comparison.

Use a standalone fixture with four allocation orders. Prefer detached components over inactive owners. [Activation](../../engine/src/core/gameobject.cpp) visits collider before rigidbody in slot order, which can queue an extra response update. Detached setup preserves the benchmark's registration sequence without changing the engine or runner CLI.

| Arm | Allocation order | Attachment |
|---|---|---|
| A | Current active procedural creation | Immediately per object |
| B | GameObject, detached Rigidbody and detached collider for each slot | After all allocations |
| C | All GameObjects, then all rigidbodies, then all colliders | After all allocations |
| D | GameObject and detached collider per slot, then all rigidbodies | After all allocations |

For B–D, create components with null owners and pre-size pointer vectors. Attach the Rigidbody to each active object in scenario order while idle, set pose, velocity and material as in the runner, then attach the collider. Respect the [ownership contract](../../engine/include/platformator/gameobject.h). Keep the unique pointer until attachment commits. If idle reconciliation throws after commit, the object already owns the component. The scratch helper checks the installed slot on exceptions.

**Local correctness check.** The standalone source at `build/physics-p4b-review/parity.cpp` used the C1a Release library and 4,096 bodies. All four arms matched at initialization and after each of 96 steps for lanes and clusters. Checks covered cell width 200, occupied count, collider registration order, awake state, poses, inverse inertia, fat bounds, zero contacts and every candidate endpoint and witness count by scenario index. B–D also matched object and component IDs and slots. Private awake traversal order was not inspected.

| Scene | Initial and step 5 cells / pairs / witnesses | Step 6 cells / pairs / witnesses |
|---|---:|---:|
| Lanes | 3,154 / 0 / 0 | 2,733 / 0 / 0 |
| Clusters | 429 / 5,376 / 6,480 | 429 / 5,376 / 6,597 |

The cloud report's 4K figures differ. Use the shared layout and verify local counts. Equal candidate totals can hide changed witness counts. This small check reused one process and establishes neither placement nor speed.

### P4b-0 results

**Advance to [P4b-1](testing.md#p4b-1-allocation-order-timing).** The [untimed probe](testing.md#p4b-0-placement-and-parity) used eight fresh processes with 65,536 bodies, one per scene and order. All 97 state summaries per scene matched across A–D in `build/physics-reports/P4b-0/`, including exact float digests and canonical candidate endpoints and witness counts. IDs and slots matched across B–D. All 96 post-step occupied-cell and candidate counts matched the corresponding C1a cycle after accounting for warmup. The synthetic placement helper passed 67 checks under UBSan. The fixture requested six workers but recorded the limit only.

Each column counts distinct virtual 4 KiB pages touched by whole objects. The last column counts the fraction of triples with all three starting addresses on one page. The union excludes grid storage and other allocations. Address lists were intentionally omitted. These are placement snapshots, with no timing, resident memory or TLB measurements.

| Scene | Order | GameObject | Rigidbody | Collider | Union | Same page |
|---|---|---:|---:|---:|---:|---:|
| Lanes | A | 11,448 | 11,439 | 11,451 | 11,470 | 89.78% |
| Lanes | B | 11,267 | 11,266 | 11,266 | 11,267 | 90.47% |
| Lanes | D | 8,963 | 2,314 | 8,962 | 11,267 | 0% |
| Lanes | C | 4,355 | 2,315 | 4,609 | 11,267 | 0% |
| Clusters | A | 18,774 | 18,900 | 18,861 | 18,930 | 69.53% |
| Clusters | B | 10,499 | 10,498 | 10,498 | 10,499 | 89.80% |
| Clusters | D | 8,195 | 2,306 | 8,194 | 10,499 | 0% |
| Clusters | C | 4,355 | 2,315 | 3,841 | 10,499 | 0% |

The most common successive GameObject stride in clusters (+656 bytes) occurred 14,438 times in A and 65,477 times in B out of 65,535. In lanes A already had 65,248 strides of +704 bytes. B concentrated 92.3% of lane GameObjects at offset zero modulo 64. Track alignment in every timing process. A to B changes setup and identity order. B to D separates bodies and changes object-to-collider spacing. D to C also separates colliders. The shared union size across B, D and C lets us compare these tradeoffs. Addresses affect [candidate hashing](../../engine/src/physics/broadphase/projectionproxy.h), so cluster timings cannot isolate a single cause.

**Relevance to live scenes.** [Simulation callbacks](../../engine/src/core/gamemanager.cpp) already defer physics reconciliation and [scene loading](../../engine/src/core/gamemanagerscene.cpp) stages objects before registration. They can separate grid allocations from object creation. Their identity, component and allocation orders can still differ from B. B preserves per-object idle flushes. It tests a different change from deferring all flushes. A gain over A alone would warrant checking an actual procedural setup before proposing a new API. [Idle commit](../../engine/src/core/gamemanagermutations.cpp) can dispatch callbacks and propagate failures after processing mutations. A destructor that flushes on scope exit would need an explicit failure policy, and the initial grid width and query visibility could change.

### P4b-1 results

**Advance the placement investigation. Close the Rigidbody-only proposal.** [The four-order comparison](testing.md#p4b-1-allocation-order-timing) measured complete steps after setup at 65,536 bodies and six workers. Each entry gives the median within-block change in process mean time and the number of faster blocks. Negative means faster. The p95 columns compare the 365th of 384 sorted samples per process.

| Comparison | Clusters mean | Clusters p95 | Lanes mean | Lanes p95 |
|---|---:|---:|---:|---:|
| B/A | −26.37% (8/8) | −21.41% | −3.17% (7/8) | −1.56% |
| D/B | +6.77% (2/8) | +2.24% | +8.35% (1/8) | +5.84% |
| C/D | −6.73% (8/8) | −10.36% | −10.14% (8/8) | −8.71% |
| D/A | −22.47% (8/8) | −18.91% | +3.81% (2/8) | +6.34% |
| C/A | −29.91% (8/8) | −29.49% | −7.83% (8/8) | −4.73% |
| C/B, exploratory | −7.48% (5/8) | −11.98% | −5.38% (7/8) | −5.82% |

B already captures much of the cluster improvement. It separates the object allocations from attachment while keeping idle flushes. C improved on A by a median 2.869 ms on clusters and 0.410 ms on lanes. Omitting any one block leaves C/A between −30.38% and −29.43% on clusters and between −7.99% and −7.68% on lanes. C/B was less consistent, particularly on ordinary cluster steps. The occupied-cell series matches four repetitions of the corresponding P5 diagnostic cycle. Using those **inferred** labels, C/B was −3.78% on 320 ordinary cluster steps (5/8 faster) and −12.88% on 64 refresh steps (7/8). The ordinary median changes sign by launch order. The timing fixture did not record replacements.

The reported placement statistics were identical across eight processes per scene and order. The union of 4 KiB pages touched by whole GameObjects, rigidbodies and colliders fell from 18,933 in A to 10,498 in each of B, C and D for clusters, and from 11,470 to 11,266 for lanes. D reduced Rigidbody pages from 10,497 to 2,306 in clusters but slowed down relative to B. C uses 2,313 Rigidbody pages and wins against D in all eight blocks in each scene. Total page count and Rigidbody density alone cannot explain these results. Other allocations, stride, alignment and address-dependent pair hashing also change. No TLB, cache or prefetch mechanism was measured. P4b-1 does not measure creation, teardown, churn, or an engine-wide speedup.

**Evidence.** The initial missing recorder metadata stopped `build/physics-reports/P4b-1/` before measurement. The authorized recovery in `build/physics-reports/P4b-1-recovery/` finished within the shared limits (238.04 s, 1,897,528 bytes). Independent checks reproduced the schedule and timing statistics from 24,576 positive samples. All 16 counter series matched C1a, each arm's identity digest matched its P4b-0 counterpart and final state digests agreed across arms within each scene. The preserved executable (`6dad4f27`), library (`59a490b4`) and recovered original source `build/physics-p4b-review/p4b_1_bench.recovered-1b3ba2cf.cpp` match the manifest. Running clang-format on the recovered file reproduces the later saved source (`c368cb4b`) byte for byte, including reordered headers. Use the recovered source for reproduction.

### P4b-2a results

**Advance to [timing](testing.md#p4b-2c-allocator-timing).** The [untimed probe](testing.md#p4b-2a-placement-under-normal-creation) kept ordinary A creation and registration. Each fresh process matched its historical A identity digest, overall state digest and all 97 summaries at width 200. The four processes in `build/physics-reports/P4b-2a/` used 12.65 s and 118,363 bytes. Independent review confirmed the hashes, recorded loader checks and raw results. The probe sets a six-worker limit.

| Scene and allocator | GameObject pages | Rigidbody pages | Collider pages | Union | Union change |
|---|---:|---:|---:|---:|---:|
| Clusters, default | 18,779 | 18,905 | 18,864 | 18,934 | — |
| Clusters, jemalloc | 4,258 | 2,561 | 3,926 | 10,745 | −43.25% |
| Lanes, default | 11,448 | 11,439 | 11,451 | 11,470 | — |
| Lanes, jemalloc | 4,098 | 2,561 | 5,121 | 11,780 | +2.70% |

Under jemalloc the three types occupy disjoint sets of virtual 4 KiB pages in both snapshots. The per-type page counts approach [grouped creation C](#p4b-0-results), but traversal order differs. In clusters only 39,126 of 65,535 successive GameObjects (59.70%) were one 256-byte slot apart, versus 65,488 (99.93%) one 272-byte stride apart in C. All jemalloc GameObjects and lane boxes started at offset zero modulo 64. This alone gives no cache-set or speed measurement. The union covers object bytes only. The standard runner has different setup allocations, and replacing the allocator can also change grid and pair storage.

### P4b-2b results

**Keep G as a possible control.** Neon reported the following untimed placement on a separate Linux host (GCC 12.2, glibc 2.36, revision `903ec717`, 65,536 clustered circles). The table counts distinct 4 KiB pages touched by each type and their union. These are cloud observations. The local checkout has the builder excerpt only through the handoff, without the complete fixture or raw results.

| Typed construction order | GameObject | Rigidbody | Collider | Union |
|---|---:|---:|---:|---:|
| A, ordinary creation | 18,855 | 19,026 | 18,926 | 19,079 |
| E, owners first then both components per owner | 4,385 | 14,935 | 14,849 | 19,284 |
| F, owners then all bodies then all colliders | 4,383 | 2,378 | 12,526 | 19,202 |
| G, F with inactive owners then individual idle activation | 4,387 | 2,367 | 3,853 | 10,530 |

The F and G lane box counts were much closer (4,801 and 4,613). In F, [idle attachment](../../engine/src/core/gameobject.cpp) can allocate grid and candidate storage between colliders. G postpones system registration until activation. It also queues collider before body, so [body registration](../../engine/src/physics/physicsmanager.cpp) invalidates the registered collider's response. [Reconciliation](../../engine/src/physics/physicscontacts.cpp) can visit adjacent pairs during setup. F/G changes registration work and the placement of other allocations as well as colliders. Both change identity order relative to A. Fresh monotonic slots do not establish order after [slot reuse](../../engine/src/core/objectregistry.h).

The cloud report showed state and witness checks at steps 0 and 96 for 4,096 bodies. Both trajectories repeat over that interval. Require intermediate comparisons for a local experiment and match [runner friction](../../engine/src/benchmark/benchmark_scenarios.cpp) of 0.0 instead of the excerpt's 0.2. No local timing or churn conclusion follows yet.

The [scene builder](../../engine/src/scene/scenebuilder.cpp) stages objects and components in record order before [publishing the scene](../../engine/src/core/gamemanagerscene.cpp). Grid allocation is already deferred. It selects width from the active population, unlike G's first single activation. [Templates](../../engine/src/scene/template.cpp) share the subtree builder. Measure the actual loader separately. If grouping is warranted, investigate separating storage allocation from deserialization and identity assignment while preserving traversal, error handling and publication order.

### P4b-2c results

**Advance to [controls](testing.md#p4b-2e-allocator-controls). Keep the default allocator unchanged.** The [paired comparison](testing.md#p4b-2c-allocator-timing) in `build/physics-reports/P4b-2c/` used the preserved C1a runner for both arms. Independent review checked the hashes, recorded loader configuration, chronological order, 64 raw runs, 24,576 positive samples, boundary states and all 16 counter series against the C1a references. The capture took 244.24 s and used 2,165,190 bytes including the report.

| Scene and metric | Default, ms | jemalloc, ms | Median block change | Faster blocks |
|---|---:|---:|---:|---:|
| Clusters mean | 9.902 | 6.709 | −31.38% | 8/8 |
| Clusters p95 | 22.479 | 15.320 | −32.54% | 8/8 |
| Lanes mean | 5.345 | 5.437 | +0.88% | 3/8 |
| Lanes p95 | 11.173 | 10.779 | −4.54% | 6/8 |

Times average the 16 process metrics per arm. Percentages use eight within-block comparisons. Cluster mean and p95 fell in all 16 adjacent pairs. Omitting any one block leaves the cluster mean median between −31.54% and −31.21%. The lane mean block changes ranged from −5.09% to +12.81%. There is no clear overall lane gain.

All counters matched four repeats of the P5 diagnostic cycle, allowing **inferred** comparisons of 320 ordinary and 64 refresh steps per process. Cluster time fell on both (−31.32% and −32.19%). In lanes, ordinary time rose 3.86% at the block median (slower in 14/16 pairs) while refresh time fell 4.79% (faster in 14/16). Both directions held across orders and halves. Weighting the differences in arithmetic means by step frequency gives +166.6 µs and −74.1 µs respectively, or +92.5 µs overall. The refresh-to-ordinary mean ratio ranged from 2.41–2.54 with the default allocator and 2.22–2.34 with jemalloc. This descriptive check shows that the balance between step types changed consistently despite variation across processes.

The process-wide intervention can affect grid, pair and scratch storage too. [Placement](#p4b-2a-results) came from a separate untimed fixture. Neither cache conflicts nor the contribution of any one type has been established. The historical C/A and current J/A comparisons have different runners and sessions, so they cannot rank C against J.

### P4b-2d results

**Keep the loader unchanged.** [Scene preparation](../../engine/src/scene/scenebuilder.cpp) constructs each owner and its serialized components while the outgoing scene is live. [Publication and grid registration](../../engine/src/core/gamemanagerscene.cpp) follow successful preparation. This already separates grid allocations from object construction. The [serializer](../../engine/src/scene/scenecomponentio.cpp) writes collider before Rigidbody, unlike the B fixture. Shared staging behavior does not imply equal timing.

Neon's cloud probe at `903ec717` counted distinct 4 KiB pages containing **starting addresses** of 65,536 triples. In clusters it reported 18,538 for ordinary creation, 10,498 for inactive grouped creation, 10,498 for a fresh scene and 10,500 / 10,506 for two replacements. Fresh scene GameObjects, rigidbodies and colliders separately spanned 10,497 / 10,497 / 10,498 start pages. The grouped counts were 4,355 / 2,313 / 3,841. These figures exclude any page touched only by the tail of an object. Compare within this probe. The local placement helper counts whole byte ranges. A common offset modulo 64 describes alignment only. Even a 64-byte-aligned block with 272-byte slots cycles through offsets 0, 16, 32 and 48.

The cloud harness compared 97 checkpoints at 4,096 bodies with **1/60 s** steps. It divided displacement by that step duration, while [velocity lead](../../engine/src/physics/collider.cpp) uses the fixed 1/120 s interval. An independent calculation using the [cluster layout](../../engine/src/benchmark/broadphaseworkload.h) gives 5,376 initial candidate pairs at both rates. At widths 200 and 213 the respective initial witness sums are 6,132 and 6,282 at 60 Hz, versus 6,480 and 6,586 at 120 Hz. Preserve natural width 228 for loaded lanes and 213 for loaded clusters. Compare loaded scenes with the same loading path. The [procedural allocator comparison](#p4b-2c-results) gives no direct estimate for loaded scenes.

**Ordering risk.** [Registry slots](../../engine/src/core/objectregistry.h) can reverse on reload as old handles are freed. The relevant comparison is between implementations with the same prior scene history. [Event dispatch](../../engine/src/physics/physicsmanager.cpp) sorts by stage, family, endpoint slots and enqueue index. [Grid pair reduction](../../engine/src/physics/broadphase/grid.h) and [sleep ordering](../../engine/src/physics/physicssleep.cpp) also read slots. Grouping boxes before circles can change relative order on a fresh mixed scene. Matching sorted pairs in contact-free scenes cannot detect this. Keep allocation separate from logical ordering when evaluating alternatives. Unused individually owned objects can be released by RAII.

### P4b-2e results

**Keep the default allocator and retain jemalloc as an experimental option.** The [controls](testing.md#p4b-2e-allocator-controls) used the same C1a executable as [P4b-2c](#p4b-2c-results) with jemalloc preloaded only in J children. Independent review of `build/physics-reports/P4b-2e/` verified both file hashes, the recorded loader checks and schedule, all 64 raw runs, 16,128 positive samples, boundary states and all 16 counter series against the C1a references. The capture took 158.04 s and used 1,614,979 bytes including the report.

| Complete step | Default, ms | jemalloc, ms | Median block change | Faster blocks | Faster adjacent pairs |
|---|---:|---:|---:|---:|---:|
| Many pyramids mean | 10.405 | 9.442 | −9.01% | 8/8 | 16/16 |
| Many pyramids p95 | 12.896 | 11.749 | −7.64% | 8/8 | 12/16 |
| Churn mean | 6.489 | 6.559 | +1.86% | 2/8 | 6/16 |
| Churn p95 | 7.778 | 7.717 | +0.90% | 3/8 | 8/16 |

Times average 16 process metrics per allocator. Changes are medians of the eight within-block percentages. The pyramids mean fell by 916 µs at the block median and by 9.01% and 8.84% in the two halves. Leaving out any one block gives −9.31% to −8.70%. This measures the entire step with contacts. It does not isolate solver time.

Churn replaced 655 bodies each step. Its mean changed by −0.39% in the first half and +1.96% in the second, with all four later blocks slower. Keep the fourth block where both allocators spiked. The ratio of average p95 times gives −0.78%, opposite the block median. Treat the tail as unsettled. Together with the ordinary lane slowdown and the large procedural cluster gain, these results favor a workload-specific decision. The real loader already stages allocations differently, so check it independently.

### P4b-2f results

**Reject type-grouped registry assignment (Option 2).** A local scratch reproduction at `903ec717` changed only when the mixed fixture's 16 serialized entries received registry slots. It preserved construction, attachment, physics registration, fallback camera creation and four witnesses per pair. All 12 local cases matched Neon's callback and final-state predictions. Each run loaded two overlapping trigger circles followed by two overlapping trigger boxes. A passive listener recorded owner file IDs in delivery order. In the mutating version the first callback disabled the opposite pair, leaving only two callbacks.

| Same load history | Original passive order | Grouped passive order | Active pair after mutation, original → grouped |
|---|---|---|---|
| Fresh and first replacement | 0, 4, 8, 12 | 8, 12, 0, 4 | Circles → boxes |
| Second replacement | 12, 8, 4, 0 | 0, 4, 8, 12 | Boxes → circles |

[Dispatch](../../engine/src/physics/physicsmanager.cpp) uses endpoint slots and rechecks listener eligibility during delivery. Neon's clone also observed a change in raw pending events. Local verification covered dispatched callbacks and active states. The second replacement already differs under the original free list. Compare implementations with identical histories and keep the free list unchanged. Local reproducer while available from the repository root is `python3 build/physics-p4b-2f-review/check.py` with `order.cpp` and the preserved C1a library.

**Corrected cloud evidence.** At 4,096 bodies, 120 Hz and zero friction, Neon reported matching motion, inertia, bounds and canonical candidate endpoints at all 97 checkpoints. Witnesses matched within each loading path. The independent [initial calculation](#p4b-2d-results) agrees with 5,376 cluster pairs and 6,480 witnesses at width 200 versus 6,586 at width 213. Loaded lanes used width 228. Keep these natural widths.

| Whole-object 4 KiB page union at 65,536 bodies, cloud glibc 2.36 | Procedural A | Inactive grouped G | Fresh scene | Replacement 1 | Replacement 2 |
|---|---:|---:|---:|---:|---:|
| Clusters | 18,978 | 10,498 | 10,498 | 10,501 | 10,506 |
| Lanes | 11,470 | 11,266 | 11,265 | 11,271 | 11,269 |

These cloud counts include object tails and supersede the start-page comparison for footprint. The large cloud probe was not rerun locally. Fresh clusters and G touch the same total pages, yet a Rigidbody walk covers 10,497 pages in the loaded scene and 2,313 in G. That difference motivates testing per-type placement under the real loader. It gives no timing estimate. [P4b-3a](testing.md#p4b-3a-loaded-scene-placement) checks local allocator effects while [P4b-3b](implementation.md#current-assignment) investigates preallocation with the original handle sequence.

### P4b-3a results

**Advance to [loaded scene timing](testing.md#p4b-3c-loaded-scene-timing).** The [untimed probe](testing.md#p4b-3a-loaded-scene-placement) used four fresh processes with 16,384 bodies, six effective workers and 120 Hz. Each arm loaded the same serialized bytes per workload through `Runtime::loadScene`. The figures below count distinct 4 KiB pages covered by each type's complete byte ranges. The union excludes the fallback camera, grid, pair storage and allocator overhead. The last column counts triples whose three starting addresses share a page.

| Scene | Allocator | GameObject | Rigidbody | Collider | Union | Shared start page |
|---|---|---:|---:|---:|---:|---:|
| Clusters | Default | 2,625 | 2,625 | 2,626 | 2,626 | 87.4% |
| Clusters | jemalloc | 1,026 | 641 | 896 | 2,563 | 0% |
| Lanes | Default | 2,817 | 2,817 | 2,817 | 2,817 | 86.0% |
| Lanes | jemalloc | 1,026 | 641 | 1,280 | 2,947 | 0% |

The union changed by −2.4% in clusters and +4.6% in lanes. Default modal strides were 656 and 704 bytes respectively across all three types. With jemalloc the strides were 256 for owners, 160 for bodies, 224 for circles and 320 for boxes. A [sleep pass](../../engine/src/physics/physicssleep.cpp) can visit a denser sequence of rigidbodies. [Movement preparation](../../engine/src/physics/physicsmanager.cpp) follows a body to its owner and collider, which lose their previous proximity. Page coverage measures neither actual cache misses nor step time. A process-wide allocator can also change the placement of other data.

Independent review checked the seven input and executable hashes, recorded loader environments, both serialized scene hashes, every initial pose and velocity, expected IDs and slot order, fallback camera and all 97 paired checkpoints per scene in `build/physics-reports/P4b-3a/`. Clusters at width 213 had 21,504–23,040 pairs and 25,761–27,318 witnesses. Lanes at width 228 had zero pairs. Both had zero contacts. The probe hashed the low 32 bits of the 64-bit generation. Fresh slots start at 1 and this fixture never reuses one. Use full-width generations in subsequent fixtures. This evidence covers one fresh load per arm at this size. The capture reported 5.68 s and the retained reports and scratch inputs totaled 41,810,586 bytes at review.

### P4b-3b results

**Advance Option 3 to local timing with the original reserve.** Neon preconstructed individually owned objects by type, then consumed them during normal traversal. The [scene builder](../../engine/src/scene/scenebuilder.cpp) still assigned identities in record order. The cloud run at `903ec717` reported 97 matching checkpoints per scene and history for 4,096 bodies at 120 Hz, six matching mixed trigger cases, successful partial-load rollback and recovery, and seven passing existing tests. The inline diff passed local application checks and both resulting Git blob IDs matched. The downloaded patch produced the same two files.

**Local review.** A scratch build compared baseline A, original prototype B and prototype C retaining the baseline reserve. Both prototypes matched A on all 97 checkpoints across two 4,096-body scenes and three load histories (582 comparisons per prototype). All six trigger cases matched on raw events, registration, callbacks and active states. The nested reference, template, partial-load failure and recovery checks matched. The local harness used a private asset directory, a capacity probe and an event logger. These correctness builds are unsuitable for timing.

With four trigger bodies and a fallback camera, B grew from capacity 5 to 10 on the first spawn. With an explicit camera B grew from 6 to 12 on the second spawn. A and C retained capacity 16 with a fallback camera and 18 with an explicit camera across both spawns.

At 65,536 bodies on cloud glibc 2.36, the fresh lane scene's Rigidbody page count fell from 11,265 to 2,305 while the union rose from 11,265 to 11,267. Clusters went from 10,497 to 2,305 Rigidbody pages and from 10,498 to 10,500 total. The grouped layout persisted over two replacements. No simulation timing was established.

**Separate capacity from placement.** The patch also changes `objects.reserve(fileIds.size())` to `objects.reserve(counts.gameObjects + 1)`. [Scene publication](../../engine/src/core/gamemanagerscene.cpp) swaps the prepared vector into the live manager. With a fallback camera the new reservation may be full, so the [next spawn](../../engine/src/core/gamemanager.cpp) can reallocate the pointer vector. Pointees stay in place. Retain the baseline reserve for the first allocation comparison. For 65,536 triples on this 64-bit host the three staging vectors then cost about 1.5 MiB of extra pointer storage during preparation. The cloud prototype's 0.5 MiB net estimate included the smaller reserve. Neither estimate measures peak process memory.

### P4b-3c results

**Accept the measured allocator effect. Keep the default allocator.** The [loaded comparison](testing.md#p4b-3c-loaded-scene-timing) used the same C1a library and serialized inputs as [P4b-3a](#p4b-3a-results). Each process loaded once and ran 192 warmup and 384 measured steps. Loading and teardown were excluded. Each arm's times below average 16 process metrics. Changes are medians of eight within-block percentages.

| Complete step, 16,384 bodies | Default, µs | jemalloc, µs | Median change | Faster blocks | Faster adjacent pairs |
|---|---:|---:|---:|---:|---:|
| Clusters mean | 1,017.9 | 819.7 | −16.87% | 8/8 | 16/16 |
| Clusters p95 | 3,396.0 | 2,816.6 | −14.69% | 8/8 | 16/16 |
| Lanes mean | 580.0 | 512.2 | −11.42% | 8/8 | 14/16 |
| Lanes p95 | 1,670.8 | 1,483.2 | −9.98% | 8/8 | 13/16 |

The largest cluster change was −34.71% in block three. Retaining every block, the ratio of average times gives −19.47%. Omitting any single block leaves the median between −17.16% and −16.58% for clusters and between −13.12% and −9.72% for lanes. Every run reproduced P4b-3a's per-type and union page counts, modal strides and start-page overlap. Loaded lanes sped up even though the page union grew by 4.6%.

**Callback check.** The fixture uses cached Rigidbody pointers at velocity reversals. The [standard runner](../../engine/src/benchmark/benchmark_scenarios.cpp) looks up the component through its owner. Both allocator arms used the same callback. As a secondary check, excluding every reversal step (zero-based measured indices divisible by 24 in clusters and 48 in lanes) left median changes of −16.93% and −11.52%, respectively, with eight faster blocks each. This checks sensitivity to the reversal steps alone. It does not measure an alternative callback implementation.

**Review.** Independent analysis of `build/physics-reports/P4b-3c/` verified all nine hashes, the recorded loader configuration and process order, 64 runs, 24,576 positive samples, all 16 counters, expected full-width identities, registration and final state against checkpoint 96. The 16,385 objects include one fallback camera. The capture took 42.36 s and used 1,825,530 bytes including the report. Fixture source and executable SHA-256 prefixes are `172a267b` and `2bbc31c0`.

The [65,536-body procedural trial](#p4b-2c-results) gave +0.88% on lanes. Population, creation path, grid width, callback and session differ. [P4b-3d](testing.md#p4b-3d-procedural-control) checks the smaller population with the preserved standard runner. Neither trial isolates the contribution of per-type placement. The [preallocation prototype](implementation.md#current-assignment) would need its own comparison under the default allocator after correctness review.

### P4b-3d results

**The lane gain also appears with procedural creation at 16,384 bodies.** Independent review of the [procedural comparison](testing.md#p4b-3d-procedural-control) in `build/physics-reports/P4b-3d/` verified identities, recorded allocator environments, balanced order, 64 runs, 24,576 positive samples, boundaries and all 16 counter series against the procedural references. The capture took 33.70 s and used 2,129,550 bytes including the report.

| Scenario | Default mean, µs | jemalloc mean, µs | Median block mean change | Median p95 change | Faster mean pairs |
|---|---:|---:|---:|---:|---:|
| Lanes | 558.0 | 489.7 | −11.69% | −10.64% | 13/16 |
| Clusters | 1,224.5 | 794.7 | −35.07% | −24.20% | 16/16 |

Mean and p95 improved in all eight blocks for both workloads. Excluding reversal steps left −12.06% on lanes and −34.66% on clusters. The lane effect was similar to [loaded lanes](#p4b-3c-results) at this size and differed from [procedural lanes at 65,536](#p4b-2c-results). Population is a possible explanation. Separate sessions cannot isolate the cause.

### P4b-3e results

**Keep Variant C as the candidate.** The [matched comparison](testing.md#p4b-3e-scene-preallocation) changed how the loader allocates objects. Both arms used the default allocator, the original object vector reserve, identical serialized inputs and the same callback. Each fresh process loaded 16,384 bodies once, then ran 192 warmup and 384 measured steps at 120 Hz with six workers. The results exclude loading and teardown.

| Complete step | Original, µs | Grouped, µs | Median block change | Faster blocks | Faster adjacent pairs |
|---|---:|---:|---:|---:|---:|
| Clusters mean | 1,001.8 | 912.4 | −11.50% | 6/8 | 12/16 |
| Clusters p95 | 3,336.1 | 3,138.6 | −8.15% | 5/8 | 10/16 |
| Lanes mean | 587.8 | 517.1 | −11.12% | 8/8 | 14/16 |
| Lanes p95 | 1,567.3 | 1,470.3 | −6.53% | 6/8 | 9/16 |

Times average 16 process metrics per arm. The median block savings were 117.3 µs in clusters and 64.8 µs in lanes. Cluster blocks 3 and 5 slowed by 4.10% and 7.78%, both in CAAC order. Both order medians favored C. Omitting any one block left the median between −13.22% and −9.78% in clusters and between −11.30% and −10.93% in lanes. Without reversal steps, the median changes were −12.27% and −11.31%. Keep all blocks. Tail improvements were less consistent than mean improvements.

Rigidbody coverage fell from 2,625 pages in clusters and 2,817 in lanes to 577 in each. The three-type union rose by two pages in both scenes. The experiment establishes that the loader change can improve simulation time with the default allocator. It does not isolate a particular cache effect or establish performance for procedurally created objects, active contacts or reloads.

**Verification.** Independent review of `build/physics-reports/P4b-3e/` checked all ten file hashes, archive members, headers, run order, recorded loader settings, 64 runs, 24,576 samples and placement. All 16 counter series, full-width identities, registration and final geometry and witness digests matched [P4b-3c](#p4b-3c-results). A's archive was byte-identical to C1a. Only the three intended object files and archive index differed in C. The capture took 45.64 s and used 1,829,470 bytes including the report.

Neon's downloaded C patch produced the exact sources used by Helium. The new harness repeated the [capacity check](#p4b-3b-results) locally with four boxes without scripts. The original and C retained capacities 12 and 14 for fallback and explicit cameras respectively. B still grew on the first and second spawn respectively. Mixed triggers and rollback checks also matched across A, B and C. The [next comparison](testing.md#p4b-3f-scene-loading-cost) measures the cost paid at load time.

### P4b-3f results

**Accept the initial load result. Treat replacement measurements as provisional.** The [loading comparison](testing.md#p4b-3f-scene-loading-cost) used 16,384 clustered bodies and a primed filesystem cache. Independent review of `build/physics-reports/P4b-3f/` verified the seven hashes, recorded environments, order, 32 processes, 96 synchronous calls, per-history identities and registration, and the final checkpoint against P4b-3a. The capture took 18.39 s and used 223,734 bytes. The columns below show process means and medians of eight within-block differences.

| Load | Original, ms | Grouped, ms | Median change | Faster blocks | Median cumulative peak RSS difference |
|---|---:|---:|---:|---:|---:|
| Initial | 191.84 | 187.16 | −2.79% | 7/8 | +500 KiB |
| First replacement | 172.39 | 159.76 | −7.47% | 8/8 | +377 KiB |
| Second replacement | 155.18 | 150.34 | −4.19% | 7/8 | +289 KiB |

The initial load saved 5.31 ms at the block median, so this fixture showed no upfront time penalty to recover. Peak RSS is the process high-water mark through each call. Only the second replacement had placement measured directly. Rigidbody coverage there was 577–578 pages for C and 2,625–2,627 for A.

**Review finding.** The scratch fixture calls [test_support::require](../../engine/tests/test_support.h) with long string literals. Its `const std::string&` parameter materializes temporary strings even for successful checks. Disassembly of both optimized binaries shows 17 direct calls to `operator new` in the main body of `verifyLoadedNoAlloc`, including calls inside the per-object loop. These checks occurred outside each timer and after each RSS sample. They can influence the allocator state entering the next load. The effect on replacement results is unknown. Keep the original evidence separate from the [corrected control](testing.md#p4b-3f-1-replacement-control).

### P4b-3f-1 results

**Original C passed the loading control.** The [corrected fixture](testing.md#p4b-3f-1-replacement-control) constructed failure messages only on error. Optimized A and C showed no direct allocation calls on the successful verification path between loads. Independent review of `build/physics-reports/P4b-3f-1/` checked the seven hashes, order, host settings, 32 processes, 96 calls, per-history identities and registration, and the final checkpoint against P4b-3a. The run took 18.02 s and used 224,643 bytes. Keep both captures separate.

| Load | A mean (ms) | C mean (ms) | Median block Δ (ms) | Median block Δ | C faster | Median cumulative peak RSS Δ |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Initial | 191.62 | 185.30 | −8.04 | −4.15% | 7/8 | +621 KiB |
| First replacement | 170.41 | 157.84 | −11.64 | −6.83% | 8/8 | +367 KiB |
| Second replacement | 153.38 | 148.32 | −1.88 | −1.28% | 5/8 | +41 KiB |

With 16,384 clustered bodies and a primed file cache there was no observed upfront penalty to recover. The second replacement shifted from −5.84% in the first half to −0.33% in the second. Treat that gain as uncertain. VmHWM measures the process peak through each load. Only the final replacement had a placement probe. Rigidbody coverage fell from 2,625–2,628 to 577–578 pages while the three-type union stayed similar.

### P4b-3g results

**Advance the simplified loader, called G here, to local timing.** The [3e](#p4b-3e-results) and [3f-1](#p4b-3f-1-results) measurements belong to the earlier C. G keeps the original reserve, allocates by type in local owning vectors and consumes entries in serialized order. It removes the temporary member pointer, lifetime guard and extra virtual dispatch. Component construction uses the existing deserializer. Shape counting defers malformed-input errors to that deserializer. Exhaustion is an invariant failure. Templates and procedural creation retain their original allocation paths.

Both downloaded patches produced identical sources locally. Against A, G matched camera and capacity checks, all six mixed-trigger histories including raw events and mutating callback winners, nested references, template instantiation, seven malformed inputs, rollback and recovery. At 4,096 bodies and 120 Hz, all 582 checkpoints matched across lanes and clusters, initial load and two replacements (97 per history). Neon separately reported eight passing engine tests, sanitizer checks and similar grouped placement to C at 65,536 bodies on the cloud host.

G still preconstructs every scene object, including those in scenes without physics. Temporary owner vectors cost about 24 bytes per object with one body and one collider on this host. A late deserialization failure can incur the whole allocation cost. See the [integration decision](#p4b-3l-results) for the completed review.

### P4b-3h results

**G passed the [serialized contact control](testing.md#p4b-3h-serialized-contact-control).** Both loaders used the default allocator, the same serialized many-pyramids input and a 70-unit grid. Each process loaded once, disabled sleeping and ran five warmup and 120 measured steps at 60 Hz with six workers. These results exclude loading. The usual procedural scenario uses a 200-unit grid and bypasses this loader.

| Complete step | A (ms) | G (ms) | Median block Δ (ms) | Median block Δ | Faster blocks | Faster adjacent pairs |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Mean | 10.715 | 9.704 | −1.001 | −9.46% | 8/8 | 16/16 |
| p95 | 12.650 | 11.546 | −1.204 | −9.22% | 8/8 | 15/16 |

Arm columns average the 16 process metrics. Both arms slowed during block 3 for reasons we could not isolate. With all blocks retained, median mean changes were −9.46% in AGGA and −9.39% in GAAG. As a sensitivity check, blocks 1–2 gave −8.81% and blocks 4–8 gave −9.17%. The direction is consistent across the timing shift.

Independent review of `build/physics-reports/P4b-3h/` verified all 11 hashes, binary variants, schedule, recorded host settings, 32 runs and 3,840 samples. All 16 counter series matched, including 22,000 awake dynamic bodies and 47,377–49,578 active contacts. Initial identities, geometry and registration digests matched, as did final poses, velocities, candidate topology and contact details including impulses. Intermediate contact details were not recorded. The run took 53.97 s and used 29,605,703 bytes including the input and final report.

Rigidbody coverage fell from 3,786 to 775 pages. The three-type union rose from 3,786 to 3,788 pages. This supports grouping by type even with heavy contact work. The timing alone cannot tell us which memory accesses improved. Next, [compare G with A on the original contact-free inputs](testing.md#p4b-3j-contact-free-confirmation).

### P4b-3i results

**First review.** The original download in `build/physics-handoffs/P4b-3i/` applied cleanly in scratch. Both extended contract tests passed locally against A and G. The [rejected grouped identity assignment](#p4b-2f-results) failed the fresh passive trigger check as intended. Three negative controls under `build/physics-p4b-3i-review/` exposed gaps.

- Reactivating one losing endpoint after the second replacement still passed. Comparing two pairwise ANDs only requires one incomplete pair. Check each of the four active flags on every history.
- Duplicating the third passive callback in place of the fourth on the second replacement still passed. Check the exact directed callback multiset before comparing the mutating prefix. Allow either pair to lead on the second replacement.
- Changing the original loader to decode unknown shapes as boxes still passed. The handcrafted invalid shape record also lacked box dimensions, and any exception satisfied the test. Start with a complete valid record, corrupt one field at a time and check the expected diagnostic. Distinguish duplicate slots rejected before allocation from a bad width rejected after partial construction.

**Accept revision 2 with one correction.** Local scratch verification in `build/physics-p4b-3i-rev2-review/` passed both contract tests on A and G. Revision 2 caught all four faults including grouped identities. A fifth mutation replaced the missing collider type diagnostic with an unrelated exception. The test still passed because the scene path included the expected text `colliderType`. Using `invalid-component.scene` for every malformed case removed the false match. The corrected I/O test passed A and G and rejected that mutation. The [integration handoff](implementation.md#current-assignment) preserves both original submissions.

### P4b-3j results

**G retained the contact-free gains.** The [matched A/G comparison](testing.md#p4b-3j-contact-free-confirmation) reused the serialized 16,384-body inputs. Only the fixture labels and argument parsing changed from P4b-3e. Each arm column averages 16 process metrics. Differences are medians of eight block comparisons.

| Complete step | A (µs) | G (µs) | Median block Δ | Faster blocks | Faster adjacent pairs |
|---|---:|---:|---:|---:|---:|
| Clusters mean | 986.5 | 846.0 | −16.65% | 8/8 | 16/16 |
| Clusters p95 | 3,325.3 | 2,965.2 | −10.56% | 8/8 | 14/16 |
| Lanes mean | 579.2 | 512.5 | −10.79% | 7/8 | 14/16 |
| Lanes p95 | 1,557.2 | 1,475.5 | −7.50% | 6/8 | 11/16 |

Mean savings at the block median were 157.1 µs in clusters and 57.6 µs in lanes. Excluding reversals gave −17.03% and −11.03%. Lane block 5 regressed 3.50% in mean and 20.35% in p95. Keep it in the results. Both orders favored G overall. Separate captures cannot rank G against C.

Independent review of `build/physics-reports/P4b-3j/` checked nine hashes, shared fixture linkage, schedule, recorded host settings, 64 runs and 24,576 samples. All 16 counter series, identities, registration, fallback camera and final digests matched P4b-3e for each workload. Rigidbody coverage was 577 pages in both G scenes, down from 2,625 and 2,817. The capture took 44.31 s and used 1,836,310 bytes. Loading and teardown were excluded.

### P4b-3k results

**Accept G for integration.** The [loading control](testing.md#p4b-3k-loading-and-peak-rss) compared original A and simplified G on one cache-primed serialized file with 16,384 clustered bodies. Each fresh process loaded it three times without intervening simulation. Arm columns average 16 process values. Changes are medians of eight within-block comparisons.

| Load | A (ms) | G (ms) | Median Δ (ms) | Median Δ | Faster blocks | Cumulative peak RSS Δ |
|---|---:|---:|---:|---:|---:|---:|
| Initial | 191.47 | 183.20 | −6.10 | −3.15% | 6/8 | +680 KiB |
| First replacement | 164.39 | 164.54 | −1.53 | −0.89% | 4/8 | +172 KiB |
| Second replacement | 148.19 | 152.35 | +4.63 | +3.12% | 3/8 | +419 KiB |

The first replacement was split. The second was slower at the median in both orders, with a larger difference in the first half. Keep this regression visible. Summing the three calls per process before comparing blocks yields −0.35 ms (−0.06%, 4/8 faster), a descriptive check for this exact sequence. VmHWM measures the process high-water mark through each call. The simulation gains on [fresh clusters and lanes](#p4b-3j-results) and [active contacts](#p4b-3h-results) justify integration given the initial load savings and modest peak increase. Simulation after replacement and scenes without physics remain unmeasured.

Independent review of `build/physics-reports/P4b-3k/` checked eight hashes, shared fixture linkage, the schedule, 32 processes and 96 loads. Optimized verification and VmHWM readers had no direct allocation calls on the normal path. The per-history identities, registration, scene counts and final geometry and pair checkpoint matched P4b-3f-1. After the second replacement Rigidbody coverage fell from 2,624–2,627 to 576–578 pages. The capture took 17.99 s and used 225,634 bytes. Keep C and G sessions separate.

### P4b-3l results

**Keep G as the new local reference.** The four scene implementation files matched the measured G sources byte for byte. Both contract tests matched the [corrected patch](#p4b-3i-results). There is no public API or file format change. Only serialized scene loading groups allocations. Individual creation and template instantiation remain open research questions.

The Debug CTest log in `build/physics-test/` recorded 37/37 passes, including package smoke. Astra independently reran eight executables covering scene I/O, transitions, transition stress, script round trips, templates, callback mutation, object references and destruction. All eight passed. The [contact](#p4b-3h-results), [contact-free](#p4b-3j-results) and [loading](#p4b-3k-results) measurements still describe the accepted code. No new capture was run during integration.

### P4b-4 results

**Revise typed storage first. Hold the batch API.** Both Neon submissions recommended local timing. Independent review found an uncontrolled grid change in one and two publication failures in the other. Neither entered the engine. These are placement and correctness observations only.

The original experiments used `24e6751d` plus G and the corrected tests. All six affected files matched `9f2d677e` byte for byte. Both sets of `prototype.patch` and `verification.patch` under `neon_gdrive/from_gemini/p4b-4{a,b}/` applied in order to that Git base. Each isolated engine passed its new probe, `scene_io_contract_test` and `scene_transition_contract_test` locally. See `build/physics-p4b-4-review/` for the GCC 16.2 C++20 scratch build script, probe logs and `b/boundaries.cpp`. Local test builds used assertions, -O0 and disabled work probes. No local sanitizer run or benchmark capture.

#### P4b-4a procedural storage

The [typed pool experiment](../neon/tasks/p4b-4a.md) tracks allocation origin and pools procedural GameObjects and selected exact component types. Raw attachment and scene creation retain heap ownership. The local mixed probe counted distinct 4 KiB virtual pages occupied by whole objects.

| Population | GameObject | Rigidbody | Box | Circle | Union |
|---|---:|---:|---:|---:|---:|
| Fresh 1,024 | 71 | 41 | 39 | 33 | 173 |
| Remove 75%, add 512, leaving 768 | 70 | 40 | 39 | 33 | 172 |

Fresh forward strides matched object size for 99.4% of GameObjects and Rigidbodies and 99.2% of each collider type. After churn, 128 of 767 Rigidbody strides were forward by one slot and 426 were backward by one slot. In a separate 1,024-box test one survivor retained six empty blocks out of seven for each of GameObject, Rigidbody and BoxCollider (1,248 slots each). Removing the last survivor released all blocks.

The local release layout check kept GameObject, Rigidbody, BoxCollider and CircleCollider at 256, 136, 272 and 224 bytes. However, changing `src/core/slotpool.h` also changes storage used by grid maps and regular-cell bindings. AABB grew from 216 to 224 bytes, Grid from 720 to 736 and GameManager from 1,352 to 1,608. Keep shared physics pool code unchanged for the [next comparison](../neon/tasks/p4b-4a-rev2.md). Verify that component destructors see the original registry invalidation order.

#### P4b-4b explicit batches

The [batch experiment](../neon/tasks/p4b-4b.md) separated deferred registration from grouping. For 512 mixed objects, immediate creation occupied 140 union pages and 134 Rigidbody pages. Deferred interleaved creation used 110 and 109. Deferred grouped creation used 129 and 55, rising to 138 and 72 after 50% replacement. Grouping improves per-type concentration while touching more union pages than the interleaved batch. Immediate registration latches grid width 200 on the first collider. A sufficiently large first batch uses automatic sizing. Compare the two deferred paths to isolate grouping.

Two extra local probes exposed failures outside the supplied contract tests.

1. Create a parent in batch A and a child in B. A accepts `addRigidbody(child)` because `validateBatchTarget` checks staged state without proving membership. After `parent->addChild(child)` and `B.commit()`, the live child's parent still belongs to discardable A. The probe confirmed both lifecycles without dereferencing a freed pointer.
2. Create a named object at `(1e12f, 0)` with a 16 × 16 box. Commit registers the subtree, marks it committed and releases staging before `flushIfIdle()` rejects the grid projection. Lookup still returns the object and the next simulation frame throws again.

The [next batch experiment](../neon/tasks/p4b-4b-rev2.md) should keep staging private, validate against the actual grid before publication and demonstrate recovery. A production ownership redesign remains open.

### P4b-4 revision 2

**Time typed procedural storage in isolation. Keep both designs out of production pending review.** The two replacement submissions under `neon_gdrive/from_gemini/p4b-4{a,b}-rev2/` applied independently to `9f2d677e` in prototype then verification order. The engine at `c40f535d` is identical. Local GCC 16.2 C++20 assertion builds ran the probes and scene contracts under `build/physics-p4b-4-rev2-review/` with work probes off. No local sanitizer run or timing in this review.

#### Typed storage

The [isolated prototype](../neon/tasks/p4b-4a-rev2.md) leaves shared SlotPool and grid code intact. The four pools belong to GameManager. An internal mode selects heap or typed storage for live procedural creation of GameObject and exact Rigidbody, BoxCollider and CircleCollider types. Stored provenance controls destruction. Raw attachment, external subclasses and staged scene allocations remain heap-owned. Retirement erases object and component handles before invoking the object's component destructors. The candidate also clears each component pointer before destroying it. Check destructor observability before production adoption.

Release layout checks show AABB 216, GridCell 64, Grid 720, GameObject 256, Rigidbody 136, BoxCollider 272 and CircleCollider 224 bytes in both builds. GameManager grows from 1,352 to 1,552 bytes in both candidate modes. Debug AABB and Grid sizes include existing assertion bookkeeping. All eight local tests passed, covering mixed churn, scene I/O and transitions, callback mutation, destruction, public references, queued deletion and runtime templates.

| Local mixed probe | Union pages, heap → pool | Rigidbody pages, heap → pool |
|---|---:|---:|
| Fresh 1,024 | 264 → 180 | 257 → 42 |
| After 75% removal, 256 live | 197 → 174 | 173 → 39 |
| After 512 additions, 768 live | 250 → 178 | 239 → 41 |

These are whole-object 4 KiB virtual pages with heap first and pool second in one process. They say little about actual cache misses or timing. Fresh forward Rigidbody adjacency was 1,017/1,023. After replacement it was 128/767 forward and 426/767 backward. In the separate 1,024-box case, a single survivor kept 1,248 slots per type, six empty blocks out of seven per type and 828,672 bytes of slot storage across three types. All slot blocks were released on final removal. This is capacity, not RSS.

[Next timing protocol](testing.md#p4b-4c-typed-storage-timing) compares modes within one candidate binary. If the result is promising, require an unmodified baseline, contact and churn controls and a retention decision before integration. The [earlier order experiment](#p4b-1-results) showed that denser pages alone can accompany a slowdown.

#### Internal batches

The [revised descriptor builder](../neon/tasks/p4b-4b-rev2.md) prevents staged pointer escape and catches the original invalid active box before publication. The supplied contract and both scene tests passed locally. The deferred interleaved and grouped fixtures both reported width 171, 103 contacts and equal snapshots. The callback fixture matched 12 events and six survivors. In the larger fixture grouping reduced fresh Rigidbody pages from 185 to 63. Immediate idle construction latched width 200, so it is a separate comparison.

**The batch can still invalidate earlier pending work.** Local reproducer `b/pending.cpp` and output `b/pending.log` in the review directory exercise an initially unsized grid during Simulation. Queue 20 immediate 1 × 1 boxes with the first at x = 1e11 and the rest near the origin. Commit a batch of small nearby boxes and make no later mutations. Adding zero or 11 boxes succeeds. With 12 or 13, commit returns all objects and lookup finds the first new one, then the frame throws a grid projection error.

At 32 total colliders the width drops from 200 to 13. `Grid::validateBatchColliders` includes pending colliders in sizing but only checks the newly staged projections. The supplied test put the distant box inside the incoming batch, so it missed the reverse case. The real caller builds the container at idle before simulation. [Explore idle-only construction](../neon/tasks/p4b-4b-rev3.md) and remove speculative deferred validation. Hold timing and preserve ordinary runtime behavior.

### P4b-4c results

**Advance typed storage to a stock comparison. Park the separate batch builder.** No production code has changed. [P4b-4c](testing.md#p4b-4c-typed-storage-timing) compared ordinary procedural creation using the same candidate executable in heap mode H and typed mode P. The table shows complete-step times after setup at 65,536 bodies and six workers. Times average the 16 process metrics per mode. Changes are medians across eight balanced four-process blocks.

| Workload | Mean H → P, ms | Mean change | p95 H → P, ms | p95 change | Ordinary / refresh mean change, inferred |
|---|---:|---:|---:|---:|---:|
| Clusters | 10.056 → 6.806 | −32.36% | 22.495 → 15.804 | −29.75% | −32.93% / −31.27% |
| Lanes | 5.450 → 4.945 | −8.37% | 11.402 → 10.662 | −4.85% | −9.82% / −5.78% |

P was faster in 8/8 blocks and 16/16 adjacent pairs per scene for every metric shown. Even the least favorable adjacent mean changes were −28.71% and −3.64%. This supports a benefit within the candidate. The comparison does not measure the cost of changing the stock engine, initial creation, teardown, contacts or churn. It does not identify a particular cache or TLB mechanism.

Astra reconstructed the scratch engine from `9f2d677e`, the [revision 2](#p4b-4-revision-2) prototype and recorded selector. The engine matched byte for byte. Independent checks covered the patch and runner hashes, mode logs, order, affinity commands, recorded governors, Release eligibility, 24,576 positive samples, boundaries, physical states and 16 counter series against C1a. Counters matched four cycles of P5 diagnostics, allowing the 320/64 split. See `build/physics-reports/P4b-4c/` (243.768 s, 2,170,986 bytes at review) and `build/physics-p4b-4c-review/audit.py`. The [next control](testing.md#p4b-4d-stock-and-workload-controls) compares P with a clean stock build.

#### Retention and destruction

Keep the simple release-when-empty policy for this experiment. In the [standalone retention model](../neon/tasks/p4b-4a-retention.md), one remaining box kept 828,672 bytes of slots. Keeping at most one spare empty block per type cut this to 191,232 or 339,968 bytes depending on survivor placement. One survivor per block pinned all 828,672 bytes in every policy. These are model capacities. They exclude allocator overhead and do not measure resident memory. Reconsider empty-block reclamation if actual workloads retain excessive capacity after large population drops. Avoid adding lookup and reclamation work to every deletion on this evidence alone.

The model passed local AddressSanitizer and UndefinedBehaviorSanitizer checks. LeakSanitizer could not complete in the sandbox. See `build/physics-p4b-4c-review/retention-asan.log`. The independent `slot.cpp` probe stored a script on a live object and destroyed the owner. Both stock and candidate exposed the script during `Behavior::onDestroy()`. During the C++ behavior destructor, stock still returned the script while the candidate returned null. The stock deletion loop can also leave pointers to earlier destroyed siblings in the array. The probe did not dereference those pointers. Prefer clearing slots before destruction while preserving the callback phase. [Verify this contract independently](../neon/tasks/p4b-4-teardown.md) across live and staged ownership before integration.

#### Idle batch revision 3

[Revision 3](../neon/tasks/p4b-4b-rev3.md) rejects Simulation before staging, including the 20 pending plus 12 incoming reproducer. It passed the local batch test with the actual container caller enabled (24 boxes and 24 circles) and both scene contracts. The 1,004-object deferred fixture matched width 171, 103 contacts and snapshots between modes. The callback probe matched 12 events and six survivors. Grouping reduced fresh Rigidbody pages from 183 to 62. Immediate idle construction selected width 200.

The alternate prototype adds 461 lines across ten implementation files and another creation path for one benchmark caller. It changes publication and initial grid sizing compared with ordinary creation. Prioritize the general procedural path. Reopen the batch design if a real caller needs a bulk publication boundary or typed storage fails in a case the builder can address. No batch timing was run.

### P4b-4d results

**Advance typed storage to implementation review.** The [stock comparison](testing.md#p4b-4d-stock-and-workload-controls) used clean `9f2d677e` (S) and the preserved [P4b-4c](#p4b-4c-results) revision 2 runner in typed mode (P). Both used the default allocator and six workers. Each time is the average of eight process means. Percentages are median changes across four balanced blocks, calculated independently for process means and nearest-rank p95.

| Workload | Stock → pool, ms | Mean change | p95 change | Range of block mean changes |
|---|---:|---:|---:|---:|
| Clusters | 10.763 → 7.392 | −31.15% | −28.60% | −33.61% to −29.14% |
| Lanes | 5.736 → 5.202 | −9.12% | −7.41% | −11.61% to −7.22% |
| Churn | 7.413 → 6.455 | −12.22% | −14.77% | −16.77% to −10.16% |
| Many pyramids | 12.535 → 10.288 | −17.58% | −18.84% | −25.52% to −11.00% |

The three broad-phase workloads used 65,536 bodies. The churn hook replaced 655 bodies per measured step, including creation and retirement within the complete-step boundary. Many pyramids exercised 22,000 dynamic bodies and 20 static floors. No scene regressed. P won 16/16 blocks and 32/32 adjacent pairs for both means and p95. These are repeated observations on one host. Initial population setup, isolated allocation cost, retained capacity and template-heavy workloads are separate questions.

Both arms sped up during this session. The observed shift between zero-based processes 33 and 34 falls between adjacent pairs. Splitting there for sensitivity, median paired mean changes before and after were −30.75% and −31.01% for clusters, −9.31% and −7.22% for lanes, −15.40% and −9.73% for churn, and −18.05% and −20.70% for many pyramids. Every leave-one-block-out median remained favorable. The direction is consistent, with greater uncertainty in the exact contact-heavy gain. The data do not isolate a hardware cause or measure a specific solver optimization.

Astra verified stock checkout and preserved candidate sources, executable hashes, recorded mode and order, affinity commands, governors, build flags, schema eligibility and all 20,352 positive samples. All 16 counter series, settings and available physical states matched their C1a or C1c references. See `build/physics-reports/P4b-4d/` (216.083 s, 1,910,828 bytes at review) and `build/physics-p4b-4d-review/audit.py`. Preserve both runners. The candidate remains experimental. Review [ownership](../neon/tasks/p4b-4-storage-design.md) and [teardown](../neon/tasks/p4b-4-teardown.md) together, then validate the actual implementation against stock.

### P4b-4e review

**Advance one combined candidate to validation.** The [storage design](../neon/tasks/p4b-4-storage-design.md) and [teardown](../neon/tasks/p4b-4-teardown.md) submissions applied separately to `9f2d677e`. They conflict in `gameobject.cpp` and in the meaning of component lookup during C++ destruction. The [review patch](../neon/inputs/p4b-4e.patch) incorporates the following decisions. See the [local results](#p4b-4e-results).

- Preserve the original callback order. For whole-object retirement, `onDestroy()` still sees the attached components. Erase handles before component destruction. Detach **all** component slots before the first C++ component destructor runs, including for staged objects. The storage submission expected a later Sprite slot to remain visible. That would make destructor lookup depend on the component enum order. Both script behavior lists are emptied before deleting either list's members.
- Standalone removal leaves the owner's other slots intact. Replacement exposes the new slot before the old component dies, including during staging. These lookup rules affect destructors. They do not guarantee access through saved raw sibling pointers or hierarchy links.
- A separate local probe found that a behavior destructor could create a live object while the runtime iterated retirement queues. The same attempt in `onDestroy()` was rejected. Extend the existing destruction phase through runtime reclamation, including the path with no retiring scripts. A forbidden structural mutation throws `std::logic_error`. A C++ destructor must not let an exception escape. This guard covers runtime retirement and does not establish a global prohibition on edits during unrelated staged cleanup.
- Centralize allocation provenance and release in runtime-owned `ProceduralStorage`. Only ordinary GameObjects and the three exact live typed component paths use the pools. Keep heap ownership for staged allocations, raw attachments and external subclasses. A custom deleter on `std::unique_ptr` owns a newly constructed object up to the existing transfer point. Use a private GameObject helper for attachment. Remove the selector, public manager getter and hand-written ownership wrapper.
- Use the existing `ChunkedSlotPool` without editing it or its grid users. Each typed pool wraps a single active union member so the private GameObject constructor and destructor remain accessible and the entry has the object's size and alignment. Keep block growth 32 to 256, LIFO reuse and release after the last live entry retires. A local release layout probe reported GameObject 256, Rigidbody 136, BoxCollider 272, CircleCollider 224, AABB 216, GridCell 64, Grid 720 and GameManager 1,608 bytes. The measured P4b-4c runner used a different pool implementation and a 1,552-byte manager. Its timing results cannot be assigned to this revision.

**Evidence.** In `build/physics-p4b-4e-review/`, `check.log` records eight checks on storage and three on teardown. The initial merge and shared-pool revision each passed nine focused checks. The new regression in `negative-guard.log` failed before extending the phase. In `guard.log` the guarded probe left zero newly created objects and all nine checks passed. These cover procedural storage, destruction, templates, scene I/O and transitions, callback mutation, queued deletion, references and the grid oracle with one and six effective workers. These were GCC assertion builds using existing dependencies. The local verification patch removes brittle release size and inter-block address requirements, isolates temporary directories, and reconciles the Sprite assertion. Both patches applied in order and reproduced the tested source tree exactly. Preserve the original submissions. See the [next validation](testing.md#p4b-4e-combined-candidate) for what remains.

### P4b-4e results

**Passed the performance gate and subsequent [lifecycle review](#p4b-4e-audit-review-and-local-integration).** The [combined candidate](#p4b-4e-review) E retained the gains over stock S under the [prescribed comparison](testing.md#p4b-4e-combined-candidate). Both used the default allocator, six workers and no mode selector. Each time averages eight process means. Percentages are medians of four balanced block changes for complete-step means and nearest-rank p95. The broad-phase workloads used 65,536 bodies. Many pyramids used 22,000 dynamic bodies and 20 floors.

| Workload | Stock → E, ms | Mean change | p95 change | Mean changes in block order |
|---|---:|---:|---:|---|
| Clusters | 10.855 → 7.032 | −35.06% | −33.74% | −37.48%, −32.64%, −30.36%, −39.55% |
| Lanes | 5.997 → 5.323 | −10.39% | −7.44% | −10.76%, −14.99%, −10.01%, −9.49% |
| Churn | 7.475 → 6.613 | −12.00% | −12.72% | −5.79%, −16.04%, −13.57%, −10.43% |
| Many pyramids | 11.614 → 9.876 | −14.66% | −14.35% | −13.92%, −15.41%, −9.72%, −19.94% |

E won 16/16 blocks and 31/32 adjacent pairs on each metric. Both arms slowed in the second half. The first pair of the third pyramids block went against E by 1.21% on mean and 8.68% on p95. Keeping every run, median adjacent mean changes in pyramids were −17.42% with S first and −10.48% with E first. Every leave-one-block-out result favored E. The exact gain is sensitive to process order. The inferred ordinary and refresh medians both improved in clusters (−35.67%, −34.00%) and lanes (−11.86%, −7.40%). These observations include 655 replacements per step in churn. They do not isolate initial creation cost, sparse retention, template-heavy play or a hardware cause. P4b-4d was a separate session with a different implementation.

**Where the time goes after pooling.** In each of the eight timer-off E processes per scene, all 20 slowest steps out of 384 fell on inferred refreshes, including the nearest-rank p95. The 64 refreshes accounted for 33.91% of total lane time and 37.19% of cluster time across the eight processes. Ordinary steps still took most of the total time. Mean ordinary and refresh times were 4.221 and 10.832 ms in lanes and 5.300 and 15.689 ms in clusters. These labels use the [96-step replacement schedule](#p5-profile-65k-results) repeated four times after verifying all 16 counter series. A new phase profile can check the labels directly and distinguish the costs within each group.

Astra verified both patch hashes, the scratch test sources, both runner hashes and source manifests, the eight changed implementation files, schedule, affinity commands, governor samples and timing eligibility. All 20,352 samples were positive. The 16 counter series and available boundary states matched C1a or C1c for every process. See `build/physics-reports/P4b-4e/` (216.012 s, 1,906,090 bytes at review) and `build/physics-p4b-4e-review/audit.py`. Preserve S and E.

**Correctness.** Helium passed 37 Debug tests including the one- and six-worker grid oracle, the new storage test and the extended destruction contract. Astra ran the excluded package smoke test separately. Installed, relocated and source consumers passed, bringing coverage to 38/38 registered tests across both runs. See `build/physics-p4b-4e-review/package-smoke.log`. Six Release benchmark contracts passed.

**Sanitizers.** The storage test passed unsuppressed under ASan/UBSan with leak detection. The ten audio-enabled tests reported leaks through SDL_mixer's FluidSynth loader. All eleven passed with only `leak:LoadModule_fluidsynth` suppressed. The logs total 268 suppressed allocations and 13,400 bytes, correcting the report's arithmetic. A standalone control linked to the same sanitized SDL libraries passed with SDL audio alone. Adding one `MIX_Init()` / `MIX_Quit()` cycle reproduced four allocations totaling 200 bytes without Platformator. Track this separately as a dependency issue. See `build/physics-p4b-4e-logs/` and `build/physics-p4b-4e-review/mixer-control.c`.

### P4b-4f results

**Accept Helium's [test revision](testing.md#p4b-4f-pooled-replacement) unchanged.** Apply `build/physics-handoffs/P4b-4f/verification.patch` (SHA-256 `60a1240172f249b2b06f2d63704036618d6e689730e798f3d1bd15407db4f86d`) directly after the P4b-4e implementation on `9f2d677e`. It replaces the entire P4b-4e test patch. Both inputs passed strict application checks. The resulting engine tree matched Helium's byte for byte. Only `procedural_storage_design_test.cpp` changed from the earlier tested tree.

The new case replaces a live pooled BoxCollider while idle. The survivor's exit callback sees the new slot and expired old handle, then throws. The caller catches that exact exception. The replacement stays registered, makes a new contact and emits one more exit on removal. The existing destruction contract covers the heap-backed script exception and the removed callback checks.

Astra rebuilt both tests against the preserved P4b-4e libraries. Storage and destruction passed in Debug and under ASan/UBSan with leak detection. Storage ran unsuppressed. Destruction used only the FluidSynth suppression (28 allocations, 1,400 bytes). Moving `release()` after `finishAttachment` let stack unwinding destroy the installed collider. UBSan caught the invalid downcast on the first post-throw lookup at test line 279. See `build/physics-p4b-4f-review/` for the commands, Debug logs, `asan/*-lsan.log` and `asan/mutant.log`.

### P4b-4e audit review and local integration

**Published in `fcfabb3b`.** Reapplying P4b-4e and then the P4b-4f verification patch to `9f2d677e` reproduced the committed engine tree exactly. Both independent Neon audits (`neon_gdrive/from_gemini/p4b-4e-storage-audit/` and `p4b-4e-retirement-audit/`) returned **Go** and passed local verification against the preserved P4b-4e Release, Debug and ASan/UBSan libraries (`build/physics-p4b-4e-audits/`).

- **Storage audit.** Verified C++20 `[basic.compound]/4.2` union pointer-interconvertibility for `ProceduralStorage::Pool<T>::Entry`, all exact `Rigidbody`/`BoxCollider`/`CircleCollider` constructors, external subclass heap fallback, raw attachments, mixed scene/template ownership, failed construction rollback, post-transfer throws, stale handle generations across LIFO slot reuse, unchanged grid/object Release layouts (`AABB` 216, `GridCell` 64, `Grid` 720, `BaseObject` 40, `GameObject` 256, `Rigidbody` 136, `BoxCollider` 272, `CircleCollider` 224, `GameManager` 1,608 bytes) and full block release on final-survivor retirement (`11/11` pinned blocks freed, `0` remaining). All eight engine `delete` sites were checked directly. Five ranked observations in the report are non-blocking polish notes. Its prose drifted on several internal symbol names and described the alternating 150/150 box/circle split as 250/50, while `probe.cpp` itself compiled and ran against the exact patch.
- **Retirement audit.** Passed `71/71` checks in Debug and ASan/UBSan across whole-object retirement, non-script component destructors (`hasRetiringScripts == false`), standalone removal, live/staged replacement, same-step remove+destroy, `clearScene`, `shutdown`, failed staging and template rollback/unload. Confirmed with a stock comparison and mutation kill that hoisting `PhaseGuard` into `GameManager::drainRetirements()` closes a pre-existing reentrancy bug where `~Behavior()` could queue `pendingSceneRequest` during `deleteRetiredEntities()`.
- **Intentional C++ destructor behavior and scope boundaries.** `onDestroy()` preserves attached component lookup on whole-object retirement and remains the sole supported teardown hook. During C++ component/behavior destructors on whole-object teardown, all seven component slots are detached (`nullptr`) and `ScriptComponent` active/pending lists are empty; runtime structural mutations remain blocked through reclamation (`std::logic_error`). Two pre-existing limitations remain explicitly unsupported rather than widening P4b-4e: (1) bulk teardown paths (`clearScene`, `loadScene`, `shutdown`, `~SceneBuildContext`, `~TemplateResource`) destroy objects in vector order without unlinking `parent`/`children` first, so cross-object hierarchy traversal in C++ destructors is unsupported; (2) mutating a dying `Staged` owner inside its own C++ destructor is unsupported — because `detachComponents()` clears all seven slots up front, attaching a `Sprite` (index 6) during staged `~GameObject()` now leaks just as earlier slots (`0..5`) already leaked on stock (reproduced in `build/physics-p4b-4e-audits/staged.cpp`).
- **Local integration and ABI.** Applied `docs/neon/inputs/p4b-4e.patch` (SHA-256 `9a0f97318254915cee7c4b1f967964bc841f163ece905af24edc74db91fcb14b`) and `build/physics-handoffs/P4b-4f/verification.patch` (SHA-256 `60a1240172f249b2b06f2d63704036618d6e689730e798f3d1bd15407db4f86d`) unchanged to the working tree. All eight production files match the timed `build/physics-p4b-4e-src/` tree and all four test files match `build/physics-p4b-4f-review/` byte for byte. Public API is unchanged; `BaseObject` adds `StorageOrigin` in existing padding and `GameObject` adds private pooled attachment helpers, so ABI consumers require a matching rebuild. Full Debug CTest in `build/physics-test` passed **38/38** (`100%`), including `platformator_procedural_storage_design_test`, `platformator_destruction_contract_test`, all 13 physics tests and `platformator_package_smoke`. The measured E runner used `build/physics-p4b-4e-release-src/`. Its production files match the commit byte for byte. Of the 192 benchmark fingerprint inputs, only `engine/tests/CMakeLists.txt` changed between E (`2820077d`) and the integrated diagnostic build (`026d1d01`).

### Post-P4b-4e profile

**Use this profile to choose experiments.** The Release diagnostic build at `fcfabb3b` passed the three selected benchmark tests. The runner SHA-256 starts with `f162421e70de`. The 12 commands in `build/physics-reports/P5-profile-p4b4e/runs.jsonl` used six workers pinned to CPUs 0,2,4,6,8,10. The capture took 13.94 s with 514,208 bytes including the final report and analysis. Each row averages three processes in milliseconds per complete step with phase timers on and work probes off. Geometry combines preparation and publication.

| Workload | Step | Movement | Geometry | Pair queue | Structure | Cells | Witness reduction | Collision resolution |
|---|---:|---:|---:|---:|---:|---:|---:|---:|
| Lanes | 5.144 | 1.522 | 1.467 | 0.528 | 0.684 | 0.193 | <0.001 | <0.001 |
| Clusters | 6.947 | 1.780 | 1.145 | 1.212 | 0.385 | 0.819 | 0.490 | <0.001 |
| Churn | 6.784 | 1.683 | 1.629 | 0.582 | 0.994 | 0.286 | 0.001 | <0.001 |
| Many pyramids | 9.834 | 0.470 | 0.310 | 0.748 | <0.001 | 0 | 0 | 7.638 |

**Checks.** All 1,224 steps passed schema validation. Each process matched the corresponding [E run](#p4b-4e-results) on workload parameters, initial state and physical invariants. The 65,536-body scenes used 48 warmup and 96 measured steps at 120 Hz. All 16 counter series and the replacement schedules for lanes and clusters matched [P5-profile-65k](#p5-profile-65k-results). Repeating the counters four times matched E. Churn matched all 16 series in `P4L-0/broad_phase_churn-run.json` with the same warmup. E used 144 warmup steps, shifting the [rotating replacement set](../../engine/src/benchmark/broadphaseworkload.h) by 62,880 slots. Only the occupied-cell sequence differed. Churn had two broad-phase passes per step. Many pyramids used 5 warmup and 120 measured steps at 60 Hz and matched all 16 E series. Use paired timer-off runs for performance decisions. Changes since P5c span multiple revisions and sessions.

**Throughput.** In each lane and cluster process, 80 ordinary steps averaged 4.002 and 5.157 ms respectively. Geometry took 35.45% and 21.50% of those steps. Pair queueing took 0.519 and 1.206 ms. The [zero-candidate shortcut](implementation.md#p5b--pair-queue) applies to lanes and churn. Their queue timers include mandatory consumption of the immediate entries. The timer-off E assembly calls `Grid::adjacentPairs` for geometry edits and clears the queue index and dirty byte at offsets 112 and 118. The profile cannot separate the cost of these operations. Clusters had 86,016–92,160 candidates despite zero contacts. Many pyramids had 58,000 candidates. Their queue costs require separate study. Collision resolution took 77.67% of many pyramids and includes [island and participation work](../../engine/src/physics/physicssolver.cpp).

**Refresh spikes.** The 16 full refreshes per process averaged 10.854 ms in lanes and 15.893 ms in clusters. Structural work accounted for 4.101 ms of the 6.852 ms lane increase. Cluster cell work and witness reduction together accounted for 7.855 ms of the 10.735 ms increase. Pair queueing rose by just 0.053 and 0.033 ms respectively. Treat P5b-1 as a throughput experiment. Verify p95 separately.

### P5b-1 results

**Accept the serial shortcut with the [revised test](implementation.md#p5b--pair-queue).** In the runtime grid, first and last witnesses install and remove both adjacency entries. After cell changes commit, an empty candidate set permits skipping adjacency traversal. The shortcut still clears the index and dirty byte on every immediate collider, leaves the deferred prefix alone and returns to the usual queue truncation. The Release loop has both stores and no adjacency call. Keep the registration assertion. The segmented interval regression also inserts live colliders into a second local grid, so that fixture can have adjacency from a different grid.

The timer-off comparison in `build/physics-reports/P5b-1/` used `fcfabb3b` and the same code with only `grid.cpp` changed. The table shows the average of eight process means per arm and median changes across four balanced blocks. Each process measured 384 steps after 144 warmup steps at 120 Hz with 65,536 bodies and six workers.

| Scene | Stock → shortcut (ms) | Mean change | p95 change | Faster blocks by mean | Faster adjacent pairs by mean |
|---|---:|---:|---:|---:|---:|
| Lanes | 5.276 → 4.978 | −6.13% | −2.37% | 4/4 | 6/8 |
| Churn | 6.722 → 6.239 | −7.54% | −8.94% | 4/4 | 7/8 |
| Clusters | 7.020 → 6.950 | −0.79% | −0.81% | 2/4 | 6/8 |

The independent review verified both executables and source manifests, the rotated ABBA/BAAB/BAAB/ABBA schedule, affinity commands and all 18,432 samples across 48 runs. All 16 counter series and recorded boundary states matched the [pooled reference](#p4b-4e-results). Capture took 165.23 s and the final directory held 1,572,885 bytes. Load average rose from 6.14 to 8.79. Both block orientations favored the shortcut in lanes and churn. The cluster control kept candidates and split by order, so it establishes no speedup. Inferred ordinary lane means improved 8.21% and refresh means 2.05%. The lane p95 improved in three blocks. The remaining cost of clearing is unknown. Subtracting complete-step savings from a different session's queue timer cannot establish a parallelization budget.

**Test review.** The submitted fixture used 600 movers below the 1,024-entry pair threshold. Its 9-unit separation also exceeded the stationary 10-unit box's 1.25-unit padding. The replacement checks unchanged fat bounds across exit and reentry, repeated empty movement, first and final witnesses, callback counts and each mover's published position. The grid oracle passed on stock and the candidate at one and six workers. A scratch trace confirmed two 1,026-entry parallel passes and two 1,025-entry empty passes at six workers. Skipping consumption specifically at 1,025 entries failed on the first mover. Preserve the original patches and logs.

**Integration.** Commit `3ee3b126` matches the timed `grid.cpp` and corrected grid test byte for byte. The integrated Debug run passed all 13 physics tests. All 192 inputs in the preserved B runner's fingerprint match the published baseline.

### P5a-S review

**Advance the [prototype](../neon/tasks/p5a-s.md) to local timing.** Both patches from `neon_gdrive/from_gemini/p5a-s/` applied cleanly in order on the pinned `fcfabb3b` and on `3ee3b126`. The four production files preserve the preparation barrier and direct sync. New registrations and replacements prepare a range and fat bounds. Pending sync inside the envelope prepares only a range. Publication checks the sync flag after publishing geometry, so a simultaneous filter edit uses a newly projected range when required. A filter edit alone uses the current range.

The local GCC 16.2 Release objects for Collider and Grid compiled with phase timings off and on. The ordinary path advances by 60 bytes and skips the 32-byte structural element when registration, fat bounds and filters are unchanged and no sync is pending. The vector headers are still accessed. At 65,536 entries the ordinary array spans 3.75 MiB and the structural array adds 2 MiB. Total logical capacity per entry remains 92 bytes. The additional vector changes internal Grid layout. A paired comparison will measure range selection and layout together.

**Independent verification.** See `build/physics-p5a-s-review.k2JRmr/`. The new grid test passed against both stock versions and both patched versions. The pinned candidate also passed geometry, raycast and scene I/O. With P5b-1 present, all 13 Debug physics tests and the scene I/O contract passed in scratch. The initial standalone scene I/O runs lacked the fixture assets. Both passed after copying the standard fixture directory. The tests patch SHA-256 is `bf15235eae1a7b420e633589d0461b432aca99af72556e89eb97da07ab40e4d4`.

The cloud host allowed two workers. The returned test prints its expected parallel path and chunk count. A separate local trace inside the actual grid dispatch verified three 576-entry batches with six effective workers, each preparing and publishing nine 64-entry ranges. The new fixture alone caught all three mutations on the combined base. Sampling the sync flag too early failed step 1 on A's range. Unconditional structural range reads lost B–W witnesses in step 2. Giving filter edits priority over fresh ranges failed step 3 on B's range. No mutations or tracing belong in timed builds.

### P5a-S results

**Accept P5a-S for integration on `3ee3b126`.** The [paired timing capture](testing.md#p5a-s-timing) in `build/physics-reports/P5a-S/` compared reused `3ee3b126` (A, `build/physics-p5b-1/release-B/platformator_benchmark_runner`, SHA-256 `3cfba71d...`, `source_sha256` `363feb7c...`) with `3ee3b126` plus `neon_gdrive/from_gemini/p5a-s/implementation.patch` (B, `build/physics-p5a-s/release-B/platformator_benchmark_runner`, SHA-256 `3973cf27...`, `source_sha256` `c32b31ea...`), keeping P5b-1 in both arms. Each arm averaged eight process means across four rotated `ABBA, BAAB, BAAB, ABBA` blocks on six workers (CPUs `0,2,4,6,8,10`, `performance`, timers and probes off).

| Workload | Mean A → B (ms) | Median block Δ mean | Faster blocks / pairs | p95 A → B (ms) | Median block Δ p95 | ABBA / BAAB mean | LOBO mean range |
|---|---:|---:|---:|---:|---:|---:|---:|
| Lanes | 5.042 → 4.696 | −5.62% (−269.7 µs) | 4/4 · 8/8 | 11.124 → 10.732 | −1.13% | −3.60% / −9.24% | [−5.68%, −5.57%] |
| Clusters | 6.982 → 6.777 | −2.45% (−174.8 µs) | 4/4 · 6/8 | 16.063 → 16.137 | +1.78% | −2.45% / −3.48% | [−2.62%, −2.28%] |
| Churn | 6.097 → 6.082 | −1.04% (−62.9 µs) | 3/4 · 5/8 | 7.159 → 7.931 | +3.30% | −1.04% / +0.68% | [−1.83%, −0.26%] |
| Many pyramids | 10.324 → 10.514 | +0.47% (+52.7 µs) | 0/4 · 4/8 | 12.574 → 12.767 | +0.79% | +0.33% / +3.32% | [+0.29%, +0.65%] |

Independent audit verified both executables, four changed production files (`collider.h`, `collider.cpp`, `grid.h`, `grid.cpp`), affinity, governors, budget (181.84 s, 1,849,677 bytes), and all 20,352 positive samples across 64 runs. All 16 counter series, resolved parameters, boundary states and `scene_start_state` matched `build/physics-reports/P4b-4e/<scenario>-b0-s1-E.json`. All four cycles in lanes and clusters matched `P5-profile-p4b4e`, giving inferred ordinary/refresh medians of **−7.12% / −2.89%** in lanes and **−4.27% / +0.46%** in clusters. Host load rose `4.67 → 7.84` with a Block 1 transient (`many_pyramids` +14.05% pair, `churn` +8.01% block); in the calm second half (Blocks 2–3), `many_pyramids` was flat (+0.29%, +0.01%) and `churn` favored B in 4/4 adjacent pairs (−6.65%, −1.83%). Cluster p95 leaned slightly slower (+1.78%, 1/4 blocks faster). Consistent 4/4-block gains across both orientations on lanes and clusters without a repeatable refresh, churn or contact penalty justify adoption.

**Integration.** Published in `fe2e7cf7`. All four production files match `build/physics-p5a-s/src-B/` byte for byte. All 13 Debug physics tests and `platformator_scene_io_contract_test` (14/14) passed in `build/physics-test`.

### P6 movement and sleep design review

**Prototype Option A (`P5c-2`: parallel isolated-body sleep) first; defer `MovePublishNs` batching and `P6-Lite`.** Web Neon's [design audit](../neon/tasks/p6-movement-design.md) (`neon_gdrive/from_gemini/p6-movement-design/report.md`) verified exact `3ee3b126` layouts and modeled cache-line traffic across pooled 256-slot blocks:

- **Option A — Parallel isolated-body sleep (`P5c-2`, Go).** `SleepNs` (~0.50–0.52 ms serial) streams 100% of the 8.50 MiB `Rigidbody` pool (`islandId` 60, `velocity` 64, `sleepTimer` 128 -> 2.125 lines/body) on one core after `PostSolve` evicts it from L1/L2. Parallelizing the isolated scan (`awakeDynamicBodies >= 1024`, `timeDelta >= 0.0`) with chunk-local sleeper lists merged into the existing `handle.slot` sort touches ~30 LOC across three internal files (`constants.h`, `physicssolvertypes.h`, `physicssleep.cpp`) with zero API/ABI change and a modeled ~0.33–0.40 ms ceiling on 65k lanes, clusters and churn. Guard `timeDelta >= 0.0` for parallel dispatch so negative/NaN direct calls keep serial `setSleepTimer` throw semantics.
- **Option B — `MovePublishNs` parallel index store (Defer).** `Collider::gridQueueIndex` (112) and `dirty` (118) share one 64 B line in 100% of pooled slots, so `MovePublishNs` (~0.55–0.63 ms) pays 65,536 cross-core RFOs. Keep deferred behind `P5c-2` and broad-phase SoA due to TBB barrier and cache-affinity variance.
- **Option C — P6 movement proxies (Defer partial proxies; evaluate alongside broad-phase SoA).** Partial movement proxies (`P6-Lite`) still pay ~4 lines/body of `GameObject` and `Collider` scatter unless broad-phase (`prepareGeometryRange`, `Grid`, `Raycast`) also reads dense proxies (`P6-Full`). Hand that broader question to [p6-broadphase-soa](../neon/tasks/p6-broadphase-soa.md).

### P5c-2 results

**Accept P5c-2 for integration.** The [paired timing capture](implementation.md#p5c-2--parallel-isolated-body-sleep) in `build/physics-reports/P5c-2/` compared reused `fe2e7cf7` (A, `build/physics-p5a-s/release-B/platformator_benchmark_runner`, SHA-256 `3973cf27...`, `source_sha256` `c32b31ea...`) with `fe2e7cf7` plus `build/physics-p5c-2/p5c-2-impl.patch` (B, `build/physics-p5c-2/release-B/platformator_benchmark_runner`, SHA-256 `bd127fa4...`, `source_sha256` `4c01faf6...`). Each arm averaged eight process means across four rotated `ABBA, BAAB, BAAB, ABBA` blocks on six workers (CPUs `0,2,4,6,8,10`, `performance`, timers and probes off; 65,536 bodies, 120 Hz, 144 warmup + 384 measured steps).

| Workload | Mean A → B (ms) | Ratio Δ mean | Median block Δ mean | Faster blocks / pairs | Median block Δ p95 | ABBA / BAAB mean | LOBO mean range |
|---|---:|---:|---:|---:|---:|---:|---:|
| Lanes | 4.914 → 4.639 | −5.60% (−275 µs) | −5.20% (−256 µs) | 4/4 · 7/8 | −1.86% | −5.91% / −5.20% | [−7.28%, −3.12%] |
| Churn | 6.298 → 6.060 | −3.77% (−237 µs) | −3.87% (−244 µs) | 4/4 · 6/8 | −4.24% | −2.67% / −4.81% | [−4.52%, −3.22%] |
| Clusters | 7.426 → 7.387 | −0.52% | −4.29% (−316 µs) | 3/4 · 6/8 | −2.11% | +3.30% / −4.47% | [−6.14%, −2.44%] |

Independent audit verified both executables, `src-B-release` diff parity against `p5c-2-impl.patch` (3 internal files: `constants.h`, `physicssolvertypes.h`, `physicssleep.cpp`; zero API/ABI change), affinity, governors, budget (163.58 s, 1,582,129 bytes), and all 18,432 timed samples across 48 runs. All 16 counter series, `initial_state`, and `physical_invariants` matched `build/physics-reports/P4b-4e/<scenario>-b0-s1-E.json` with zero mismatches. In lanes, both ordinary (**−7.35% / −276 µs**, 4/4 blocks, 8/8 pairs) and refresh (**−2.53% / −271 µs**) steps saved the expected ~275 µs from parallelizing the ~515 µs serial sleep pass. In clusters, clean blocks B0–B2 averaged `7.370 → 6.996 ms` (**−5.07% / −373 µs**, 3/3 blocks, 6/6 pairs); Block 3 hit a verified ~6-second external host contention burst (`loadavg 5.16 → 8.59`) spanning the final 96 steps of `b3-s1-B` (`8.90 → 11.61 ms`) through `b3-s2-B` (`10.35 → 7.63 ms`), with `b3-s3-A` immediately recovering to `7.29 ms`. Both `p5c-2-impl.patch` and `p5c-2-test.patch` apply cleanly (`--whitespace=error`) to `6fab3704`, and `platformator_physics_bookkeeping_test` passed in `build/physics-p5c-2/debug-build` (`0.44 s`), verifying 1-worker vs. 6-worker exact parity (sleep flags, timers, `awakeDynamicBodies` slot order) and negative `timeDelta` serial throw fallback.

### P5b-2 review

**Published in `75a226f3` alongside P5c-2.** Web Neon's diagnostic-only handoff (`neon_gdrive/from_gemini/p5b-2/`) splits `pair_queue_ns` into four nonoverlapping caller-thread child timers (`pair_queue_empty_ns`, `pair_queue_serial_ns`, `pair_queue_parallel_collect_ns`, `pair_queue_parallel_publish_ns`) and four deterministic counts (`pair_queue_empty_entries`, `pair_queue_serial_entries`, `pair_queue_parallel_entries`, `pair_queue_parallel_appended_pairs`), growing `grid_diagnostics` from 71 to 79 keys with schema version 7 and all 16 standard counters unchanged. Both `implementation.patch` and `tests.patch` applied cleanly (`--whitespace=error`) and preserved byte-identical timer-off Release `grid.cpp.o`.

### Post-P5c-2 diagnostic profile

Helium's integrated 12-process diagnostic capture (`build/physics-reports/P5c2-p5b2-profile/`, `0.55 MiB`, 6 workers, `PHASE_TIMINGS=ON`, `WORK_PROBES=OFF`; P5c-2 production files verified byte-identical to `build/physics-p5c-2/src-B-release/`) confirmed two decisive numbers:

| Workload | Step (ms) | Ordinary / Refresh (ms) | `sleep_ns` | `pair_queue_ns` | `empty_ns` | `parallel_collect_ns` | `parallel_publish_ns` | `cells_ns` (REF) | `structure_ns` (REF) | `reduce_apply_ns` (REF) |
|---|---:|---|---:|---:|---:|---:|---:|---:|---:|---:|
| Lanes (65k) | 4.885 | 3.598 / 11.320 | 0.285 | 0.307 | 0.306 | 0 | 0 | 1.352 | 4.452 | 0 |
| Clusters (65k) | 7.004 | 5.079 / 16.625 | 0.278 | 1.322 | 0 | **1.100 (83.2%)** | 0.221 (16.7%) | **5.170** | 2.520 | **2.307** |
| Churn (65k) | 6.520 | — | 0.314 | 0.340 | 0.339 | 0 | 0 | 0.306 (all) | 1.096 (all) | 0 |
| Many pyramids (22k) | 11.385 | — | 0 | 0.816 | 0 | **0.655 (80.3%)** | 0.160 (19.6%) | 0 | 0 | 0 |

- **80–83% of `pair_queue_ns` is parallel collection (`collectNarrowPhasePairs`), not publication** (`1.100 ms` vs. `0.221 ms` in clusters; `0.655 ms` vs. `0.160 ms` in `many_pyramids`). This directly validates `P6-BP1` (`GridProxySoA` + `CandidatePairSoA` direct scan).
- `sleep_ns` dropped by ~45% (`0.515 → 0.285 ms` in lanes, `0.504 → 0.278 ms` in clusters), matching the timer-off P5c-2 speedup.
- `pair_queue_empty_ns` still consumes `0.306 ms` in lanes and `0.339 ms` in churn (serial clearing of 65,536 `gridQueueIndex`/`dirty` bytes), noted for future follow-up.

### P4b-5 review

**Accept for local integration and sanitizer verification.** Web Neon's [pooled template instantiation](../neon/tasks/p4b-5-template-storage.md) handoff (`neon_gdrive/from_gemini/p4b-5-template-storage/`) pools `Template::instantiate()` clones of `GameObject`, exact `Rigidbody`, `BoxCollider`, and `CircleCollider` through `GameManager::proceduralStorage` while keeping cached `TemplateResource::objects` prototypes Heap-owned so `AssetStore` never pins pool blocks across `clearScene()`.

- **Production diff (5 internal files, +82/−10 lines, zero public header or ABI changes):** exposes `ProceduralStorage::Deleter` and `Owned<T>` (`proceduralstorage.h`), updates internal `GameManager::registerGameObjectSubtree` to take `std::span<ProceduralStorage::Owned<GameObject>>`, adds `cloneComponentIntoStorage` + `CloneContext` RAII `releaseEmptyPools()` in `template.cpp`, and routes non-heap staged component replacement/removal in `gameobject.cpp` through `proceduralStorage.destroy(comp)` while keeping detached/heap objects on raw `delete`. (Minor prose note: `report.md` stated `proceduralstorage.h` added `destroy(Component*)`, which already existed.)
- **Verification:** Both `implementation.patch` and `tests.patch` applied cleanly (`--whitespace=error`) to `75a226f3`. Cloned field order matches `Rigidbody::clone()`, `BoxCollider::clone()`, and `CircleCollider::clone()` (`*WithoutScale()` preserved). Passed cloud 6/6 Debug and 6/6 ASan+UBSan+LSan (killing all 3 negative mutations), plus local integration verification: `platformator_procedural_storage_design_test` passed unsuppressed under local ASan+UBSan+LSan (`build/physics-p4b-5-asan/`), `platformator_destruction_contract_test` and `platformator_runtime_template_test` passed with only the external `leak:LoadModule_fluidsynth` suppression, and Debug tests passed after tidying the pre-existing discarded `compClone.release()` warning in `template.cpp`.

### P6 broad-phase SoA and P5d refresh spike design reviews

Web Neon completed both [p6-broadphase-soa](../neon/tasks/p6-broadphase-soa.md) (`neon_gdrive/from_gemini/p6-broadphase-soa/report.md`) and [p5d-refresh-spike](../neon/tasks/p5d-refresh-spike.md) (`neon_gdrive/from_gemini/p5d-refresh-spike/report.md`). Both point to concrete, disjoint broad-phase wins that launch immediately as parallel prototypes:

- **Prototype `P6-BP1` ([proxy & candidate pair SoA](../neon/tasks/p6-bp1-proxy-pair-soa.md)).** Introduces persistent `GridProxySoA` using packed 16 B `Bounds4 {minX, maxX, minY, maxY}` (avoiding the 4× cache-line miss penalty of 4 separate float arrays on random pair gathers) plus `immediateGeomFlag`, paired with dense swap-removed `CandidatePairSoA` (`proxyA[]`, `proxyB[]`, `hasCollision[]`, `pairPtr[]`, ~0.79 MiB hot scan at 92k pairs). When `immediateCount * 4 >= candidateCount`, scans candidates directly in parallel — visiting each pair **once** instead of twice and cutting the ~34 MiB pointer chase in `collectNarrowPhasePairs` — while preserving the adjacency fallback for sparse motion. Projected: **−0.80 to −0.95 ms on clusters (−11–14%)** and **−0.40 to −0.50 ms on `many_pyramids` (−4–5%)**. Reject inline 128–176 B AoSoA `GridCell` bloat and bitset `ColliderChangeQueue`.
- **Prototype `P5d-MC` ([pooled `MediumCell` for 5–32 members](../neon/tasks/p5d-medium-cell.md)).** 100% of 65k cluster cells hold 5–28 members (`occ_33_plus = 0`), yet every `>= 5`-member cell currently allocates a full `AABB` + two `SegmentedIntervalList`s + chunks + maps (~4.5–6.0 KiB across ~10 heap allocations/cell, ~30–38 MiB total). A pooled ~392 B `MediumCell` (`Collider* members[32]` + `uint32_t overlapMask[32]`, keeping `GridCell` at 64 B) with stack-local SoA bounds and AVX2 8-wide overlap sweeps cuts cluster cell memory to ~2.5 MiB, eliminates intra-cell transient deltas, and projects cutting cluster refresh `cells_ns` from **4.92 ms → ~0.5–0.8 ms** (`>32` promotes to `AABB`).
- **Prototype `P5d-RA` ([`reduce_apply_ns` Tier A](../neon/tasks/p5d-reduce-tier-a.md)).** Surgical ~40–80 LOC pass fixing three measured inefficiencies in `mergePairWitnessDeltas` (`2.23 ms` on cluster refresh): move `ColliderPair::witnessCount` from Cache Line 2 (offset 144) to Cache Line 0, replace the `find` + `erase` double hash probe in `grid.cpp` with single-probe removal, fast-path `onCandidatePairRemoved` when `!hasCollision` to skip unneeded Rigidbody dereferences, and software-prefetch the next pair key. Projected: **−0.8 to −1.1 ms on cluster refresh**.
- **Prototype `P5d-1DSAP` ([1D-X-only `SegmentedIntervalList`](../neon/tasks/p5d-1d-sap.md)).** For `>32`-member dense cells that still use `AABB`, deletes `intervalListY` entirely (halving dense-cell chunk memory and shrinking `ColliderBinding` from 72 B to 48 B) and leverages `intervalListX`'s existing checkpointed `forEachOverlappingInterval()` whenever a synced collider's fat Y bounds change to catch Y-only overlap transitions without X swaps.
- **Queued next (`P5d-SG` — `ShardedCellMap<K=32>`).** Parallel hash-sharded cell map & staging to cut lane refresh `structure_ns` (`4.10 → ~1.1 ms`, pushing 65k lane refreshes below the 8.33 ms / 120 Hz budget). Sequence after `P5d-MC` to keep `Grid` diffs disjoint.
- **Parked (`p10-solver-profile`).** Only `implementation.patch` was present in `neon_gdrive/from_gemini/p10-solver-profile/` (`report.md` and `tests.patch` missing). It applies cleanly to `6fab3704` (11 solver child timers + 7 counts) but remains parked as a secondary track behind broad-phase SoA and refresh spikes.

### P5d and P6-BP1 prototype reviews

All four Web Neon prototypes (`p5d-medium-cell`, `p5d-reduce-tier-a`, `p6-bp1-proxy-pair-soa`, `p5d-1d-sap`) completed with full `report.md`, `implementation.patch`, and `tests.patch`, clean `git apply --check --whitespace=error` on `6fab3704`, passing cloud Debug/Release suites, disassembly verification, and 100% negative-control mutation kills:

1. **`P5d-MC` (`neon_gdrive/from_gemini/p5d-medium-cell/`, applies cleanly to `ac551141` — cleared for immediate local timing).** Preserves `sizeof(GridCell) == 64` bytes via an 8 B `StoragePtr` union + `StorageMode` enum; `MediumCell` is 392 B in a `Grid`-owned `ChunkedSlotPool<MediumCell, 32, 256>` declared before `cells`. Data-race freedom is guaranteed by serial pre-allocation into `scratch.mediumCellTransfer` before `tbb::parallel_for` and RAII-guarded serial post-release afterward. Release disassembly confirmed branchless 8-wide AVX2 (`vbroadcastss`, `vpbroadcastq`, `vcmple_oqps`, `vcmpge_oqps`, `vmovmskps`, 64-bit bidirectional mask filtering, `vzeroupper`). Passed 13/13 Debug + 13/13 Release + three-tier `raycast_test` parity + 3/3 mutation kills.
2. **`P5d-RA` (`neon_gdrive/from_gemini/p5d-reduce-tier-a/`, applies cleanly to `ac551141` — queued second for local timing).** Compact +123/−8 diff swapping `witnessCount` (CL2 → CL0 offset 44) with `islandContactIndex` (CL0 → CL2 offset 144) so `sizeof(ColliderPair)` stays 160 B and `cachedRbA`/`cachedRbB` stay on CL0. Adds single-probe `FlatHashTable::findSlotIndex` + `eraseSlot`/`extractSlot`, 2-instruction `!hasCollision` early return in `onCandidatePairRemoved` (`cmpb $0, 0x31(%rsi); je ret`) guarded by 5 Debug asserts, and `always_inline` `prefetcht0` (`PREFETCH_DIST = 8`) in `mergePairWitnessDeltas`. Passed 14/14 Debug + 15/15 Release + 2/2 mutation kills.
3. **`P6-BP1` (`neon_gdrive/from_gemini/p6-bp1-proxy-pair-soa/`, needs trivial 10-line P5b-2 rebase in `grid.cpp:850` — queued third for local timing).** Adds `GridProxySoA` (`alignas(16) Bounds4` 16 B, `colliders`, `immediateGeomFlag`) and dense swap-removed `CandidatePairSoA` (`proxyA`, `proxyB`, `hasCollision`, `pairs`; `ColliderPair` stays 160 B, `Collider` grows 216 → 224 B). Release disassembly confirmed branchless 128-bit SSE2 `overlapsBounds4` (`movaps`, `shufps`, `cmpleps`, `movmskps`, zero `ucomiss` jumps) and zero `Collider*`/`ColliderPair*` dereferences for unmoved or non-overlapping pairs. Passed 13/13 Debug + 13/13 Release + 3/3 benchmark contracts + 3/3 mutation kills. Local timing will include all four workloads (including lanes/churn controls for the +8 B `Collider` growth).
4. **`P5d-1DSAP` (`neon_gdrive/from_gemini/p5d-1d-sap/`, applies cleanly to `ac551141` — queued after `P5d-MC`).** Deletes `intervalListY` and `AxisRole` completely (net −22 LOC), shrinking `AABB` `224 → 176 B` (−21.4%) and `ColliderBinding` `72 → 48 B` (−33.3%) and halving dense `LocalSortArray` allocations/bulk sorts. Uses `intervalListX.forEachOverlappingInterval()` checkpoints on Y-dirty repairs (skipping horizontal-only movers completely). Passed 13/13 Debug + 13/13 Release + 64-body vertical stack stress test + 2/2 mutation kills.

### P5d-MC results

**Revise the pre-allocation guard before integrating (`P5d-MC-fix`).** Helium's 48-process timer-off comparison (`build/physics-reports/P5d-MC/`, `148.97 s`, `1.50 MiB`, 6 workers on CPUs `0,2,4,6,8,10`, `performance`, 0/48 counter/state mismatches against `P4b-4e`) compared clean `ac551141` (A, `35633b87...`) against `ac551141` + `p5d-medium-cell/implementation.patch` (B, `94af9ce8...`):

| Workload | Mean A → B (ms) | Ratio Δ mean | Median block Δ mean | Faster blocks / pairs | p95 A → B (ms) | Ratio Δ p95 | Ordinary / Refresh median Δ |
|---|---:|---:|---:|---:|---:|---:|---|
| Clusters | **7.061 → 5.572** | **−21.09% (−1,489 µs)** | **−20.11%** | **4/4 · 8/8** | **17.516 → 11.482** | **−34.45% (−6,034 µs)** | **−11.61% / −33.19% (−5.48 ms)** |
| Lanes | 4.512 → 4.597 | +1.90% (+86 µs) | −0.33% | 2/4 · 5/8 | 10.699 → 11.289 | +5.51% (+590 µs) | −2.07% / **+3.09% (+306 µs)** |
| Churn | 5.689 → 6.014 | **+5.71% (+325 µs)** | +6.30% | 0/4 · 1/8 | 6.868 → 7.438 | +8.29% (+569 µs) | — |

- **Cluster breakthrough:** At `5.572 ms` mean, Platformator now beats Box2D v3 (`5.978 ms`) on 65k clusters, cutting refresh spikes by **5.48 ms (−33.2%)** and ordinary steps by **595 µs (−11.6%)** from freeing ~32 MiB of `AABB` L3 footprint.
- **Root cause of churn (+325 µs) and lane-refresh (+306 µs) regression:** In `Grid::updateDirtyCells()`, the candidate ran two unconditional 40k-entry serial loops over `cellsWithOperations` before and after `parallel_for` even when zero `MediumCell`s exist, AND its pre-allocation test (`smallCount + collidersToAdd.size() > 4`) omitted `- collidersToRemove.size()`, falsely allocating and immediately destroying 392 B `MediumCell`s on every 3- or 4-member cell that swapped members in churn and lane refreshes.
- **Fix 1 (`P5d-MC-fix`) & Forensic Audit:** Moving the small-cell check to `queueColliderCellAdd` dropped churn from +5.71% to +0.73% (`build/physics-reports/P5d-MC-fix/`), but left +2.22% on lanes (+209 µs refresh). Inspecting `p5d-mc-fix.patch` and `objdump` exposed two concrete causes: (1) `hasMediumWork` checked `!mediumCheckIndices.empty()` *before* subtracting `rem`, so swapping 4-member lane cells still ran the 320 KiB transfer resize and 40k serial release scan; (2) inlining `Medium` flush/promotion into `GridCell::flushPendingOperations` grew its stack frame from `0x1a8` (424 B) to `0x2b8` (696 B).
- **Fix 2 (`P5d-MC-fix2`) — ACCEPTED for integration.** Filtering `mediumCheckIndices` *before* setting `hasMediumWork = (activeMediumCellCount != 0 || preallocatedCount != 0)` and outlining `Medium` paths via `noinline` shrank `flushPendingOperations`'s stack frame to **`0x198` (408 B — smaller than stock `0x1a8`)**. In the 48-process comparison (`build/physics-reports/P5d-MC-fix2/`, `137.63 s`, `1.50 MiB`, 0/48 counter/state mismatches, Arm A `35633b87...` vs. Arm B `0576216e...` from `build/physics-p5d-mc-fix2/p5d-mc-fix2.patch`):
  - **Clusters (65k):** `6.425 → 5.377 ms` (**−16.30% mean / −1,047 µs**, median **−16.32%**, **4/4 blocks, 8/8 pairs**; p95 `15.610 → 10.837 ms`, **−30.58% / −4,774 µs**, **4/4 blocks**; ordinary **−7.93%**, refresh **−29.57% / −4.48 ms**).
  - **Lanes (65k):** `4.149 → 4.120 ms` (**−0.68% / −28.4 µs**, **4/4 blocks faster**, ABBA −0.38%, BAAB −1.01%; p95 **−0.36%**, median **−1.31%**, 3/4 blocks; ordinary **−0.94%**, refresh **−0.33%**, 4/4 blocks). Both lane-refresh regressions are completely eliminated.
  - **Churn (65k):** `5.220 → 5.411 ms` (+3.68% overall; median block +2.51%; block deltas `+3.39%, +1.63%, +12.68%, −1.84%`; ABBA +0.78%, median p95 +0.42%). Runs `#27–#30` hit a ~1 ms host-load burst spanning churn B2; removing B2 leaves **+0.87%** (removing only the suspect pair leaves +2.23%). While host contention is plausible and 0 `MediumCell`s allocate in churn, revised Small-cell survivor processing changes removal work, so a small residual churn regression remains possible.

### P5d-RA results

**Accept `P5d-RA` for integration on top of `P5d-MC-fix2`.** Helium verified 4/4 byte-for-byte parity of `P5d-MC-fix2` in the working tree and ran a 48-process timer-off comparison (`build/physics-reports/P5d-RA/`, `139.91 s`, `1.50 MiB`, 0/48 counter/state mismatches against `P4b-4e`, reused Arm A `0576216e...` vs. Arm B `a9003efc...`):

| Workload | Mean A → B (ms) | Mean Δ | Median block Δ | Faster blocks / pairs | p95 A → B (ms) | Median p95 Δ | Refresh median Δ |
|---|---:|---:|---:|---:|---:|---:|---:|
| Clusters (65k) | 5.537 → 5.516 | −0.39% (−22 µs) | −0.35% | 2/4 · 3/8 | 11.253 → 11.064 | **−3.34%** (3/4 blocks) | **−3.20% (−361 µs, 3/4 blocks, 5/8 pairs)** |
| Churn (65k) | 5.856 → 5.854 | −0.04% (−2 µs) | −2.49% | **3/4 · 4/8** | 7.147 → 7.164 | **−3.35%** (3/4 blocks) | — |
| Lanes (65k) | 4.345 → 4.414 | +1.57% (+68 µs) | +1.26% | 2/4 · 4/8 | 10.331 → 10.449 | +1.53% | +1.36% (4/8 pairs) |

Because `P5d-MC-fix2` already eliminated intra-cell transient witness churn and freed ~32 MiB of `AABB` L3 footprint, `P5d-RA` delivers a **modest cluster refresh improvement** (**−3.20% / −361 µs**, −3.34% median p95, with ordinary clusters +0.69% and overall clusters −0.35%) in +123/−8 clean lines (object-relative offset-44 `witnessCount` — note 160 B slots alternate physical cache-line offsets — single-probe backward-shift erase, 2-insn `!hasCollision` fast return, `prefetcht0`). Forensic audit of lanes confirmed zero code touched on lanes' 0-candidate path and traced the +1.57% ratio to outlier run `#32` (`b2-s0-B = 4.735 ms` vs. `4.08–4.27 ms` elsewhere; excluding that pair flips lanes to **−0.34%**).

### P6-MG1 review-swarm findings

Web Neon's blind read-only `review-swarm` audit (`neon_gdrive/from_gemini/p6-mg1-review-swarm/report.md` on `docs/neon/inputs/p6-mg1.patch`, SHA-256 `692fe201...`) verified zero queue races, sound `fuseEmptyClear`, and 0-byte struct growth, and returned **Revise** after catching two P0 bugs and two P1 issues ([p6-mg1-rev2.md](../neon/tasks/p6-mg1-rev2.md)):

1. **P0-1 (silent rotation drop on non-isolated bodies):** `publishBodyMovement` used `if (translated) ... else if (rotated)`, skipping `ShapeOrRotation` when a parented/child-bearing body both translated and rotated inside fat bounds.
2. **P0-2 (cumulative float32 ULP drift & pointer-provenance UB):** `BoxCollider::translateShape(dx, dy)` drifted incrementally from SAT's exact `cachedWorldPosition`/`xAxis` and used cross-subobject `vertices[0].data() + 4`. Fix: compute tight bounds and `vertices[0..3]` directly from `center` + published `xAxis`/`publishedHalfWidth`/`publishedHalfHeight` (bit-exact with `ac551141`, zero drift, zero UB, deletes `translateShape`).
3. **P1-1 (`MovePublishChunk` false sharing & dead Release work):** Unaligned 80 B chunks caused false sharing (`alignas(64)` fixes it); 5 diagnostic counters ran in `PHASE_TIMINGS=OFF`; 585 KiB of dead `bodyChanges`/`fastColliders` writes remained on the fast path.
4. **P1-2 (`MoveVisAlreadyDirty` vs. `MoveVisSpriteLookups`):** Zero-sprite rendered frames misattributed lookups to `visAlreadyDirty`.

### P5d-SG results

**Accept `P5d-SG` (`ShardedCellMap<32>` parallel `structure_ns` + parallel `reclaim_ns`) for integration with 4 pre-merge fixes.** Helium verified 7/7 byte-for-byte parity of integrated `P5d-RA` (`build/physics-p5d-ra/src-B/`), composed `P5d-SG` cleanly onto `P5d-MC-fix2 + P5d-RA` (`build/physics-p5d-sg/p5d-sg-composed.patch`), passed 13/13 Debug + Release benchmark contracts, and ran a 48-process timer-off Release comparison (`build/physics-reports/P5d-SG/`, `136.75 s`, `1.56 MiB`, 0/48 counter/state mismatches against `P4b-4e`; Arm A `a9003efc...` vs. Arm B `72fdcd64...`):

| Workload | Median A → B (ms) | Median block Δ | Faster blocks / pairs | p95 A → B (ms) | Median p95 Δ | Ordinary Δ | Refresh Δ |
|---|---:|---:|---:|---:|---:|---:|---:|
| Lanes (65k) | 4.414 → **3.947** | **−10.75% (−474.7 µs)** | **4/4 · 8/8** | 10.50 → **7.70** | **−26.62%** (4/4) | **−2.22% (−73.2 µs, 4/4)** | **−24.44% (−2,444 µs, 4/4)** |
| Clusters (65k) | 5.558 → **5.405** | **−2.60% (−144.3 µs)** | **4/4 · 8/8** | 11.11 → **10.18** | **−8.39%** (4/4) | +0.09% (+4.0 µs, 2/4) | **−8.27% (−886 µs, 4/4)** |
| Churn (65k) | 5.895 → **5.344** | **−9.03% (−532.1 µs)** | **4/4 · 8/8** | 6.96 → **6.26** | **−9.95%** (4/4) | — | — |

Every single workload, block (12/12), pair (24/24), and p95 (12/12) improved cleanly — pushing 65k lanes below `4.0 ms` (`3.947 ms`) and slashing lane refresh spikes by nearly 2.5 ms (−24.44%).

**Adversarial audit (`p5d-sg-review-swarm` + composition audit):** Web Neon's blind read-only `review-swarm` (`neon_gdrive/from_gemini/p5d-sg-review-swarm/report.md` on `docs/neon/inputs/p5d-sharded-grid.patch`, SHA-256 `755c7d29...`) returned **Go** with **zero P0 blockers** on the standalone patch (Step A/B disjointness, C++20 `[intro.memory]/3` `cachedCells` race-freedom, serial-vs-parallel op determinism, and top-5-bit vs. low-bit hash independence all verified) and flagged three clean P1 improvements. Auditing `P2-2` against `P5d-MC-fix2` additionally caught one real **P0 composition race**:
1. **P0-composition (`MediumCell` parallel reclaim race):** Inside `reclaimEmptyCells()`'s `tbb::parallel_for`, `shardMap.eraseAndMaybeRecycle()` calls `GridCell::releaseStorage()`, which called `owner->destroyMediumCell()` (mutating shared `Grid::mediumCellPool` and `activeMediumCellCount` concurrently across shards). **Fix:** When `mc.count == 0` after Step 3 of `GridCell::flushMediumOperations()`, demote `Medium → Small` and hand `storage.medium` back via `mediumCellTransfer` so `ReleaseMediumTransfers` destroys it serially on the main thread; assert `!isMedium()` in `releaseDenseStorage()` and parallel `reclaimEmptyCells()`.
2. **P1-1 (`hasShardPendingEmpty`):** Track `bool hasShardPendingEmpty = false` so `ws.potentiallyEmptyCells` cannot be orphaned after an exception in `commitCellChanges()` followed by a serial flush, and include it in `hasPendingChanges()` / `applyImmediateChanges()`.
3. **P1-2 (O(1) cached `ShardedCellMap::totalSize`):** Maintain cached `totalSize` updated on serial mutations and via `refreshSize()` after Step B and parallel `reclaimEmptyCells()`, eliminating 32 cache-line reads per raycast in `visitRayCells()`.
4. **P1-3 (`blocked_range` linear shard walk in `updateDirtyCells`):** Replace per-cell `std::upper_bound` (`~46k` binary searches/refresh) with `tbb::blocked_range<size_t>` resolving `shardIdx` once per range and direct `(shardIdx, localIdx)` loops in serial and `PHASE_TIMINGS` passes.

All four fixes fold into `P5d-SG` integration alongside ASan/UBSan + multi-shard `MediumCell` empty-reclaim regression tests, followed immediately by `P6-BP1-rev2` composition and timing.

### P6-BP1 review-swarm findings

Web Neon's blind read-only `review-swarm` audit (`neon_gdrive/from_gemini/p6-bp1-review-swarm/report.md` on `docs/neon/inputs/p6-bp1.patch`, SHA-256 `2ffaa40c...`) verified zero data races / zero ABA bugs on normal paths and returned **Revise** with five concrete fixes before local timing ([p6-bp1-rev2.md](../neon/tasks/p6-bp1-rev2.md)):

1. **P0:** Rebase onto `ac551141` and instrument `queueNarrowPhasePairsDirect()` cleanly with `P5b-2` timers.
2. **P1 (real crash bug):** Guard `if (pairIdx == ColliderPair::INVALID_INDEX) continue;` in `Grid::unregisterProxy()` for standalone `Grid` (`owner == nullptr`) instances.
3. **P1 (0-byte `Collider` growth):** Close the 4-byte padding hole at offsets `44..47` in `Component` (`gameobject.h:70–73`) by moving `ComponentType type` before `GameObject* gameObject`, keeping **`sizeof(Collider) == 216 B`** (zero growth!) and shrinking other `Component` subclasses by 8 B.
4. **P1 (eliminate extra TBB barrier):** Fuse `immediateGeomFlag` marking into `publishGeometryRange()` (gated strictly on `(collider->dirty & Collider::Geometry) != 0`), clearing flags on all non-direct paths.
5. **P1/P2:** Document & test `pendingNarrowPhasePairs` solver-coloring order change above `candidateCount >= 1024`, add RAII cleanup for `retiredProxiesThisFlush` and `immediateGeomFlag`, and guard release-build checks in `registerCandidatePair`.

### P6-BP1 results

**Reject `P6-BP1-rev2` (do not integrate).** Helium integrated `P5d-SG` with all four pre-merge fixes (plus an ASan/UBSan-caught `i == 31` shift-by-32 fix in `gridcell.cpp:308`, verified 6/6 production-file byte parity against `build/physics-p6-bp1/src-A/`), composed `P6-BP1-rev2` cleanly (`build/physics-p6-bp1/p6-bp1-composed.patch`, including `retiredProxiesThisFlush` inside `applyStructuralChangesParallel()`), verified exact parity on all 48 broad-phase runs + `many_pyramids` (`10.299 → 10.153 ms`, exact counter/boundary/invariant match), and ran a 48-process timer-off Release comparison (`build/physics-reports/P6-BP1/`, `134.91 s`, `1.56 MiB`; Arm A `12aab3e2...` vs. Arm B `87e76511...`):

| Workload (65k) | Median A → B (ms) | Median block Δ | Faster blocks / pairs | Median p95 Δ | Ordinary Δ | Refresh Δ |
|---|---:|---:|---:|---:|---:|---:|
| Clusters | 5.490 → 5.406 | −1.93% (−106 µs) | 3/4 · 4/8 (ABBA +0.32% / BAAB −3.80%) | −1.70% (3/4) | −2.17% (3/4) | −1.36% (3/4) |
| Lanes | 4.005 → 4.293 | **+5.79% (+225 µs)** | **0/4 · 2/8** | **+3.79%** (1/4) | **+6.66% (+215 µs, 0/4)** | +3.47% |
| Churn | 5.168 → 5.499 | **+7.81% (+398 µs)** | **0/4 · 0/8** | **+5.57%** (0/4) | — | — |

**Primary hypothesis (rejection justified by 0/8 churn pairs and 0/4 lane blocks):**
1. **Unconditional `1.06 MiB` dual-write + clear traffic on zero-candidate workloads:** `publishGeometryRange()` unconditionally writes `proxySoa.tightBounds[proxyIdx]` (1.00 MiB) and `proxySoa.immediateGeomFlag[proxyIdx] = 1u` (64 KiB) for all 65,536 moving colliders even when `candidatePairs` is empty, and `queuePairsForNarrowPhase()` clears flags in the empty-candidate fast path.
2. **Proxy table churn & write scatter on churn (+398 µs, 0/8 pairs):** 655 spawn/despawn operations per step drive `registerProxy`/`unregisterProxy` swap-and-pop traffic and scatter `gridProxyIndex`.
3. **Bundled changes caveat (Astra audit):** Because `Component` repacking, proxy indexing, clearing, scatter, and compiler layout changes were bundled together, dual writes are a strong primary hypothesis rather than an isolated single-variable proof; similarly, the `many_pyramids` check verified counter/boundary/invariant parity rather than per-step trajectory bit-equality.

**Takeaway:** Supports retiring this mirrored shadow-copy SoA design while keeping `P6-CleanSoA` (Option C) as the long-term unified SoA direction. Arm A (`P5d-SG+fixes`) confirmed `5.168 ms` churn and `3.86–4.00 ms` lanes. Preserve `build/physics-p6-bp1/` and `build/physics-reports/P6-BP1/`.

### P10 local solver profile

**Integrated `P10` instrumentation cleanly onto `71fbc0f0` and captured local `many_pyramids` solver attribution (`build/physics-reports/P10-profile/report.md`, 22,000 bodies, 120 Hz, 144 warmup + 384 measured × 3 runs, 6 workers on CPUs `0,2,4,6,8,10`, `performance` governor, `20.35 s`; `broad_phase_clusters` sanity run confirmed all 7 `solver_*` counts `== 0`):**

| Stage | Mean (ms) | p95 (ms) | % of `resolve_collisions` | % of `complete_step` |
|---|---:|---:|---:|---:|
| `complete_step` | 11.848 | 15.464 | — | 100.00% |
| `scope.resolve_collisions` | 9.540 | 12.669 | 100.00% | 80.53% |
| **`solver_map_ns`** | **5.703** | **7.689** | **59.78%** | **48.14%** |
| **`solver_prepare_ns`** | **1.929** | **2.897** | **20.22%** | **16.28%** |
| `solver_bias_ns` | 0.490 | 0.724 | 5.14% | 4.14% |
| `solver_warm_start_ns` | 0.471 | 0.683 | 4.94% | 3.98% |
| `solver_relax_ns` | 0.419 | 0.602 | 4.39% | 3.54% |
| **`solver_writeback_ns`** | **0.404** | **0.594** | **4.23%** | **3.41%** |
| `solver_integrate_vel_ns` + `solver_integrate_pos_ns` | 0.083 | 0.123 | 0.86% | 0.69% |
| `solver_islands_ns` | 0.039 | 0.078 | 0.41% | 0.33% |
| Unattributed residual | 0.003 | 0.004 | 0.03% | 0.02% |

Counters: `22,000` mapped bodies (100% of awake bodies), `9` active colors, `108` color passes, `6,574.9` AVX2 wide blocks (~52,612 contacts), `12.9` scalar constraints, `0` overflow contacts, `0` restitution batches.

**Breakthrough finding:** All 4 substeps of actual AVX2 constraint solving total only **`1.463 ms`** (`12.3%` of step), while **`8.036 ms` (`84.2%` of solver / `67.8%` of the entire step)** is spent in serial `solver_map_ns` (`5.703 ms`), color-level `solver_prepare_ns` (`1.929 ms`), and `solver_writeback_ns` (`0.404 ms`). *(Note: the historical Box2D `2.893 ms` pyramids figure used 60 Hz / 5 warmup + 30 measured steps rather than 120 Hz / 144 + 384; treat it as historical motivation until a matched comparison is run.)* Solver roadmap: [P10-1](../neon/tasks/p10-1-parallel-solver-map-prep.md) (parallel map/prepare/writeback, underway on Web Neon) → `P10-2a` diagnostic split → `P10-2` (dense solver contact descriptors if extraction/validation remains ≥0.5 ms or ≥10%) → `P10-3` (direct constraint packing) → `P10-4` (108 color-pass dispatch overhead).

### Independent audit of `ac551141..a398bcfd` (Astra)

Astra independently audited `git diff ac551141..a398bcfd` and recalculated all 192 processes / 73,728 samples across `P5d-MC-fix2`, `P5d-RA`, `P5d-SG`, `P6-BP1`, and `P10-profile` (100% byte-for-byte parity confirmed for 4 MC, 7 RA, and 6 SG production files; verdict: keep all integrated optimizations, reject `P6-BP1`, continue `P10-1`). Static inspection caught a conditional **P0 OOM use-after-free** in `applyStructuralChangesParallel()` (clearing `IS_REGISTERED_IN_GRID` before staging allocations / cell removal) and related **P1** unwind gaps (`MediumCell` preallocation guard placement, early `pendingOpIndex` publication, `eraseAndMaybeRecycle()` extract-before-push). All are addressed by Astra's fail-closed transaction-boundary spec in [p5d-sg-unwind-fix.md](../neon/tasks/p5d-sg-unwind-fix.md) (queued for the next open Web Neon build slot).

### P6-MG1 results

**Accept `P6-MG1-rev2` for integration.** Helium composed `neon_gdrive/from_gemini/p6-mg1-rev2/implementation.patch` cleanly onto `a398bcfd` (`build/physics-p6-mg1/p6-mg1-composed.patch`, including `&& !hasShardPendingEmpty` in `fuseEmptyClear`), passed all 13 Debug physics tests + `platformator_render_culling_worker_test` + Release contracts (OFF & ON), and ran a 48-process timer-off Release comparison (`build/physics-reports/P6-MG1/`, `133.17 s`, `1.56 MiB`, **0/48** counter/boundary/invariant mismatches vs. `P4b-4e`; Arm A `38a52b0c...` vs. Arm B `d42fe8b6...`):

| Workload (65k) | Median A → B (ms) | Median block Δ | Faster blocks / pairs | Median p95 Δ | Ordinary Δ | Refresh Δ |
|---|---:|---:|---:|---:|---:|---:|
| **Lanes** | 4.405 → **3.713** (b2 `3.368`) | **−13.98% (−645 µs)** | **4/4 · 7/8** | **−5.12%** (3/4) | **−18.38% (`2.948 ms`, −705 µs, 4/4 · 8/8)** | **−4.08%** (3/4) |
| **Clusters** | 5.663 → **4.922** | **−11.69% (−732 µs)** | **4/4 · 8/8** | **−7.16%** (4/4) | **−14.00% (`4.227 ms`, −722 µs, 4/4 · 8/8)** | **−6.22% (−685 µs, 4/4 · 8/8)** |
| **Churn** | 5.686 → **4.771** | **−14.50% (−840 µs)** | **4/4 · 8/8** | **−14.72%** (4/4) | — | — |

All 12/12 blocks and 23/24 pairs improved (ordinary lanes averaged `2.948 ms` across B processes with 5/8 individual runs `< 3.0 ms` and 8/8 beating paired controls; clusters and churn both under `5.0 ms`), with zero struct growth and bit-exact `0.0f` translation-only box geometry. Integrated and verified at `7d383741` (11/11 byte parity, Debug + Release + ASan/UBSan passed). Astra independently verified all 48 processes / 18,432 steps and recommended keeping `P6-MG1-rev2` while folding three P1 follow-ups (mixed hierarchy publication order, `queueAddCollider` `ShapeOrRotation` invalidation, and movement-commit unwind boundary) into [p5d-sg-unwind-fix.md](../neon/tasks/p5d-sg-unwind-fix.md).

### Post-P6-MG1 diagnostic profile

Helium captured a compact 8-process `PHASE_TIMINGS=ON` profile on `7d383741` (`build/physics-reports/post-P6-MG1-profile/report.md`, 6 workers on CPUs `0,2,4,6,8,10`, `performance` governor, 120 Hz, 144/384 steps, `26.56 s`, `1.21 MiB`, quieter host `loadavg 2.80 → 4.93`). *(Note per Astra audit: reusing `release-contract-on` with `BUILD_TESTING=ON` also enabled `work_probes=true` in this diagnostic capture — use timer-off `build/physics-reports/P6-MG1/` for clean totals; absolute phase values include atomic work-probe overhead.)*

| Workload | All mean / p95 (ms) | Ordinary mean (ms) | Refresh mean (ms) | Dominant remaining phases |
|---|---:|---:|---:|---|
| Lanes (65k) | 3.455 / 8.129 | **2.579** | 7.835 | Ordinary: `move_parallel` `0.939` + `prepare` `0.680` + `publish` `0.548` + `sleep` `0.257` (`pair_queue_empty` fused to `0.000 ms`); Refresh: `structure` `1.962`, `cells` `1.231`. |
| Clusters (65k) | 4.798 / 10.002 | **3.859** | 9.495 | Ordinary: `move_parallel` `1.179`, `pair_queue` `0.876`, `prepare` `0.556`, `narrow_phase` `0.519`; Refresh: `reduce` `2.387` (`apply` `1.510`, `sort` `0.809`), `cells` `1.180`, `structure` `1.039`. |
| Churn (65k) | 4.679 / 5.630 | — | — | `move` `1.117`, `prepare` `0.774`, `publish` `0.597`, non-physics create/destroy `0.694`, `structure` `0.435`, `cells` `0.296`. |
| `many_pyramids` (22k) | 10.671 / 12.074 | — | — | `resolve_collisions` `8.657 ms` (**81.13%**): `solver_map` `5.117 ms` (59.1%) + `solver_prepare` `1.783 ms` (20.6%) + `solver_writeback` `0.374 ms`; `move_both_trans_rot = 22,000`. |

**Strategic conclusion:** The overwhelmingly dominant near-term target is the `P10` solver (`68.2%` of `many_pyramids` in `map + prepare + writeback`). On clusters, Astra's raw-counter analysis showed **75% of cluster refresh steps (96/128) have zero pair add/removes** (92% surviving-pair witness updates), motivating a secondary witness-parallel `P5d-Reduce-P` experiment after `P10`, with `P6-CleanSoA` as the next major movement/broad-phase leap.

### P5d-Dense-Bench review

**Passed review — integrated in working tree (14/14 byte parity with `build/physics-p5d-1dsap/src-A`, `git diff --check` clean).** Web Neon's `p5d-dense-benchmark` (`neon_gdrive/from_gemini/p5d-dense-benchmark/`, `implementation.patch` +71/−19 across 10 files, `tests.patch` +180/−10 across 4 files) preserves schema `7` and exact zero-drift parity across `broad_phase_dynamic`/`clusters`/`churn`, updates `(dx, dy)` at every `halfPeriod` boundary in both Platformator and Box2D v3.2.0 runners, and produces automatic `cellSize = 171.0` with **95.93%** dirty `Dense` cells (`98.18%` of ops in `33+` cells), `1,367` occupied cells, `81.7k–146.6k` active candidate pairs, and **`active_contacts == 0`** at 65,536 bodies (3/3 test suites killed the `MediumCell`-only `peak=29` mutation).

A compact diagnostic breakdown of `broad_phase_dense` (`65,536` bodies, 6 workers, 120 Hz) showed `4.072 ms` ordinary steps (`pair_queue_ns 1.532 ms`, `move_ns 1.355 ms`, `prepare_ns 0.611 ms`) and `23.144 ms` refresh steps dominated by **`reduce_ns = 12.892 ms` (`55.7%` of refresh: `reduce_apply_ns 10.630 ms`, `reduce_sort_ns 2.084 ms`)** and **`cells_ns = 4.905 ms` (`21.2%`)** — further strengthening the case for `P5d-Reduce-P` after `P10`.

### P5d-1DSAP results

**Rejected after genuine identity-verified timing (`build/physics-reports/P5d-1DSAP-v2/`). Keep two-axis `AABB` for `Dense` (33+) cells.**

1. **Invalid v1 capture (`build/physics-reports/P5d-1DSAP/`):** Astra's independent audit caught that both v1 runners (`ca56f5a9...` and `90bb0215...`) had identical `source_sha256` (`76f4e7ea...`), identical `.text` SHA-256 (`b1851597...`), and both retained two-axis symbols (`AABB::sortAndLoadAxis`, `AxisRole`). That capture measured A against A under drifting load (`loadavg 17.21 → 8.63`) and is preserved strictly as a host-noise artifact. Following this catch, a mandatory pre-capture runner identity gate (`source_sha256`, `.text` hash, and expected changed symbols) is now enforced in [AGENTS.md](../../AGENTS.md#regression-investigation-and-integration-gates).
2. **Genuine v2 capture (`build/physics-reports/P5d-1DSAP-v2/`):** Helium closed all four Astra code/test findings (archived in `build/physics-p5d-1dsap-v2/p5d-1dsap-v2-final.patch`) and verified distinct runners before timing: Arm A (`49412525`, `source_sha256 76f4e7ea...`, `.text b1851597...`, `sortAndLoadAxis=2`, `AxisRole=6`) vs. Arm B (`source_sha256 d3d6a059...`, `.text 167a46db...`, `sortAndLoadX=2`, `AxisRole=0`), 32 processes (`111.92 s`, `1.00 MiB`, `phase_timings=false`, `work_probes=false`, `timing_eligible=true`, 32/32 exact parity, `loadavg 7.56 → 7.98`):

| Workload (65k) | Mean A → B (ms) | Mean Δ | Blocks / Pairs | ABBA / BAAB | p95 Δ | Ordinary Δ | Refresh Δ |
|---|---:|---:|---:|---:|---:|---:|---:|
| **`broad_phase_dense`** | 7.750 → **8.182** | **+5.57% (+432 µs)** | **0/4 · 0/8** | **+7.42% / +3.76%** | **+8.40%** (0/4) | +0.04% (+2 µs, 5/8) | **+9.64% (+2,294 µs, 0/8)** |
| **`broad_phase_clusters`** | 4.522 → **4.575** | +1.17% (+53 µs) | 1/4 · 3/8 | +1.81% / +0.70% | +3.65% (0/4) | +1.16% (3/8) | +1.19% (3/8) |

**Root-cause analysis (calibrated with Astra's independent audit):** Approximately 99.7% of the dense mean regression comes from refresh steps (`+8.08%` excluding Block 0, `+8.16%` excluding worst pair, median paired penalty `2.119 ms`, all 9 refresh positions regressed). Static inspection and Release disassembly identify three concrete contributors (their exact runtime split is unmeasured inside the timer-off capture): (1) repeated X-neighborhood checkpoint/endpoint enumeration on every fat-Y change; (2) unsuccessful `pairsWithBothAxisOverlapping.erase(key)` hash probes for vertically separated X-overlapping neighbors; and (3) codegen overhead — `AABB::repair` grew `103 → 888 B` plus a `2,301 B` out-of-line Y-visitor function with a `120 B` stack prologue (note local Release `AABB` storage was `216 → 168 B`, saving 48 B). On `broad_phase_clusters` (0 Dense cells), only 4/23 physics `.o` files differed (`aabb`, `segmentedintervallist`, `localsortarray`, `gridcell`) with unchanged MediumCell hot loops; excluding Block 0 cuts mean drift to `+0.29%`, though `+2.55%` ex-B0 p95 remains unresolved (plausibly host variability / 128-byte function layout shifts).

**Follow-on decisions (per Astra audit):** Permanently close this scan-and-reconcile 1D-X SAP design and keep two-axis `AABB` for `Dense` (33+) cells. Salvage the four standalone regression fixtures from `build/physics-p5d-1dsap-v2/p5d-1dsap-v2-final.patch` onto the two-axis baseline (Dense deferred-filter Y shift, 32-filler dual-mover matrix, 64-body vertical stack, and distinct-collider `LocalSortArray` split/merge checkpoint fixture — excluding the 1D pure-Y zero-suppression check). For future broad-phase work after `P5d-SG-unwind-fix` and `P10`: (1) run a `P5d-Reduce-P` diagnostic prerequisite first — `broad_phase_dense` has a minimum of `46,866` candidate lifecycle changes/refresh (vs. `1,536` on clusters), so surviving-pair witness updates vs. first-add/final-remove/adjacency costs must be attributed separately; and (2) evaluate `P5d-MC64` (a separate 33–64 member AVX2 bitset tier, ~`1,032 B`, retaining two-axis SAP for 65+ cells) if occupancy and residual `cells_ns` justify it.

### Stopping Point B closure & `post-SPB-profile`

**Ready for final Astra sign-off (`build/physics-reports/post-SPB-profile/report.md`, `source_sha256 = 8b6a6636...`).** Following Astra's Stopping Point B checkpoint (`GO` on `905a6063` `P5b-3a` and `766e9b39` `P5d-Reduce-P`) and final audit (`REVISE` narrowly on `b89cd329`), the closing polish pass integrated:
- **`P10-2` `P1.1` fail-closed transaction interlock:** Generalized `PhysicsManager::movementCommitFailed` → `physicsTransactionFailed`, wrapped destructive `PhysicsManager::narrowPhase()` (calling `grid.clearPendingNarrowPhasePairs()` and latching `physicsTransactionFailed` on throw), `ensureDynamicContact()` (preflighting `activeIslandIds` before publishing `pair->islandId`, preserving allocation-free `EndpointRollback`), `partitionIslandByComponents()` / `splitDirtyIslands()`, `reconcileContactResponses()`, and `reconcileBodyParticipationChanges()` while keeping retryable `Grid::prepareGeometryUpdate()` validation outside the boundary; added `SolverGraphBeforeSecondEndpoint`, `SolverIslandSetActive`, and `SolverIslandPartitionAfterSwap` test-only failpoints and `U9a`/`U9b`/`U9c` unwind regressions (`0` failpoint symbols in Release `BUILD_TESTING=OFF`).
- **`P10-2` `P1.2` geometric capacity preflight:** Replaced exact-size `reserve(size() + 1)` across `endpoints`, `freeEndpointIds`, `denseEndpoints`, color `bucket`, `island.contacts`, `activeIslandIds`, and `mergeIslands()` (`keep.bodies`, `keep.contacts`) with `platformator_detail::reserveGeometric()` (doubling from `16`), preserving `freeEndpointIds.capacity() >= endpoints.size()` for `noexcept` `releaseEndpoint()` and verified by `P10_2ColdGraphGeometricGrowth` (2,100 distinct bodies / 1,050 contacts). (`FlatHashTable::reserve()` already used `std::bit_ceil`.)
- **Astra `P2` test & cleanup items:** Strengthened `P10_2EndpointLifecycleAndClear` (handle-generation + descriptor-attachment check), `P10_2ZeroPointEmptyCollisionUnmapped` (direct solver-buffer count when timers are off), `P10_2OrientationFlipParallel` (320 pairs verifying `ref2 != ref1`, separating impulses, and `0.0f` 1-vs-N parity), `P6Mg15FallbackInvalidation` (genuine `U7a`-style queued prefix before `commitMovedBodies()`), `P6Mg15PureInsideFat` (2,048 / 2,049 / 4,097 uneven word boundaries), `ReduceP` raw queue-order snapshots after `synchronizeTransforms()` (`P2.1`) and `GridReduceBeforeLifecycleDrain` partial-reduction unwind (`P2.2`), tightened `speculativeEnabled` to `!grid.hasPendingChanges()`, and completed `stopping-point-a-cleanup-audit` Pass 1 (removed dead `ShardedCellMap::findOrCreate`/`erase`, collapsed `MovePublishContext` macro overloads).

**Clean 5-workload `post-SPB-profile` (`build/physics-reports/post-SPB-profile/`, 6 workers pinned to CPUs `0,2,4,6,8,10`, `performance` governor, 120 Hz, `144` warmup + `384` measured steps, 2 runs/workload/mode, `49.97 s` / `1.83 MiB`, `loadavg 3.29 → 4.68`; `10/10` timer-off verified `phase_timings=false, work_probes=false, timing_eligible=true`; ordinary/refresh splits computed from exact deterministic `fat_bound_replacements > 0` mask):**

| Workload | Timer-Off Mean (ms) | Timer-Off p95 (ms) | Ordinary (`fbr == 0`) | Refresh (`fbr > 0`) | Dominant Residual Phase (`PHASE_TIMINGS=ON`) |
|---|---:|---:|---:|---:|---|
| **`broad_phase_dynamic`** (65,536 boxes) | **2.7141** | **6.2425** | **2.0236** (`320/384`) | **6.1667** (`64/384`) | `move_ns` `1.424 ms`, `publish_ns` `0.548 ms`, refresh `structure_ns` `1.834 ms` / `cells_ns` `1.153 ms` |
| **`broad_phase_clusters`** (65,536 circles) | **3.5191** | **6.7856** | **2.9201** (`320/384`) | **6.5143** (`64/384`) | `move_ns` `1.248 ms`, `pair_queue_ns` `0.751 ms` (`collect 0.590`), refresh `cells_ns` `1.016 ms` / `reduce_ns` `0.716 ms` |
| **`broad_phase_churn`** (65,536 boxes) | **3.9291** | **5.0087** | — | — | `move_ns` `1.602 ms`, `publish_ns` `0.593 ms`, `structure_ns` `0.424 ms`, `cells_ns` `0.271 ms` |
| **`broad_phase_dense`** (65,536 boxes, Dense) | **6.5325** | **23.6851** | **3.2458** (`312/384`) | **20.7751** (`72/384`) | Refresh `reduce_lifecycle_ns` **`9.697 ms`** (`92.5%` of `reduce_apply_ns`), `cells_ns` `4.858 ms`, ordinary `pair_queue_ns` `1.276 ms` |
| **`many_pyramids`** (22,000 boxes, ~52.6k contacts) | **4.7370** | **5.2634** | — | — | `resolve_collisions` `2.952 ms` (`solver_prepare_ns 0.824`, `solver_map_ns 0.766`), `pair_queue_ns` `0.668 ms`, `narrow_phase` `0.512 ms` |

### P6-MG1.5 results

**Integrated and verified on top of `766e9b39` (`P5d-Reduce-P`).** Speculatively preparing inside-fat translation-only geometry (`Collider::tryPrepareTranslationInsideFat() noexcept`) over word-disjoint 64-bit bitset chunks inside `PhysicsManager::commitMovedBodies()` — gated on exact 1:1 queue correspondence (`!anyFallback && baseOffset == 0 && totalToEnqueue == totalMoving && immediateColliderChangeCount() == totalMoving && !hasPendingTransforms()`) with a stack-scoped `SpeculativePreparedGeometry` descriptor and partial-chunk reuse for churn — passed Debug (`14/14` physics + `14/14` lifecycle), ASan/UBSan, TSan (6 workers, 0 warnings), Release OFF/ON contracts (`3/3` each), `0` new timer-off symbols, and exact **0/384 counter parity on all 4 workloads** (`build/physics-reports/P6-MG15/`):

| Workload | Mean A → B (ms) | Mean Δ | Blocks / Pairs | Ordinary Δ | Diagnostic Attribution (`PHASE_TIMINGS=ON`) |
|---|---:|---:|---:|---:|---|
| **`broad_phase_clusters`** | 4.377 → **4.044** | **−7.61%** | **4/4 · 7/8** | **−10.54%** (`3.814 → 3.412 ms`) | `prepare_ns` **−97.6%**, `move+prepare+publish` **−17.41%** |
| **`broad_phase_dynamic`** | 3.270 → **3.158** | **−3.42%** | **3/4 · 7/8** | **−8.04%** (`2.608 → 2.399 ms`) | `prepare_ns` **−99.0%**; refresh `+5.91%` *(synchronous 65k box escape re-runs full prep)* |
| **`broad_phase_churn`** | 5.056 → **4.885** | **−3.37%** | 3/4 · 4/8 | p95 **−12.07%** | `prepare_ns` **−75.2%** (`0.812 → 0.202 ms`) |
| **`many_pyramids` (quiet recheck)** | 5.114 → **5.051** | **−1.24%** | 2/4 · 4/8 | p95 **−7.00%** | `move+prepare+publish` `+6 µs` *(initial `+2.50%` under `loadavg 10.17` confirmed host noise)* |

### P10-2 results

**Integrated and verified alongside `P6-MG1.5` on `766e9b39` (`P5d-Reduce-P`).** Replacing `ConstraintGraph` bucket `ColliderPair*` arrays with 16-byte `SolverContactDescriptor { pair, endpointA, endpointB }` records, a graph-owned unique-endpoint registry (`SolverEndpoint` 16 B, `FlatHashTable` `endpointLookup`, `noexcept` allocation-free `releaseEndpoint`, `+1.59 MiB` retained on `many_pyramids`), Astra Gate #1 exception atomicity in `ensureDynamicContact()`, parallel Stage 1 `SolverEndpointSnapshot` resolution (8 B), and live `collision->getReferenceObject()` orientation passed Debug (`14/14` physics + `14/14` lifecycle, `47/47` `grid_pairs_test`), ASan/UBSan, TSan (6 workers, 0 warnings), Release OFF/ON contracts (`3/3` each), `0` timer-off symbols, and exact **0/384 counter parity on all 3 workloads** (`build/physics-reports/P10-2/`, `92.58 s`, `2.79 MiB`):

| Workload | Mean A → B (ms) | Mean Δ | Blocks / Pairs | p95 Δ | Diagnostic Attribution (`PHASE_TIMINGS=ON`) |
|---|---:|---:|---:|---:|---|
| **`many_pyramids` (22k)** | 4.829 → **4.703** | **−2.60% (−126 µs)** | **3/4 · 7/8** | **−2.36%** (`5.64 → 5.51 ms`) | **`solver_map_ns` −9.52%** (`0.878 → 0.795 ms`), `resolve_collisions` −1.43% |
| **`rigid_body_container` (churn)** | 0.196 → **0.194** | **−1.22%** | **3/4 · 6/8** | **−2.89%** | Zero contact-churn penalty |
| **`broad_phase_clusters` (0 contacts)** | 3.783 → **3.741** | **−1.11%** | 3/4 · 4/8 | −0.57% | Zero-contact early exit preserved |

### P5b-3c1 results

**Rejected (`build/physics-reports/P5b-3c1/`).** Padding `Grid::FlushScratch::pairQueueChunks` to `struct alignas(64) PairQueueChunk` on top of `766e9b39` (`P5d-Reduce-P`, identity-verified 48 timer-off processes, `0/384` exact counter parity) showed `−10.29%` in diagnostic `many_pyramids` `pair_queue_ns` (`0.712 → 0.639 ms`) but **regressed timer-off `many_pyramids` by +2.31% (`4.959 → 5.074 ms`, 1/4 blocks, 1/8 pairs, p95 +4.84%)** and `broad_phase_dense` by **+1.48% (`7.019 → 7.123 ms`)**, with `broad_phase_clusters` flat/noisy (`−0.90%`, ABBA `−2.90%` / BAAB `+1.12%`). Keep plain `std::vector<std::vector<ColliderPair*>> pairQueueChunks`.

### P5d-Reduce-P results

**Accepted for local integration (`build/physics-reports/P5d-Reduce-P/`).** Thresholded `tbb::parallel_sort` (`GRID_REDUCE_PARALLEL_THRESHOLD = 4096`, gated by `PhysicsManager::hasParallelPhysicsWorkers()`), group-aligned shared `chunkBounds[]` partitioning, `alignas(64)` read-only parallel surviving-pair witness updates (`ReduceExistingNs`), and deterministic serial lifecycle drain (`ReduceLifecycleNs`) delivered a clean 8/8-block, 16/16-pair sweep across both primary targets with **0/384 exact counter, boundary, and invariant parity on all 4 workloads** (identity-verified 64 timer-off processes on `905a6063`, `197.30 s`, `3.11 MiB`, `loadavg 5.62 → 7.63`):

| Workload | Mean A → B (ms) | Mean Δ | Blocks / Pairs | p95 Δ | Refresh Δ | Refresh `reduce_ns` (`PHASE_TIMINGS=ON`) |
|---|---:|---:|---:|---:|---:|---|
| **`broad_phase_clusters`** | 4.556 → **3.953** | **−13.24% (−603 µs)** | **4/4 · 8/8** | **−23.50%** (`9.24 → 7.07 ms`) | **−23.22%** (`8.84 → 6.79 ms`) | **`2.294 → 0.814 ms` (−64.53%)**: `sort −74.0%`, `apply −62.5%` (`existing 0.326`, `lifecycle 0.216`) |
| **`broad_phase_dense`** | 7.515 → **7.175** | **−4.52% (−339 µs)** | **4/4 · 8/8** | **−5.15%** (`26.05 → 24.70 ms`) | **−7.35%** (`23.49 → 21.76 ms`) | **`14.117 → 12.269 ms` (−13.09%)**: `sort −75.4%` (`2.27 → 0.56 ms`), `apply −1.3%` (`existing 0.845`, `lifecycle 10.660`) |
| **`broad_phase_churn`** | 4.220 → **4.148** | **−1.71% (−72 µs)** | 3/4 · 5/8 | −1.41% | — | Small-delta serial fast path |
| **`broad_phase_dynamic`** | 2.952 → 2.999 | +1.59% *(2 low A outliers, 4/8 pairs)* | 1/4 · 4/8 | +2.22% | — | Zero-delta serial fast path |

*Ordinary-step observation on `broad_phase_clusters` (`3.699 → 3.385 ms`, −8.47%, 8/8 pairs) and `broad_phase_dynamic` (+1.59%, process-median +1.20%, 4/8 pairs):* Both refresh gains (`−23.22%` clusters, `−7.35%` dense) independently justify acceptance. On clusters ordinary, all 8 timer-off pairs improved across both post-refresh and non-post-refresh ordinary frames (while diagnostic ordinary improved −0.84%); TBB worker scheduling, cache residency, and layout effects are plausible contributors rather than individually proven causes. On `broad_phase_dynamic`, two unusually fast Arm A runs contribute heavily, leaving a small unresolved +1.2% median risk possibly tied to the +2 KiB `Grid::FlushScratch` footprint. On `broad_phase_dense`, `reduce_lifecycle_ns = 10.660 ms` confirms 92.7% of remaining Dense `reduce_apply_ns` is serial candidate pool/hash-table/adjacency insertion and erasure.

### P10-2a bare-metal attribution

Bare-metal 6-core `many_pyramids` capture (`build/physics-reports/P10-2a/report.md`, `905a6063`, `complete_step = 4.969 ms`, `PHASE_TIMINGS=ON`, `WORK_PROBES=OFF`, `+1.20%` fused-vs-split complete-step perturbation) confirmed **Go for `P10-2` dense contact descriptors**:
- `solver_map_ns` (`0.927 ms`): **`solver_map_extract_ns` = `0.836 ms` (`90.15%`)**, `solver_map_gather_ns` = `0.088 ms` (`9.46%`), `setup` = `0.30%`, `compact` = `0.02%`.
- Parallel Step 1a worker sum (`4.142 ms` across 6 threads): **`validate & orient` = `75.73%`** + **`active-slot resolution` = `11.55%`** = **`87.28%`** across `105,187` endpoint visits / `22,000` unique active bodies (**`4.78×` visits per unique body**); job construction = `7.54%`, atomic mark = `5.18%`.
- `solver_prepare_ns` (`0.899 ms`): `solver_prepare_pack_ns` = `0.796 ms` (`88.61%`), `solver_prepare_merge_ns` = `0.102 ms` (`11.37%`).

### P5b-3a results

**Integrated and verified on top of `b2e8b6c8` (`P10-1-det`).** Repacking `ColliderPair` to `class alignas(32) ColliderPair` (`sizeof == 160`, `alignof == 32`, `sizeof(Collider) == 216`, **0 B** extra memory) places all pair-queue fields (`objectA`, `objectB`, `narrowPhaseQueueIndex`, `witnessCount`, `solverColor`, `hasCollision`, `isActiveContact`, `hasDynamicResponse`, `geometryChangedMask`) inside bytes `[0, 32)` so every 32-byte-aligned pooled slot occupies a **single physical 64-byte cache line** (instead of straddling 2 lines on odd 160 B slots), keeping `collisionStorage` at offset `56`.

**Identity-verified 6-core timer-off Release comparison (`build/physics-reports/P5b-3a/`):** Arm A (`b2e8b6c8`, `.text 9af1c730...`, `source_sha256 6060501f...`) vs. Arm B (`+ p5b-3a-impl.patch`, `.text 00a20a86...`, `source_sha256 781f8b9f...`, 13 changed `.o` files; 64/64 JSONs `phase_timings=false`, `work_probes=false`, `timing_eligible=true`; `222.76 s`, `3.83 MiB`; `loadavg 9.99/19.25 → 7.13/12.95`; **0/384 exact counter parity on all 4 workloads**):

| Workload | Mean A → B (ms) | Mean Δ | Blocks / Pairs | Ordinary Δ | Diagnostic Attribution (`PHASE_TIMINGS=ON`) |
|---|---:|---:|---:|---:|---|
| **`broad_phase_clusters`** | 4.714 → **4.516** | **−4.19% (−198 µs)** | **4/4 · 8/8** | **−5.30% (−206 µs, 4/4)** | **`narrow_phase` −29.00% (−133 µs)**, `pair_queue_ns` −5.36% (−50 µs) |
| **`broad_phase_dynamic`** | 2.986 → **2.949** | **−1.23% (−37 µs)** | 3/4 · 7/8 | — | Zero regression |
| **`many_pyramids`** | 5.092 → **5.091** | −0.02% (−1 µs) | 2/4 · 4/8 | — | `solver_map_ns` −1.99%, `resolve_collisions` −1.60% (no `cachedRb` penalty) |
| **`broad_phase_dense`** | 7.643 → 7.686 | +0.56% *(host spike B3)* | 2/4 · 4/8 | −0.27% (B1 −4.8%, B2 −1.6%) | `pair_queue_parallel_collect_ns` **−8.20% (−119 µs)**, `reduce_ns` −2.03% |

Exact byte parity verified against `build/physics-p5b-3a/src-B/` (`colliderpair.h`, `colliderpair.cpp`, `grid_pairs_test.cpp`); Debug `14/14` (`36/36` grid cases incl. `P5b3aPooledAlignment`), ASan/UBSan, TSan (0 warnings), and Release contract tests passed.

### P5b-3b results

**Rejected (`build/physics-reports/P5b-3b/`).** Replacing `std::vector<ColliderPair*> adjacentPairs` with 16-byte `AdjacentPair { ColliderPair* pair; Collider* peer; }` on top of `P5b-3a` (`905a6063`, identity-verified 64 timer-off processes, `0/384` exact counter parity on all 4 workloads) only nudged `broad_phase_clusters` by `−1.30%` (`4.460 → 4.402 ms`, −58 µs, 4/4 blocks) while **regressing `many_pyramids` by +2.65% (`5.162 → 5.299 ms`, +137 µs, 0/4 blocks, ABBA +2.00% / BAAB +3.31%; `solver_map_ns` +8.19%, `narrow_phase` +5.42%)** and leaving `broad_phase_dense` at **`+0.40%` (`7.511 → 7.541 ms`, 1/4 blocks, p95 +3.40%; `pair_queue_parallel_collect_ns` +2.31%)**. Once `P5b-3a` packed the pair-queue header into a single 64-byte cache line, doubling every adjacency entry from `8 B → 16 B` (halving entries/line from `8 → 4`) plausibly increased adjacency memory traffic and cache pressure across `many_pyramids` and `broad_phase_dense`. Keep `P5b-3a` (`8 B` `ColliderPair*` adjacency).

### P10-1-rev2 results

**Integrated and verified on top of `61ea4759` (`p5d-sg-unwind-fix-rev2`), with `P10-1-det` determinism closure on `26a85674`, completing Stopping Point A.** Web Neon's revised zero-copy direct-placement patch (`DefaultInitAllocator<T>` / `DefaultInitVector<T>`, 1-byte `batch.jobKinds` pre-count, single-barrier within-color parallel `solver_prepare_ns`, flat parallel `solver_map_ns` with relaxed read-before-write `std::atomic_ref<uint8_t>`, and flat parallel `solver_writeback_ns`) was merged with all 3 `review-swarm` fixes (`LocalIndicesGuard`, hoisted `PhysicsScratch::solverPrepareTasks`, `assert(batch.jobKinds.size() == batch.jobs.size())`, strengthened P10 tests) plus Astra's Stopping Point A audit fixes (`P10-1-det`: global-rank `wideLimit[2]` scalar-tail identity preservation in `physicssolver_colored.cpp`, `.clear()` before `.resize()` in `SolverBodyBuffers::prepareDirect()`, `std::isfinite` + `cpuSupportsAVX2()` test guards, `P10ParallelSolverScalarTailIdentity` 257-body bit-exact `0.0f` 1-vs-6 test, and `TBB_DIR` prefix validation in `PlatformatorDependencies.cmake`). Local verification confirmed **0/384 differing steps across all 16 counter series**, exact `boundaries` & `physical_invariants` parity against pre-P10-1 Arm A (`many_pyramids-b0-s0-A.json`), Debug `14/14` (`35/35` grid cases), ASan/UBSan, TSan (6 workers, 0 warnings), Release OFF/ON `3/3` contracts each, and `0` diagnostic/timer symbols in `PHASE_TIMINGS=OFF`.

**Genuine identity-verified 6-core timer-off Release comparison (`build/physics-reports/P10-1-rev2/`):** Arm A (`8116d848`, `.text e478ef70...`, `source_sha256 76f4e7ea...`) vs. Arm B (`+ p10-1-rev2-impl.patch`, `.text 8893fb53...`, `source_sha256 26e4df99...`, `physicssolver_colored.cpp.o` distinct, `phase_timings=false`, `work_probes=false`, `timing_eligible=true` verified on all 48 JSONs; `154.68 s`, `2.19 MiB`, `loadavg 5.04 → 6.96`, 6 workers on CPUs `0,2,4,6,8,10`, 120 Hz, 144/384):

| Workload | Mean A → B (ms) | Mean Δ | Blocks / Pairs | ABBA / BAAB | p95 A → B (ms) | p95 Δ |
|---|---:|---:|---:|---:|---:|---:|
| **`many_pyramids` (22k)** | 9.782 → **5.325** | **−45.56% (−4.457 ms)** | **4/4 · 8/8** | **−45.69% / −45.34%** | 11.914 → **6.295** | **−47.16%** (4/4) |
| **`broad_phase_dynamic` (65k)** | 3.062 → 3.102 | +1.32% (+40 µs) | 1/4 · 2/8 | +2.44% / +0.33% | 6.447 → 6.524 | +1.21% (1/4) |
| **`broad_phase_clusters` (65k)** | 4.712 → **4.672** | −0.85% (−40 µs) | 2/4 · 6/8 | −3.32% / +1.80% | 9.252 → 9.234 | −0.19% (2/4) |

**Zero-contact control check (`broad_phase_dynamic` +40 µs / `broad_phase_clusters` −40 µs):** Both 65k zero-contact controls matched all 16 counters/boundaries/invariants identically vs. `P4b-4e` and never execute `solveConstraintIterations()`. Object diff confirmed `grid.cpp.o`, `collider.cpp.o`, and `boxcollider.cpp.o` are byte-identical; only 7/64 `.o` files changed due to `PhysicsScratch` member offset shifts (+48 B), with `broad_phase_dynamic` BAAB at `+0.33%` (+10 µs) and clusters at `−0.85%` (−40 µs) — consistent with layout/host noise.

**`many_pyramids` clean `PHASE_TIMINGS=ON` (`WORK_PROBES=OFF`) sub-phase breakdown (`build/physics-reports/P10-1-rev2/diag-subphases.md`, 2 runs/arm):**

| Sub-phase | Arm A mean (ms) | Arm B mean (ms) | Δ (ms) | Δ % |
|---|---:|---:|---:|---:|
| **`complete_step`** | 10.389 | **5.296** | **−5.094** | **−49.03%** |
| **`resolve_collisions`** | 8.426 | **3.342** | **−5.083** | **−60.33%** |
| **`solver_map_ns`** | 4.935 | **0.949** | **−3.986** | **−80.77% (5.2×)** |
| **`solver_prepare_ns`** | 1.790 | **0.978** | **−0.812** | **−45.38%** |
| **`solver_writeback_ns`** | 0.347 | **0.210** | **−0.137** | **−39.54%** |
| `solver_warm_start + bias + relax + integrate` | 1.317 | **1.170** | −0.147 | −11.2% |

All 22,020 bodies maintained exact `boundaries` and `physical_invariants` parity (`finite=True`, `support_total=40000`, `maximum_supports=2`). With `many_pyramids` now evenly balanced across `solver_map` (`0.95 ms`), `solver_prepare` (`0.98 ms`), iterations (`1.17 ms`), and non-solver (`1.95 ms`), `P10-1-rev2` delivers the headline solver win and brings all core benchmarks into the `3.1–5.3 ms` range.

### P10-1 v1 review

**Revise → [`p10-1-parallel-solver-map-prep-rev2.md`](../neon/tasks/p10-1-parallel-solver-map-prep-rev2.md) before local timing / `review-swarm`.** Web Neon's `p10-1-parallel-solver-map-prep` (`neon_gdrive/from_gemini/p10-1-parallel-solver-map-prep/`, tested on `a398bcfd`) passed all 13 physics + 6 benchmark tests across Debug/Release, produced 0 timer symbols in `PHASE_TIMINGS=OFF` `objdump`, killed 3/3 mutations, and scaled `solver_map_ns` (`3.196 → 1.793 ms`, −43.9%) and `solver_writeback_ns` (`0.553 → 0.333 ms`, −39.8%) on 2 vCPUs. However, code audit + cloud sanity timings revealed three issues: (1) **`solver_prepare_ns` regressed (`3.273 → 3.332 ms` on 2 vCPUs)** because packing ~6.6 MiB of wide blocks into temporary per-chunk vectors, running a **serial** `batch.wide.resize()` / `batch.cold.resize()` zero-init, and running a second `scatterChunk` parallel copy produced ~26.4 MiB traffic + 2 barriers (alongside ~3.2 MiB of serial `resize()` zero-init in `SolverMapNs`, ~9.8 MiB total serial `memset`/step); (2) unconditional relaxed `.store(1u)` on `participating` causes unnecessary cache-line invalidation across the ~4.8× body visits; (3) rebase onto `7d383741` and expand test coverage for Astra Gates 2–3 (`mapped → unmapped → remapped`, active-list swap-removal, contact-free following frame, mixed 1-pt/2-pt `< 4` scalar tails + `OVERFLOW_COLOR`, mutation M4, and exact max state diff on `many_pyramids`). `rev2` replaces temporary chunk vectors + serial zero-init with `DefaultInitAllocator<T>` + 1-byte `batch.jobKinds` pre-count and single-barrier direct placement into `batch.wide`/`batch.cold`.

### P6-MG movement and geometry AVX2 SoA design review

Web Neon's read-only audit ([p6-move-geom-soa-design](../neon/tasks/p6-move-geom-soa-design.md), `neon_gdrive/from_gemini/p6-move-geom-soa-design/report.md`) verified exact `ac551141` layouts (`GameObject` 256 B, `Rigidbody` 136 B, `Collider` 216 B, `BoxCollider` 272 B, `CircleCollider` 224 B) and explained why ordinary 65k lane steps still spend **2.992 ms (83.2%)** in movement and geometry:

- **`move_publish_ns` (`0.587–0.606 ms`):** `Collider::gridQueueIndex` (offset 112) shares CL1 with `Collider::dirty` (offset 118), which TBB workers just dirtied into Modified state in `move_parallel_ns`, causing 65,536 serial cross-core RFOs (~9 ns each = `0.590 ms`).
- **`move_parallel_ns` + `prepare_ns` + `publish_ns`:** Streams ~29 MiB in movement plus ~35.5 MiB across two TBB barriers in geometry (~77 MiB combined read/RFO/writeback traffic), with `BoxCollider` offsets `224..271` straddling a cache-line boundary in 75% of pooled slots and unconditionally recomputing `xAxis`/`publishedHalfWidth`/`publishedHalfHeight`/`vertices` on translation-only steps.
- **Three-step ladder cleared:**
  1. **`P6-MG1`** ([p6-mg1-zero-rfo-translation.md](../neon/tasks/p6-mg1-zero-rfo-translation.md), ~160–220 LOC, zero API/ABI change): same-core parallel `gridQueueIndex` publish when `visDirty || !hasRegisteredSprites()`, fused `markConsumed` inside `publishGeometryRange` when `candidateCollisions.empty() && !hasStructuralWork` (plus parallel empty-clear fallback), and translation-only geometry fast path (SSE2 `addps` vertex shift, skipping `xAxis`/`publishedHalf*` writes). Modeled: **−1.15 to −1.55 ms** on 65k lanes, **−0.70 to −1.00 ms** on clusters, **−0.75 to −1.05 ms** on churn.
  2. **`P6-MG2`** (`IsolatedBodySoA`, 53 B/body = 3.31 MiB hot 8-wide AVX2 pass fusing move + geometry + fat-bound containment + sleep): modeled **−1.9 to −2.3 ms** (B1 eager writeback) or **−2.70 to −3.05 ms** (B2 lazy AoS sync, pushing 65k ordinary lanes toward ~0.55–0.90 ms). Before prototyping `P6-MG2`, run a read-only `get-more-perspectives` strategic review ([p6-mg2-perspectives.md](../neon/tasks/p6-mg2-perspectives.md)) weighing B1 vs. B2 vs. value-returning SoA getters.
  3. **`P6-MG3` (`P6-Full`):** Unified solver + movement + geometry SoA — defer behind `P6-MG2` and `P10` solver profiling.

### P6-MG2 strategic perspectives decision

Web Neon's read-only `get-more-perspectives` panel ([p6-mg2-perspectives](../neon/tasks/p6-mg2-perspectives.md), `neon_gdrive/from_gemini/p6-mg2-perspectives/report.md`) audited all public headers, `examples/`, `editor/`, `engine/src/`, and `engine/tests/` on `ac551141`:

- **Empirical header finding:** `getPosition()`, `getRotation()`, `getAngularVelocity()`, and all `getTight*`/`getFat*` getters already return by value; **zero** callers in the entire repository take the address of any of the 6 remaining reference-returning getters (`getLocalPosition`, `getVelocity`, `getForce`, `getVertices`, `getPublishedXAxis`, `getCachedWorldPosition`).
- **Thread-safety finding:** Parallel render culling (`SpriteRenderer` + `platformator_render_culling_worker_test`) reads `const` transforms concurrently, making `mutable aosStale` (Option B / B2) either race-prone or requiring a full pre-render sync barrier.
- **Decision (3 Option D, 1 Option C, 1 Conditional D → C; 0 votes for A/B):**
  1. **Formally retire Option A (B1 eager AoS writeback) and Option B (B2 lazy `mutable aosStale`).**
  2. **Stop movement/geometry optimization at `P6-MG1`** (after finishing the queued broad-phase wave `P5d-MC-fix`, `P5d-RA`, `P6-BP1-rev2`, `P5d-1DSAP`, `P5d-SG`), then unpark `P10` solver profiling for `many_pyramids`.
  3. **Pre-commit to Option C (`P6-CleanSoA` — value-returning getters)** as the sole SoA API contract if/when movement+geometry SoA is built (ideally unified with solver SoA in `P6-MG3`, or triggered earlier if `P6-MG1` saves `< 0.8 ms` on 65k ordinary lanes).

### Conditional Rigidbody pool design

**Deferred because D failed the timing gate.** D groups heap allocations. A 136-byte slot in a slab visits eight different offsets modulo 64, whereas a 144-byte heap stride visits four. Measure the actual stride and offsets before extrapolating. Neither a particular mutex cost nor a churn benefit has been established.

Class-specific scalar allocation and deallocation would cover the existing typed attachment, clone and deserialization paths. Making Rigidbody final would break subclassing and simplify size handling. It would still leave an ownership issue. An external caller can use [global allocation](https://eel.is/c++draft/expr.new) with `::new Rigidbody` and pass it to [raw attachment](../../engine/include/platformator/gameobject.h). Ordinary [virtual deletion](https://eel.is/c++draft/expr.delete) through Component can then select the class deallocator. A local C++ probe reproduced this lookup with a final derived class. Size alone cannot identify pool storage. Before a production trial, constrain the accepted construction and attachment routes or provide a reliable way to distinguish allocations. Exercise failed attachment on both sides of the ownership transfer.

**Conditional experiment only.** B → D also changes the spacing between GameObjects and colliders. If the placement and timing gates pass, consider a standalone control with a fieldless, fixture-private `final` subclass of Rigidbody. Use the same subclass, immediate per-body attachment and virtual destruction in both arms. Select ordinary heap or slab storage once per process, keep the allocator alive through runtime teardown and verify size, alignment, placement, identities, physics and allocation balance. This would test the effect of diverting body allocations under normal registration order. Other allocations can still move. No engine change or allocator trial is assigned.

A local C1a Release smoke test used `template<> struct ComponentTypeFor<Probe> : ComponentTypeFor<Rigidbody> {};` in the fixture and [typed attachment](../../engine/include/platformator/gameobject.h) via `addComponent<Probe>(DYNAMIC, false)`. This preserves the engine's ownership transfer before idle reconciliation. Fetch through `getComponent<Rigidbody>()`. The derived type was 136 bytes with alignment 8. Motion, explicit retirement of one body and teardown of the other passed with two allocations and two class-specific releases forwarding to the global heap. This tests dispatch only. Stay with procedural construction because [cloning](../../engine/src/physics/rigidbody.cpp) creates a base body. Verify actual placement and parity before timing. Page counts from total slot bytes divided by 4,096 omit block boundaries and alignment.

**If restricting construction later**, private constructors and a final Rigidbody would close the external construction path but require more than replacing `make_unique`. [Typed attachment](../../engine/include/platformator/gameobject.h) checks [is_constructible](https://eel.is/c++draft/meta.unary.prop) outside the friend's access context. A small compiler check confirmed the trait fails while a direct construction expression inside the friend succeeds. Keep [scene loading](../../engine/src/scene/scenecomponentio.cpp), cloning and the [JSON test](../../engine/tests/scene_io_contract_test.cpp) on a detached creation path. Deserialization calls [setId](../../engine/include/platformator/baseobject.h), which rejects registered bodies. Preserve the [failed attachment retry](../../engine/tests/object_reference_contract_test.cpp) separately from any ownership API cleanup.

An allocator shared across runtimes has to protect detached users too. A single surviving body or template could retain every slab after scene teardown. If releasing storage at zero live allocations, synchronize the entire allocation, count and release protocol and reset any free-list and block cursors. Compare a small standard-library prototype with custom storage only after evidence warrants the added lifecycle work.

### P4L-1 results

The [two-file trial](implementation.md#larger-experiments) changed private member order and matching constructor initialization. Review confirmed all initializers, including zero initialization of the component array. Compiling against each header verified 264 → 256 bytes with alignment 8 on local GCC. The public API is unchanged. The ABI changes, so consumers need matching headers and libraries. The local logs show 30 Debug passes and three passes per Release configuration.

The 36 timer-off runs under `build/physics-reports/P4L-1/` used 65,536 bodies, six workers, 144 warmup and 384 measured steps, six process pairs per scene in AB BA BA AB AB BA order. A is P5c and B is the trial on `73608f28`. All 16 counter series matched within each scene. Lane and cluster counters matched four cycles of the [diagnostic](#p5-profile-65k-results), supporting inferred splits of 320 ordinary and 64 full refresh steps. Churn remained unsplit.

| Workload | Average of process means, ms A → B | Median paired mean | Faster pairs | Median paired p95 | Ordinary | Refresh |
|---|---:|---:|---:|---:|---:|---:|
| Lanes | 5.8394 → 5.5766 | −5.11% | 5/6 | −2.48% | −5.81% | −2.26% |
| Clusters | 10.5296 → 10.0988 | −3.04% | 6/6 | −2.10% | −3.91% | −2.19% |
| Churn | 7.4952 → 7.1854 | −3.52% | 6/6 | −2.64% | — | — |

Recomputing from the raw samples, mean changes favored B in both process orders on every scene. Omitting any single pair leaves the median between −5.22% and −4.99% on lanes, −3.12% and −2.95% on clusters, and −3.97% and −3.08% on churn. One lane pair slowed by 1.87%. Tail results are less consistent. Cluster p95 changed by −2.62% in AB and +0.35% in BA. These results describe complete steps on flat, contact-free scenes. They cannot separate field locality from changes in placement or generated code.

### P4L-H review

Neon's [hierarchy control](testing.md#hierarchy-control-design) exercises two branches of [ancestor filtering](../../engine/src/core/gamemanagermutations.cpp). Cloud instrumentation reported 1,024 queued-root hits and zero stamp writes in the root batch. In the sibling batch the first leaf of each tree stamped eight ancestors, with 8,192 writes and 7,168 sibling reuses in total. Those counts agree with the code. Local Debug verification against P4L-1 passed eight pairs covering every leaf index, with 17,408 dirty visits and 16,384 transforms in the root batch and 8,192 of each in the sibling batch. Exact position checks passed. The local work probes do not independently count stamp hits.

Use the fixture for comparison only. Its per-tree construction, small working set, empty physics dispatch and callback bookkeeping limit generalization. The cloud smoke run measured only P5c. Headless execution also skips textured rendering, hence the separate local control.

### P4L-2 results

**Keep P4L-1.** The [control comparison](testing.md#p4l-2-validation) used six balanced process pairs per control in `build/physics-reports/P4L-2/`. Header traces and fixture output confirmed separate 264-byte and 256-byte consumers. Both engine scenarios matched on all 16 counters and boundary states. The contact test had 47,377–49,578 active contacts. Changes below are medians of paired percentages. Times are averages of process means.

| Scope | P5c → P4L-1 (µs) | Mean change | p95 change | Faster means |
|---|---:|---:|---:|---:|
| Root and one leaf | 238.08 → 214.05 | −9.84% | −8.15% | 6/6 |
| Siblings only | 244.72 → 248.98 | +1.76% | +2.54% | 1/6 |
| Many pyramids | 11,731 → 11,251 | −2.74% | −5.20% | 4/6 |
| Moving sprites, simulation | 655.06 → 707.68 | +3.93% | +12.05% | 0/6 |
| Moving sprites, render | 7,046.68 → 6,981.10 | −1.05% | −0.37% | 5/6 |
| Moving sprites, sum of both scopes | 7,701.74 → 7,688.78 | −0.47% | −0.05% | 4/6 |

The wrapper failed on a doubled asset path after process 25. Helium continued the 11 unstarted processes after fixing the path, despite the instruction to stop. The log records one launch per requested run. Render pair 0 straddled the interruption (+39.37% simulation). Across pairs 1–5 alone, simulation slowed in every pair (+2.92% median, +23.76 µs average), render changed by −0.73% and their sum by −0.62%. The sum uses corresponding samples before aggregation and excludes unmeasured frame work. Software rendering dominated this case. Other backends could expose the simulation penalty more clearly.

The sibling slowdown averaged 4.26 µs per 8,192 leaf updates. Many pyramids changed by −4.58% in AB and +2.24% in BA, so a solver benefit is uncertain. The [broad-phase gains](#p4l-1-results) and consistent root improvement justify keeping the two-file change with these limitations. The ABI change requires matching consumers.

### Rigidbody layout review

P4L-R1a tests a revision of Neon's R1. The recent comparison mislabeled a sleep-first arrangement as the earlier Alt-3b. The original places `activeBodyIndex` at 60, velocity at 80 and the double timer at 96. It keeps solver velocity writeback in one line at every modeled offset. Retain it as an alternative if solved movement dominates.

Local Release scratch probes using the actual Component base gave size 136 and alignment 8 for all orders. Each cell lists distinct Rigidbody lines at base offsets 0, 16, 32 and 48. The [free-body calculation](../../engine/src/physics/rigidbody.cpp) includes force, torque, velocity, angular velocity, both inverse properties, gravity and the owner pointer. The [solver](../../engine/src/physics/physicssolver.cpp) clears local indices when the graph is empty. P4L-1 GCC assembly branches around the active-index load in that case. Recheck the candidate. The [isolated fast-body path](../../engine/src/physics/physicssleep.cpp) reads island ID, linear velocity and timer.

| Access | Current | Original Alt-3b | Neon R1 | P4L-R1a |
|---|---|---|---|---|
| Free movement, empty graph | 2222 | 2122 | 2112 | 2112 |
| Solved movement | 2222 | 2111 | 2122 | 2122 |
| Fast isolated sleep | 3222 | 1121 | 1121 | 1121 |
| Repeated dynamic endpoint lookup | 2222 | 2222 | 2322 | 2222 |
| Existing dynamic contact, type + sleeping + island | 2122 | 1111 | 1221 | 1121 |
| Graph insertion, type + color mask | 1111 | 1211 | 1111 | 1221 |

R1a places sleeping and active-list state at 94–95 and moves the color mask to 124. [Repeated mapping](../../engine/src/physics/physicssolver_colored.cpp) checks awake state per contact, while [color assignment](../../engine/src/physics/physicscontacts.cpp) occurs on insertion. A dynamic body normally appears at most once in each parallel color. Repeated uses across colors need not find the same lines resident. Check graph turnover separately if existing controls rarely insert contacts. Broad-phase churn has no contacts and many pyramids disables sleeping.

Weighting by the older P4L-0 base histograms gives 1.44–1.52 lines per free movement and 1.22–1.26 per fast sleep visit for R1a. These are estimates for selected fields, with uncertain applicability after the GameObject change. They do not demonstrate actual traffic, allocator stride, false sharing or speedup. A 144-byte distance within a triple cannot establish adjacency between two rigidbodies.

### P4L-R1a results

**Advance to controls.** A is the accepted P4L-1 build. B reorders the 19 Rigidbody fields and matching constructor initializers. Both have size 136 and alignment 8 on local GCC, but the offsets change the ABI. Probes confirmed the intended layout. Both Release builds skip the active index load for an empty solver mapping. The displacement changed from 0x60 to 0x6c. Debug logs recorded 30 passing tests, including bookkeeping and the one/six-worker grid oracle. Each Release configuration passed three benchmark checks.

The [paired capture](testing.md#p4l-r1a-validation) in `build/physics-reports/P4L-R1a/` completed 48 processes in 165.44 seconds. All 16 counter series and physical boundary states matched their accepted references. Recalculation from the timer-off samples gave these results. Percentages are medians of paired changes. The AB and BA columns separate process order.

| Workload | Mean ms A → B | Mean change | Faster pairs | p95 change | AB / BA | Median range omitting one pair |
|---|---:|---:|---:|---:|---:|---:|
| Lanes | 5.4714 → 5.2721 | −2.31% | 5/6 | −2.46% | −1.52% / −10.85% | −3.09% to −1.52% |
| Clusters | 10.0038 → 9.8553 | −1.28% | 3/6 | +1.28% | −4.03% / +0.67% | −3.22% to +0.67% |
| Churn | 6.7531 → 6.6138 | −3.03% | 5/6 | −4.39% | −3.01% / −3.05% | −3.05% to −3.01% |
| Many pyramids | 11.8261 → 11.4059 | −2.26% | 3/6 | −3.64% | −8.82% / +0.34% | −4.87% to +0.34% |

Churn improved by about 3% in both orders. Lanes favored B but the magnitude varied substantially, including individual changes from −16.24% to +13.98%. Both 65k schedules matched four diagnostic cycles. Ordinary and refresh changes were −2.40% and −2.23% on lanes and −2.38% and +0.68% on clusters. Keep all pairs. These data cannot establish a cluster or contact speedup.

Many pyramids held 58,000 candidate pairs per step, yet recorded 23,372 [contact enters and 21,653 exits](../../engine/src/physics/physicsmanager.cpp) over 120 steps. The first 30 steps accounted for 15,190 enters. The active contact count changed by enters minus exits at every measured step after the first. These events show changing contacts but do not count graph operations. [This workload disables sleeping](../../engine/src/benchmark/benchmark_scenarios.cpp), and the three broad-phase workloads have zero contacts.

**Sleep fixture verification.** Following the [bookkeeping test](../../engine/tests/physics_bookkeeping_test.cpp), a scratch control built 2,048 four-box chains. Three 32-step cycles passed in candidate Debug and both matched Release builds. All 6,144 contacts remained active. All 8,192 bodies slept on step 31 and solver membership fell from 6,144 to zero. Waking every body restored membership on the next cycle's first step. Every timer and sleep flag matched the expected state after every step. This established correctness only. [P4L-R1b](testing.md#p4l-r1b-validation) measures the cost of these transitions.

### P4L-R1b results

**Inconclusive timing.** The [standalone control](testing.md#p4l-r1b-validation) in `build/physics-reports/P4L-R1b/` used the matching headers and libraries for A (P4L-1) and B (P4L-R1a). All 12 processes passed three untimed verification cycles and the final sleep checks. Each recorded 1,024 positive step samples over 32 measured cycles. The six pairs used AB BA BA AB AB BA order. Negative changes favor B.

| Scope | Mean µs A → B | Median paired change | AB median | BA median |
|---|---:|---:|---:|---:|
| Wake and re-entry | 1,851 → 1,833 | +5.06% | +18.09% | −19.33% |
| Quiet step | 539 → 556 | +1.47% | +11.73% | −2.67% |
| Sleep and removal | 1,824 → 1,871 | +2.42% | +13.44% | −6.24% |
| Whole cycle | 19,309 → 19,820 | +1.16% | +11.91% | −2.90% |

Mean idle time changed from 4.08 to 4.20 µs. The second process in every pair took 1.14–24.85% longer on average per cycle. The direction of the median difference by launch order also reversed for each individual phase, though individual pairs varied. No cause was established.

Grouping consecutive pairs after the fact gives ABBA, BAAB and ABBA. Comparing the two B process means with the two A means inside each block yields +0.97%, −3.93% and +10.72% per cycle. All samples were retained. The [follow-up](testing.md#p4l-r1c-validation) balances both block orientations and lengthens the measured window. The layout remains provisional.

### P4L-R1c results

**Small penalty in this fixture.** All 32 processes in [the longer capture](testing.md#p4l-r1c-validation) used the verified R1b binaries. The logs and 131,072 positive durations in `build/physics-reports/P4L-R1c/` passed review. Every process passed three verification cycles and ended with 8,192 bodies asleep, zero timers, 6,144 contacts and no solver members. Each block compares two process means per build. The table uses all eight blocks, separately from R1b.

| Scope | Mean µs A → B | Median block change | B slower | ABBA / BAAB medians |
|---|---:|---:|---:|---:|
| Whole cycle | 18,572.91 → 18,848.00 | +1.56% | 6/8 | +0.71% / +2.76% |
| Wake and re-entry | 1,642.94 → 1,697.04 | +2.49% | 6/8 | +1.56% / +10.11% |
| Quiet active step | 523.42 → 529.55 | +1.88% | 6/8 | +0.58% / +2.62% |
| Sleep and removal | 1,746.87 → 1,790.22 | +0.90% | 7/8 | +0.90% / +2.39% |
| Idle | 3.79 → 3.78 | +0.16% | 4/8 | +1.01% / −0.50% |

The second process was slower in 9/16 adjacent pairs. Cycle changes ranged from −2.90% to +4.98%. Omitting any one block leaves a median between +1.52% and +1.61%. The wake estimate still depends strongly on orientation. The cycle p95 median was +2.45%, with opposite signs by orientation.

The average cycle cost rose 275.09 µs. The 29 quiet steps contributed 177.67 µs (65%), wake 54.09 µs and sleep 43.35 µs. This decomposition uses means because the medians do not add. Quiet steps still solve contacts. These whole-step measurements cannot isolate sleep evaluation, solver graph edits or a cache mechanism. Churn remains the clearest win. Use one different contact workload to decide whether the downside generalizes.

### Contact turnover review

Neon's cloud probe on `257929d6` reported about 581 graph insertions plus removals per step for many pyramids (5 warmup, 60 measured) and 1,760 for smash (70 warmup, 60 measured), both at 60 Hz. These are remote observations. The local pyramid samples above give 323 enters and 293 exits per step over the first 60 measured steps, about 1.25% of active contacts combined. Contact events and graph operations measure different things. A sleeping contact can retain its geometry while losing solver membership.

R1b and R1c test synchronized removal and re-entry with fixed geometry. [Smash](../../engine/src/benchmark/benchmark_scenarios.cpp) starts with 9,600 sleeping blocks and a moving body. [R1d](testing.md#p4l-r1d-validation) measures the impact window with sleeping enabled.

The cloud review's solver estimate used only a subset of fields. Including [endpoint validation](../../engine/src/physics/physicsmanager.h), active index, awake state and [first-map force and material reads](../../engine/src/physics/physicssolvertypes.h), both layouts model 2.25 Rigidbody lines on first cached mapping and 2.00 on repeated lookup under uniform base phases. In [participation reconciliation](../../engine/src/physics/physicsbodyindexes.cpp), a dynamic list change including the owner pointer models 2.00 → 2.25 lines. These counts motivate measuring actual transitions. The proposed sprite cache-warming explanation remains unverified.

### P4L-R1d results

**Reject R1a.** Recalculation from all 1,920 complete-step samples in `build/physics-reports/P4L-R1d/` gave 12.2212 ms for A and 12.4386 ms for B across processes. The median block change was +1.61% (+193 µs). Six of eight blocks were slower. ABBA and BAAB medians were +2.09% and +1.45%. Omitting one block at a time left +1.48% to +1.74%. The descriptive p95 increased 4.34% at the median but differed by orientation (+6.15% and −0.34%).

The 32 runs matched on all 16 counter series and all three boundary states. Awake bodies rose from 1 at creation to 51 after warmup and 9,598 at the end. The measured window had 47,374 contact enters and 46,234 exits. As an exploratory split, the ratio of B to A mean step times increased by 0.42% in the first 30 steps and 2.27% in the last 30. These measurements cannot identify the cause.

The [sleep fixture](#p4l-r1c-results) and smash both favor the original layout in both orders. The [churn gain](#p4l-r1a-results) of 3.03% is worth recording, but the project needs a general default for scenes with contacts. Keep the GameObject changes. Close the Rigidbody experiment without trying another permutation.

### P4L-C review

**Defer a field reorder. Investigate dispatch alone first.** The local P4L-1 Release objects confirm an indirect call in [preparation and an indirect jump in publication](../../engine/src/physics/collider.cpp). The current layout places the shape tag next to the flags. The two changes suggested in the cloud review have very different potential.

| Ordinary moving collider | Current | Skip unused range only | Direct shape calls only | Both |
|---|---:|---:|---:|---:|
| Lanes, box | 8.222 | 7.970 | 6.492 | 6.240 |
| Clusters, circle | 7.757 | 7.514 | 6.000 | 5.757 |

Each number adds distinct 64-byte Collider lines touched during preparation to those touched during publication, weighted by the older [placement histograms](#p4l-0-results). A line may count twice and stay cached. In the box case removing the vptr read saves 0.730 modeled lines in preparation and 1.000 in publication. The latter does not read the owner pointer. The model says nothing about actual misses, code size, branch prediction on mixed shapes or elapsed time. The proposed field permutation also spreads some refresh and membership fields apart. Revisit field order after resolving dispatch.

- **Type safety.** [Collider](../../engine/include/platformator/collider.h) exposes constructors and a protected tag. Only two shape families exist in-tree. Their shape overrides are private and final, and [consumer tests](../../engine/tests/consumer/main.cpp) derive from BoxCollider. A tag check alone cannot establish the dynamic type. Audit construction, copying, assignment, cloning, deserialization and derived consumers before introducing direct downcasts. Keep existing geometry math and the preparation barrier.
- **Range lifetime.** The current inside-envelope path copies the published range into scratch. Local Release assembly reads scratch after publication even before deciding to emit structural work. A simultaneous filter change and small move can require a [membership rebuild](../../engine/src/physics/broadphase/grid.cpp) with no broad-phase sync flag. Skipping the copy solely on a clear flag can send an old scratch slot's range to the rebuild. If pursued separately, select a range only when emitting structural work. Use the prepared range for additions, pending sync and replaced bounds, and the published range for filter work without a new projection. Cover mixed edits inside the envelope with a deliberately reused slot and compare against the grid oracle.

### P4L-C1 design decision

**Proceed to a trial.** [BaseObject](../../engine/include/platformator/baseobject.h) deletes copying and assignment. The concrete constructors set the shape tag, clones create fresh concrete instances, and [scene loading](../../engine/src/scene/scenecomponentio.cpp) selects a concrete class from the serialized ID. Restrict the base constructor and make the tag immutable. Preserve subclasses of either concrete family. This also strengthens the assumptions already made by [narrow phase](../../engine/src/physics/physicsgeometry.cpp) and [raycasts](../../engine/src/physics/physicsraycast.cpp).

Local GCC accepted both a third Collider subtype claiming the box tag and a BoxCollider subtype assigning the circle tag. The proposed negative `is_constructible` checks on Collider passed simultaneously because Collider is abstract. [Compile the actual misuse cases](testing.md#p4l-c1a-validation) and verify why they fail. Neon's GCC 12.2 prototype removed the two indirect branches but grew publication code. Verify local GCC 16 output. Prediction rates and end-to-end gains remain unknown.

### P4L-C1a results

**Advance to controls.** The [implementation](implementation.md#p4l-c1a-implementation) uses an immutable shape tag for preparation and publication. The grid, validation barrier, shape math, cell ranges and stored corners are unchanged. The rejected Rigidbody files match `257929d6`.

**SDK change.** Direct subclasses of Collider can no longer call the base constructor. Derive from BoxCollider or CircleCollider for the supported shape families. The two virtual shape hooks were removed. Rebuild consumers against the matching library. Local object sizes stayed at 216, 272 and 224 bytes for Collider, BoxCollider and CircleCollider, but the vtables changed. Serialized shape IDs are unchanged.

The [subclass and scratch reuse test](../../engine/tests/physics_geometry_test.cpp) covers a derived box and a circle with offsets, rotations and nonuniform scales. All 30 selected Debug tests and three benchmark checks in each Release mode passed. The consumer and compile probes passed their expected checks. In local GNU 16.2.1 Release objects the indirect shape call and jump became tag comparisons. The two caller symbols grew from 566 to 802 bytes for preparation and 63 to 269 bytes for publication, including inlined work.

Reanalysis of all 48 [timer-off runs](testing.md#p4l-c1a-validation) in `build/physics-reports/P4L-C1a/` verified 18,432 positive complete-step samples, matching physical states and all 16 counter series against the baseline. Each scene used 65,536 awake bodies, six workers, 144 warmup and 384 measured steps. Each block compares two B process means with two A process means. Negative values favor B.

| Scene | Mean ms A → B | Median block change | Faster blocks | ABBA / BAAB | Median p95 change |
|---|---:|---:|---:|---:|---:|
| Dynamic lanes | 5.9899 → 5.4581 | −8.69% | 4/4 | −8.71% / −8.69% | −5.07% |
| Clustered circles | 11.4179 → 10.9358 | −4.18% | 3/4 | −6.55% / −1.54% | −1.90% |
| Churn | 7.2443 → 6.9161 | −4.26% | 4/4 | −4.26% / −4.78% | −6.55% |

The lane and cluster counters matched four cycles of the earlier diagnostic schedule. Inferred ordinary and refresh median changes were −10.57% and −4.74% for lanes, −5.55% and −1.67% for clusters. One cluster block was 1.43% slower and the cluster refresh medians differed in sign by orientation. These three scenes had zero contacts. Mixed dispatch and contact costs remain open. The measurements do not isolate branch prediction, cache traffic or inlining.

### Mixed-shape dispatch review

**Advance to the contact control.** The [standalone lane control](testing.md#p4l-c1b-design) shuffles equal numbers of boxes and circles while preserving axis-aligned extents. All six verification runs matched the reference occupancy and refresh schedule with zero position error at the checked steps. The three captures used the same fixture executables. Each row below summarizes four separate blocks from 16 processes with 384 measured calls each. Negative changes favor direct dispatch. Keep the sessions separate.

| Capture under `build/physics-reports/` | Governor | Median block change | Faster | Ordinary | Refresh | p95 |
|---|---|---:|---:|---:|---:|---:|
| `P4L-C1b` | powersave | +1.28% | 1/4 | +0.48% | +2.65% | +1.57% |
| `P4L-C1b-rerun` | powersave | −5.13% | 4/4 | −6.64% | −1.98% | −2.03% |
| `P4L-C1b-perf` | performance | −1.38% | 3/4 | −2.54% | +1.01% | +1.76% |

Under the C1a governor the four blocks changed by −2.17%, +3.07%, −3.49% and −0.60%. Retaining all samples gives 7.0495 → 6.9911 ms across process means (−0.83%). A small mixed-shape gain remains uncertain. The two powersave results also differ substantially, so governor choice alone cannot explain the variation.

In all 12 mixed blocks and all eight C1a lane and cluster blocks, the percentage change favored direct dispatch more on ordinary steps than on refreshes. All 48 mixed processes had their nearest-rank p95 sample on an inferred refresh step. This links the two tail observations. Refreshes include additional grid work, so the smaller relative benefit does not establish a dispatch penalty or its cause. Splits use the verified schedule, with 320 ordinary and 64 refresh steps per process.

[Movement publication](../../engine/src/physics/physicsmanager.cpp) enqueues in active-body order on these lanes. [Geometry preparation and publication](../../engine/src/physics/broadphase/grid.cpp) each use [32 logical chunks](../../engine/src/physics/physicstaskcontext.h) of 2,048 entries at this population. Six workers impose a concurrency limit. They do not divide the array into six fixed streams. The proposed shuffle gives 32,893 adjacent shape changes in slot order and 32,879 within chunks. Neither count measures branch misses. Any timing result covers the whole dispatch and inlining change.

### P4L-C1c results

**Accept C1a.** The [contact control](testing.md#p4l-c1c-validation) in `build/physics-reports/P4L-C1c/` matched all 16 counter series and all three physical boundary states against the R1a A reference. All 3,840 samples from 32 processes were retained. The mean across processes fell from 10.2219 to 10.0276 ms. Seven of eight blocks favored direct dispatch. Median change was −1.64% (−165 µs), with ABBA at −1.29%, BAAB at −2.49% and leave-one-out medians from −1.89% to −1.38%. Descriptive p95 improved 3.10% at the median. This box-only scene disables sleeping. It provides no direct evidence about mixed-shape contacts or sleeping transitions.

### P5a-R results

**Keep C1a under the [predefined churn decision rule](testing.md#p5a-r-c-churn-control).** The [range change](implementation.md#p5a-r--read-the-range-only-when-emitting-structural-work) passed three Release checks in each timer configuration. All 64 timer-off runs under `build/physics-reports/P5a-R/` matched the archived C1a B reference on all 16 counters and physical boundary states. The table uses 24,576 complete steps, 65,536 bodies and six workers. Negative values favor the candidate. Each block compares the averages of two process means per variant. The p95 column applies the same calculation to nearest-rank process p95s.

| Scene | Median mean change | Faster blocks | ABBA / BAAB mean | Median p95 change | Inferred ordinary / refresh |
|---|---:|---:|---:|---:|---:|
| Lanes | −3.26% | 7/8 | −4.20% / −1.67% | +0.18% | −4.89% / −0.04% |
| Clusters | −1.81% | 4/4 | −3.69% / −1.81% | −1.28% | −2.05% / −1.72% |
| Churn | +2.35% | 1/4 | −0.13% / +2.35% | +7.44% | Unsplit |

Lane and cluster occupancy matched four cycles of the [65k diagnostic](#p5-profile-65k-results). Churn p95 increased in seven of eight adjacent pairs and both block orientations (+5.43% ABBA, +7.44% BAAB). The ratio of mean step times increased 1.03%. As an exploratory check, splitting each process chronologically into four 96-step windows gave median block changes of −1.09%, +0.02%, +0.78% and +6.45%. The final window varied from −6.32% to +9.44%. These windows share processes and do not identify refreshes. The host load average includes the benchmark itself. Neither outside interference nor a specific phase explains the result on the evidence available.

**Independent churn control.** All 32 processes in `build/physics-reports/P5a-R-C/` matched the reference counters and states. Recomputing from 12,288 samples gave −1.40% median mean change and −1.47% median p95 change. Each metric favored the candidate in 8 of 16 adjacent pairs. Mean changes ranged from −10.98% to +10.32% across blocks. ABBA and BAAB disagreed (+1.98% and −1.40%), as did the first and second halves (−3.49% and +0.12%). The four window changes were −2.63%, +0.22%, −2.70% and −0.87%. Keep the sessions separate. Neither the initial slowdown nor the late drift reproduced. The spread still leaves a material churn cost unresolved. Close this trial without more timings. Retain the [scratch reuse regression](implementation.md#p5a-r-regression).

**Same-executable comparison.** In the first churn ABBA block the consecutive B runs fell from 6.825 to 6.191 ms (−9.30%) and p95 fell from 8.782 to 7.549 ms (−14.05%). In the independent control the two middle launches averaged 7.198 ms (A) in block 1 and 7.018 ms (B) in block 8. The outer launches averaged 6.408 ms (B) and 6.361 ms (A) respectively. The slower middle runs switched variants, producing opposite swings. These observations establish process variation. They cannot separate CPU frequency, scheduling, heap placement and engine effects. No samples were dropped.

**What the optimization saves.** The three removed 16-byte accesses total 3 MiB per 65,536 ordinary moves. The range lies between the tight bounds and the replacement flag in a 92-byte scratch slot. Enumerating all 16 base alignments for a 2,048-slot chunk gave the same distinct 64-byte scratch lines with and without the range access. A smaller instruction count or less load/store traffic can still help. In the retained Release objects the structural publication path also changed from one 16-byte load to two 8-byte loads and a combine. Its timing contribution is unknown. The exact local trial is saved in `build/physics-p5a-r-review/P5a-R.patch`. Revisit if a future change shrinks the ordinary scratch footprint or measurements can better distinguish a small effect from run variation.

**Review of the churn model.** An independent replay applied the [rotating 655 replacements](../../engine/src/benchmark/benchmark_scenarios.cpp) before each move, initialized their envelopes at the current pose and refreshed on tight-bound escape. It matched all 384 measured occupied-cell counts. Modeled post-move replacements averaged 16.013% per window, including 10,480 bodies at each measured reversal and at most 11,135 on any step. Churn never reached a full refresh in this model. At 96 steps the replacement start advances by 62,880 slots modulo 65,536. Each later window differed from the first in 92 or 93 occupancy samples. These observations support similar average work but cannot establish identical heap layouts, thermal throttling or a cache effect.

The local Debug layout has a 92-byte prepared slot, a 16-byte range at offset 72, the replacement flag at 88 and the Collider range at 200. [Chunking](../../engine/src/physics/physicstaskcontext.h) gives 11 logical chunks for 655 changes and 32 for 65,536 when parallel. A preparation-only version that omits the range write while keeping C1a publication can consume stale scratch on a simultaneous filter edit. Do not split the change in that direction.

### Collider membership research

**P4L-M — Keep the rectangle and four cached cell pointers.** The pointers occupy 32 bytes per collider, the range 16 and the count one. In seven example scenes an offline estimate put 290 of 308 authored entries in one or two cells at startup. All nine entries spanning more than four cells were axis-aligned. Those frequencies do not measure the cost of refreshing moving bodies.

An offline [trajectory](../../engine/src/benchmark/broadphaseworkload.h) replay in `build/physics-p5e-review/cache_replay.py` reproduced the [P5-profile-65k](#p5-profile-65k-results) occupied cells, dirty cells, fat replacements, adds, removals and syncs at all 96 measured steps per scene (run 0). The table counts old memberships immediately before each of the 16 full refreshes. With the current [all-or-nothing cache](../../engine/src/physics/broadphase/grid.h), losing a four-cell entry means four calls to `cells.find` when visiting the old cells.

| 65,536 bodies | One cell | Two cells | Four cells | Extra finds per refresh with two slots | Extra finds with no slots |
|---|---:|---:|---:|---:|---:|
| Dynamic lanes | 55.28% | 38.50% | 6.22% | 16,308 | 102,997 |
| Clustered circles | 58.85% | 35.89% | 5.25% | 13,766 | 99,384 |

These are modeled lookup calls, rounded to the nearest integer. A hash lookup may probe several slots. Two pointers would save 1 MiB across these bodies. With P4L-0 placement held fixed, the [dispatch model](#p4l-c-review) predicts 6.492 → 6.478 lines for box preparation plus publication and 6.000 → 6.000 for circles. Allocation patterns could change. There is insufficient evidence to spend the extra lookups.

**Raycasts.** For a published grid member, `cachedCellCount == 1` means exactly one cell. A count of zero can mean an uncached large range or a reset collider. [Ray deduplication](../../engine/src/physics/physicsraycast.cpp) could use the count through an internal Grid helper. Avoid exposing cache policy in the SDK. Only consider this separately if ray traversal is measured as a target. Check one, two, four and uncached cells, retirement, migration, failed publication and closest/all-hit agreement.

**P5e — Defer sparse coverage until a workload warrants it.** Independently checking rotated boxes against cells at four center offsets reproduced the geometric savings. A 20 × 0.1 cell box at 45° averages 236.5 rectangular memberships and 40.5 intersected cells. A tip crossing into a second column can need 21 of 40 cells. The suggested strict cutoff of less than half the rectangular count would skip that original case. Measure absolute saved work, including unnecessary candidates and dense-cell promotions, before selecting a threshold.

**Static rotation counterexample.** A scratch fixture (`build/physics-p5e-review/flip.cpp`, accepted P4L-1 Release library) used 200-unit cells, a static 4,000 × 20 box centered at (100, 100), and a radius-4 dynamic trigger at (1,100, −900). The wall rotated +45° → −45° → +45°. A 99-unit ray from (1,100, −950) along positive Y ignored triggers. The fat bounds stayed exactly equal, the rectangle stayed [−7, 7] on both axes, and the existing grid kept one candidate. Active contacts and wall hits each went 0 → 1 → 0. The two geometric footprints each touch 43 cells and share only five. The sensor's cell (5, −5) belongs only to the second footprint.

[Rotation](../../engine/src/core/gameobject.cpp) schedules geometry. [Preparation](../../engine/src/physics/collider.cpp) can reuse the envelope, so [publication](../../engine/src/physics/broadphase/grid.cpp) may emit no structural work. Even scheduling a sync is insufficient if equal rectangles still imply equal memberships. A sparse trial must invalidate on geometry edits, preserve the old footprint through validation, remove old-only cells and add new-only cells even with unchanged bounds. Retain the old representation until removal also during body-type changes, filter rebuilds and retirement. Keep dynamic coverage rectangular unless there is a conservative guarantee between refreshes.

Keep the current [grid oracle](../../engine/tests/grid_pairs_test.cpp) for rectangular coverage. A separate sparse oracle must check actual shared-cell witnesses, contact completeness against brute force and closest/all ray hits, including grazing boundaries and the flip fixture. Neither a fixed epsilon nor an arbitrary count threshold establishes correctness.

### P8a results

All ten retained processes in `build/physics-reports/P8a/` logged a first batch of one and an automatic width of 200. One default Wave 1 run checked startup. Three rounds of synthetic Wave 5 used fresh processes, rotating width order, an idle pilot and 48 warmup plus 144 measured steps each. The table averages process means and individual process p95s. Peak membership is the largest observed cell population.

| Width | Occupied cells (mean) | Peak membership | Cell work (µs) | Physics (µs) | Physics p95 (µs) | Simulation step (µs) |
|---|---:|---:|---:|---:|---:|---:|
| 200 | 2.0 | 725 | 75.83 | 129.50 | 306.59 | 152.59 |
| 13 | 31.6 | 55 | 20.13 | 78.97 | 144.04 | 103.75 |
| 5 | 167.1 | 16 | 17.23 | 71.01 | 128.43 | 93.31 |

The nine Wave 5 runs matched on all recorded gameplay summaries, the three state snapshots including drone and spark hashes, and every standard per-step counter except occupied cells. The per-step summaries contain seven fields, so identical per-step poses remain unverified. The averages were 0.42 candidates and 0.21 active contacts per step at all widths.

Width 5 was fastest in all three rounds. Width 13 saved 50.53 µs of the 58.49 µs available at width 5 with fewer cells and membership changes. Keep both as candidates for a later timer-off comparison. These instrumented results cover 1.2 seconds of measured play per process. Software rendering alone averaged roughly 4 ms per frame. The evidence supports optional startup control for small worlds. It gives no reason to change the engine default globally or add live resizing.

**Capture deviation.** Helium reported a recorder metadata failure before the first sample and deleted the aborted output before retrying, contrary to the stop-on-failure policy. Only the successful ten-process capture could be checked. Retain it as exploratory evidence. The temporary source changes were restored.

## Evidence and limits

- Historical inputs were local directories under `build/`. Series A was `thesis-native-20261221`, based on `d3affa30` with staged edits. The five recorded grid and constants file digests matched the reviewed checkout. Series B was `thesis-w6-20261221`, based on `4638e056`. The manifests have different source fingerprints. Keep them separate.
- Release, AMD Ryzen 5 7535HS, Linux, 120 Hz, one or six physical cores. Platformator includes the complete headless simulation call. Box2D 3.2.0 includes input edits and its world step. Its runner disables sleeping per body in these scenes. Platformator still evaluates sleep. These timings include more than spatial indexing.
- The offline analysis used schema 6 per-step samples and a 200-unit grid. Start at the spawn pose, publish initial padding, integrate each step, reverse before movement at the half-period, refresh only on escape, floor both ends of the padded interval and include both boundary cells. Measured lane refresh indices were inferred as `0,6,12,18,24,30,36,42,53,59,65,71,77,83,89,95`. Clusters follow another schedule. Never hardcode these indices in engine logic.
- Modeled occupied-cell totals matched 6,048 recorded Platformator steps across seven workload/size combinations, three series/worker combinations and three repetitions of 96 steps. This checks aggregate consistency. Refresh identities, individual memberships and repair counts remain inferred. The earlier interactive report and analysis were local to `build/architecture-review-20261222/`. The PMU observations came from `build/thesis-pmu-20261221/`. These files may be absent from other checkouts. No historical artifacts are required to implement the roadmap.
- The [current benchmark tooling](../../engine/benchmarks/README.md) uses schema 7. Use a fresh matched baseline for any performance claim. The historical numbers are context only.
