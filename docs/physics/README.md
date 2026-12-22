# Physics performance findings and roadmap

22 December 2026 · Initial review at `a7ded760` on `branch-for-testing-new-approach` · Updated through P3f-2

**Keep the four-member inline cells and the dense repair change. Next, measure the work done when publishing body movement.** Retain the GameObject and component model while investigating this cost.

Start with the [roadmap](#roadmap), [implementation handoff](implementation.md) and [test and measurement guide](testing.md). The initial measurements and memory model below predate the small-cell change.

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

The cluster captures have 86,016–92,160 candidates and zero physical contacts at 65,536 bodies. Each [ColliderPair](../../engine/src/physics/colliderpair.h) embeds an 80-byte Collision in a 160-byte record. That reserves 6.56–7.03 MiB for collision fields alone. It also avoids allocation on contact creation. A separate pool could reduce the candidate stride but increase cost for real contacts. Require a contact-heavy control.

### 4. Initial grid sizing depends on how the world is built

[Initial sizing](../../engine/src/physics/broadphase/grid.cpp) falls back to 200 units for fewer than 32 colliders. A larger first batch uses a sampled median extent, multiplied by 7.1, rounded up and clamped to at least 13. [Scene loading](../../engine/src/scene/scenebuilder.cpp) can assess a batch. Attaching the first collider while idle can commit the fallback immediately. [Swarm Relay](../../examples/swarm_relay/game.cpp) creates the pilot first in a [78 × 48 arena](../../examples/swarm_relay/presentation.h). Much of the arena could occupy one cell. Check actual occupancy before proposing a per-world hint or explicit bulk initialization. This is a code-based prediction.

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

**Resume at P4a.** The reviewed state includes the P3b test corrections, P3d diagnostics, P3e optimization and P3f-2 mixed workload and plotting support. Preserve those changes if they are still uncommitted. Review each experiment separately.

| Task | Deliverable | Decision after review |
|---|---|---|
| P0–P1 | Stage diagnostics and a dynamic pair and witness oracle | Retained. Use both to assess subsequent changes. |
| P2 | Skip unchanged interval axes | Rejected. Exclude this trial from later baselines. |
| P3a–P3c | Inline cells for up to four members, dense promotion | Accepted. Preserve deferred geometry and filter visibility during promotion. |
| P3d | Measure dense-cell work and witness cancellation | Diagnostics accepted. The reconstruction below motivates a repair-only experiment. |
| P3e | Suppress temporary overlap endings during dense interval repair | Accepted. Keep unconditional removal on structural exits. |
| P3f-1, P3f-2 | Longer lane control and mixed-size, opposing-motion clusters | Completed. Keep P3e within the tested scope. |
| P3g | Per-cell reconciliation of affected pairs after the batch | Deferred. Reopen if a workload shows expensive residual same-cell churn. |
| **P4a** | Profile movement preparation and serial publication | Select one measured target before changing data layout or queues. |
| P4b | Optional type-specific block allocation trial | Investigate if locality evidence warrants it. Preserve identity and order. |
| P5 | Translation-specific geometry and separately measured queue cleanup | Target ordinary steps without compromising publication. |
| P6 | Persistent dense active-body or proxy storage | Escalate only if pointer walks still dominate after smaller changes. |
| P7 | Separate candidate and contact storage | Require pair traversal evidence and a contact-heavy comparison. |
| P8 | World sizing experiment | Confirm fallback grid behavior in a real game first. |
| P9 | Optional gameplay ECS trial | Decide on gameplay ergonomics, compatibility and measured end-to-end cost. |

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

### Why investigate publication next?

The following diagnostic shares use the accepted P3e implementation. Each share divides pooled stage time by pooled complete-step time. Publication is included in movement.

| Workload | Diagnostic source under `build/physics-reports/` | Movement | Serial movement publication |
|---|---|---:|---:|
| Lanes | P3e-diag, three runs | 32.22% | 16.62% |
| Clusters | P3e-diag, three runs | 27.42% | 12.88% |
| Mixed clusters | P3f-2-diag, B only | 27.98% | 11.99% |

All three recorded 16,384 successful collider sync enqueues per measured step. The existing timer covers the whole serial loop. It cannot identify the individual cost of sprite visibility checks, body lookups or enqueueing. P4a will measure path frequency and separate the parallel batch from serial work before selecting an optimization.

## Evidence and limits

- Historical inputs were local directories under `build/`. Series A was `thesis-native-20261221`, based on `d3affa30` with staged edits. The five recorded grid and constants file digests matched the reviewed checkout. Series B was `thesis-w6-20261221`, based on `4638e056`. The manifests have different source fingerprints. Keep them separate.
- Release, AMD Ryzen 5 7535HS, Linux, 120 Hz, one or six physical cores. Platformator includes the complete headless simulation call. Box2D 3.2.0 includes input edits and its world step. Its runner disables sleeping per body in these scenes. Platformator still evaluates sleep. These timings include more than spatial indexing.
- The offline analysis used schema 6 per-step samples and a 200-unit grid. Start at the spawn pose, publish initial padding, integrate each step, reverse before movement at the half-period, refresh only on escape, floor both ends of the padded interval and include both boundary cells. Measured lane refresh indices were inferred as `0,6,12,18,24,30,36,42,53,59,65,71,77,83,89,95`. Clusters follow another schedule. Never hardcode these indices in engine logic.
- Modeled occupied-cell totals matched 6,048 recorded Platformator steps across seven workload/size combinations, three series/worker combinations and three repetitions of 96 steps. This checks aggregate consistency. Refresh identities, individual memberships and repair counts remain inferred. The earlier interactive report and analysis were local to `build/architecture-review-20261222/`. The PMU observations came from `build/thesis-pmu-20261221/`. These files may be absent from other checkouts. No historical artifacts are required to implement the roadmap.
- The [current benchmark tooling](../../engine/benchmarks/README.md) uses schema 7. Use a fresh matched baseline for any performance claim. The historical numbers are context only.
