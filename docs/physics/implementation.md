# Implementation handoff for Gemini Helium or Neon

## First assignment

Copy this prompt into a fresh implementation session.

> Work in Platformator on the existing experiment branch. Read AGENTS.md, the shared rules and P0 in docs/physics/implementation.md, and the relevant sections of docs/physics/testing.md. Implement and test **P0 only**. Use the bounded diagnostic capture if its prerequisites are available. Return the review packet at the end of testing.md, including failure evidence if applicable. Leave your diff for review. Do not start an optimization, add an ECS, commit, push or change the thesis.

For later sessions replace P0 with the chosen task ID and include any decision from the previous review. Read just that task, its prerequisites and the common rules. [Findings and priorities](README.md) are available for context. The implementation is still pending. The instructions below describe experiments, not a mandate to land every change.

## Shared rules

- Check `git status --short --branch` and `git rev-parse HEAD`. The research baseline is `a7ded760` on `branch-for-testing-new-approach`. Use the actual reviewed starting state for comparisons. Preserve other work.
- Follow the [experimental branch guidance](../../AGENTS.md) for SDK changes and error handling. Keep serialization, editor behavior, object identities, callback order, oneTBB and physics math stable unless the selected task explicitly explores a change. Keep changes local to the task.
- For an optimization, prepare the baseline **before editing**. Follow [testing.md](testing.md) for commands, correctness and capture limits. No performance run is needed for test-only or interface-only work. Stop after the assigned task and report.
- P0 tells us where to investigate. P1 protects later grid behavior. P2 and P3 are independent candidates. If P2 wins, measure P3 against the reviewed baseline that includes P2. Distinguish the incremental effect from the combined effect.
- Stop the benchmark on its first failure or budget breach, retain partial evidence and diagnose. No retries or expanded campaigns. A failed correctness check rules out a performance claim.

### Contracts to preserve

1. **Visibility.** Keep the immediate suffix and deferred prefix of `Grid::ColliderChangeQueue` distinct. Late edits, idle registration, cancellation, retirement and failed preparation must retain their visibility rules. Validate all projected ranges before publishing any geometry. Raycasts after a rejected batch must see the previous published geometry.
2. **Pairs.** A candidate exists while at least one cell witnesses inclusive fat-bound overlap with both directional collision masks satisfied. Tight bounds and existing contacts independently govern narrow-phase scheduling. Translation inside padded bounds can still start or end contact. Keep per-endpoint geometry tracking, queue order and pending exits.
3. **Concurrency.** Grid membership changes are staged before cell workers run. A worker owns its cell and local delta sink. Global erasure, adjacency updates and pair reduction stay outside worker loops. Never mutate shared counters, vectors or the recorder concurrently. Preserve deterministic reduction and the lifetime of retired colliders through the last witness removal.
4. **Queries and identity.** Keep stable cell addresses for `cachedCells`, stable component identities for callbacks, and current raycast filtering, deduplication and tie rules. Parent translation affects child world position. Local body velocity, scale and rotation retain their existing semantics.

## P0 — Locate the expensive work

Deliver diagnostic-only batch timings and operation counts, a tested opt-in output, and one short report ranking the next experiments. Preserve production code generation when diagnostics are disabled.

Start in [benchmark.h](../../engine/src/benchmark/benchmark.h), [benchmark.cpp](../../engine/src/benchmark/benchmark.cpp), [benchmark_runner.cpp](../../engine/src/benchmark/benchmark_runner.cpp), [physicsmanager.cpp](../../engine/src/physics/physicsmanager.cpp) and [grid.cpp](../../engine/src/physics/broadphase/grid.cpp).

1. Use the existing benchmark and phase-timing compile guards together. Use a separate diagnostic record for each measured step. Prefer one optional top-level JSON field `grid_diagnostics` with named, aligned arrays in nanoseconds or counts. Keep schema 7, existing exact scope/counter key sets, summary, timing boundaries and ordinary output unchanged. If a reader checks all top-level keys, verify compatibility before choosing the extension. Avoid a second log per step.
2. Clear the current record at frame start. Accumulate multiple grid calls within the same frame. Follow the existing recorder's reset, configure, capacity, wraparound and chronological write order. Ignore out-of-frame calls. Warmup runs before configure. Keep setup, file writes and summary generation outside measured work.
3. Time the outer batch on the calling thread with a monotonic clock. Include the wait for its parallel tasks. Never sum worker durations as wall time. Use the following distinct regions.

| Suggested field ending in `_ns` | Region |
|---|---|
| `move` | `PhysicsManager::step` around `commitMovedBodies`, inclusive |
| `move_publish` | Only the serial loop following parallel movement. This is a subset of move. Record zero for the interleaved serial path. |
| `prepare`, `publish` | Each of the two `forEachChunk` calls in `Grid::updateColliderGeometry` |
| `structure` | `stageColliderRemovals` and `applyStructuralChanges` together |
| `cells`, `reduce`, `reclaim` | Separate calls within `commitCellChanges`, including any conditional skip |
| `pair_queue` | `queuePairsForNarrowPhase` including flag cleanup |
| `sleep` | Outer `updateSleepingStates` call |

4. Count actual padded-bound replacements for existing members, additions separately, dirty cells, retained-cell syncs, removals and insertions. In publication, read `replaceFatBounds` only for a slot prepared this batch. Use chunk-local totals, then reduce after join. Count pending operations before workers clear them. Keep counters off hot shared cache lines. No full-world scan. If inexpensive, bucket **touched** cells by final occupancy (0, 1–4, 5–8, 9+). Label that population explicitly. Use existing candidate and pending pair counters. Add detail only if it will decide the next experiment.
5. Test diagnostics on and off in [benchmark_contract_test.cpp](../../engine/tests/benchmark_contract_test.cpp) and extend [check_broad_phase.py](../../engine/benchmarks/tests/check_broad_phase.py) as needed. Cover reset after warmup, two calls in one frame, empty frames, ring wrap, array lengths, nonnegative values and absence when off. A clock can return zero for short scopes. Test known work counts rather than fixed durations. Verify a generated file through `benchmark_data.read_run`.
6. Use the diagnostic procedure in [testing.md](testing.md). Split steps by actual replacements, including partial refreshes if present. Report the share of refreshed bodies. Check the predicted 16 full refreshes and 80 ordinary steps for lanes. Investigate disagreements without changing the workload to fit the prediction. Compare average milliseconds per stage in each group and the contribution of each group to the mean. Do not sum nested scopes.

**Review decision.** If structural work dominates the spikes, proceed with P1 then P2 or P3. If the ordinary cost dominates, select P4 or P5 based on movement, preparation and publication timings. If serial publication, sleep or pair traversal dominates, target that measured pass separately. A timer-on capture establishes priorities only.

## P1 — Protect the grid with a dynamic oracle

Start with the unoptimized grid. Extend [grid_pairs_test.cpp](../../engine/tests/grid_pairs_test.cpp) or add an internal test to [CMakeLists.txt](../../engine/tests/CMakeLists.txt). Keep the existing tight-bound test. That test creates trigger boxes without rigidbodies, including for the circle layout.

- Use small deterministic worlds with dynamic, gravity-free **trigger** boxes and circles. Set velocity before collider attachment. Triggers let shapes cross without impulse corrections. Include an asymmetric filter case, negative coordinates, endpoints exactly on a boundary, a shape spanning more than four cells, rotation, reversal and movement inside an unchanged envelope.
- After each committed step, independently enumerate unordered live registered pairs. Compare published fat min/max values inclusively on both axes and both group/mask directions. Calculate the two inclusive cell rectangles by flooring fat coordinates divided by actual cell width. The expected witness count for an eligible overlap is the width times height of their cell-range intersection. Use small bounded coordinates and wide intermediates. Check every expected pair, total candidate count, exact witness count via the candidate pool and absence of extras. Separately check a few known poses and expected padded projections so a wrong bound cannot validate itself.
- Move a pair across cells while it remains overlapping. Verify its identity persists and it has no spurious exit/enter callbacks. Then lose the final witness. Include filter-only removal and restoration, simultaneous remove/add, replacement with a reused slot, and an empty-cell recycle. Keep expected references safe across retirement.
- Exercise one and six workers with scoped `tbb::global_control` as in [physics_bookkeeping_test.cpp](../../engine/tests/physics_bookkeeping_test.cpp). Include a case with enough queued work to cross actual dispatch thresholds. Compare outcomes by stable logical fixture identity. Keep random trials bounded and deterministic, with a failing seed, step and pair in assertion messages.

**Done** when the oracle passes on the reviewed baseline. Report baseline defects separately. Do not adjust expected behavior to hide a mismatch.

## P2 — Skip unchanged interval axes

Start after P1 if retained repairs are expensive. Limit this patch to axis selection.

1. At [geometry publication](../../engine/src/physics/broadphase/grid.cpp), compare **old published** padded min and max with the prepared replacement before overwriting. Only compare when both are valid, the member is registered, and the interval lists represent the old publication. Fall back to both axes on uncertainty, including pending resync or an earlier direct `prepareSync()`. Ignore uninitialized or stale optional scratch. Use exact coordinate comparisons.
2. Carry a two-bit mask with the structural work item and the pending retained-cell sync operation. Pass it through the same-range path and retained cells during migration. Preserve full insert/remove and filter rebuild paths. Avoid adding fields to every collider. Document any increase in pending-record stride.
3. In [GridCell::flushPendingOperations](../../engine/src/physics/broadphase/gridcell.cpp) pass the mask to [AABB::repair](../../engine/src/physics/broadphase/aabb.cpp). Keep the existing direct-call behavior equivalent to both axes. Skip unchanged list reads. A zero mask may skip repair, while publication, cell flags, range cache and narrow-phase notifications still run. Keep the original order when both axes change.
4. Extend P1 with X-only, Y-only, both, no replacement, teleport, offset/scale, filter plus movement, same-range and cross-range cases. Prove fewer axis visits using a test-only observation or diagnostic count. Never infer safe axes solely from velocity.

**Review** changed-axis counts, full-step mean, p95 and dense control. A larger pending record or extra branch might erase the benefit.

## P3 — Give small cells a compact representation

Start after P1 if cell maintenance is expensive. Keep width, padding, dispatch cutoffs and the dense interval algorithm fixed. Four is a trial threshold, unrelated to the four cached cells per collider.

### P3a — Isolate the cell interface

Add cell-level emptiness, registered-member enumeration, pair membership and overlapping-AABB visitation, initially delegating to AABB. Replace direct cell AABB access in grid membership checks, reclamation, ownerless clear, [ray traversal](../../engine/src/physics/physicsraycast.cpp) and [the raycast ordering fixture](../../engine/tests/raycast_test.cpp). Keep standalone AABB regression tests on the dense implementation. Preserve the tie fixture's two opposing visit orders and final lower-ID hit. Test both ways. This is a behavior-preserving patch.

### P3b — Implement small cells and promotion

Use up to four inline `Collider*` entries, count and a six-bit previous-overlap mask. A nullable owning pointer to the existing non-movable AABB can represent dense storage. Keep the GridCell object stable. Avoid embedding a full dense instance in the small form or allocating either interval chunk until promotion.

For a small cell flush, use this sequence.

1. Decode the **previous** overlap mask against the old slot order into up to six canonical pair keys. Geometry and masks may already contain new values. Recomputing the old set from collider fields would lose exits.
2. Apply unique removals, retain sync members, then process additions. A filter edit can remove and re-add the same collider. Use the final distinct member count to decide promotion. Never write a fifth member into a four-slot array. Preserve the existing flush cleanup guard, pending index reset and scratch reuse.
3. With at most four members, enumerate unordered pairs and use the exact [dense filter and fat bounds predicate](../../engine/src/physics/broadphase/aabb.cpp). Compare sets by endpoint identity across slot changes. Emit −1 for each lost witness, +1 for each gained witness. Store a new mask in the final slot order. For queries, check current **tight** bounds, and preserve the ordering needed by the raycast fixture, including equal projections.
4. For promotion, construct an empty dense AABB and populate it once with every final member. A simple approach is to emit −1 for all old small witnesses and let the dense batch emit +1 for all final witnesses. Both sets must reach the **same deferred reduction**. Do not also emit a separate set difference. Ensure no intermediate loss is externally visible. Preserve the AABB owner and begin/end batch lifetime. Keep it dense until empty.
5. Use the existing worker-local `PairDeltaCollector::recordTo` path. Pass a local sink into the flush or expose a narrow internal accessor. The serial grid code owns `pairDeltasPending`. Never call the global candidate reducer from workers. Continue summing deltas across cells before changing global witnesses.
6. Reset mode, member count, mask and stale pointer slots on recycle. Release dense storage at the chosen empty/recycle boundary. Check ownerless teardown and pending retirement. Keep the collision cache valid when a cell changes mode.

**Tests.** Force 0→1→4→5, a bulk insertion directly into dense mode, a promotion with an existing overlapping pair, dense→empty→recycled small, 4→4 replacement and a cross-cell transfer during promotion. Check pair witnesses, order, callbacks and raycasts through both modes. Verify small cells allocate no dense chunks. Compare the full P3b change with P3a.

### P3c — Decide whether to keep the design

Use P0 data if available to compare dense allocations, promotions, touched-cell occupancy and timing. Check the full-step result with diagnostics off. The goal is lower refresh cost without a material loss in clustered scenes. If evidence is mixed, report the tradeoff. Do not automatically tune thresholds or add demotion logic.

## Later assignments

Select one only after reviewing the earlier results. Each is a separate experiment.

| ID | Implementation boundary | Checks and decision |
|---|---|---|
| P4 | Trial [type-specific stable blocks](../../engine/src/core/slotpool.h). First inventory allocation, clone, user-owned attachment, failed attachment, deletion and retirement routes. Pair allocation and destruction by provenance. Keep external components and typed deletes safe. Preserve iteration order and math. | Run lifecycle, scene, reference and template tests plus P1. Compare lanes and churn. Pool storage must outlive every object. Abandon if pointer stability or teardown cannot be preserved. |
| P5a | Preserve the translation distinction from [prepareBodyMovement](../../engine/src/physics/physicsmanager.cpp) through geometry staging. Cache orientation-dependent extents and rotated offset only after success. Full invalidation wins over translation when edits coalesce. Rebuild vertices from the new center and cached frame without cumulative drift. | Cover rotation plus translation, scale, offset, dimensions, reparenting, direct sync, mixed shape slot reuse and invalid ranges. Preserve [getVertices and getFaceEdge](../../engine/include/platformator/boxcollider.h) and concurrent read safety. |
| P5b | Separately test avoiding adjacency reads when the candidate pool is empty **after** structural work. Consume every immediate entry once. Leave deferred entries and existing pending events intact. | Empty→nonempty during the batch, pending removals, filter changes, failed preparation and callback mutations. Drop if the residual flag pass dominates. |
| P6 | Pick one measured pass. Start with persistent dense proxies for published bounds or active movement data. Use stable handles at boundaries, owner-maintained dense indices internally, and repair moved indices on swap removal. Keep one authority per field and publish changed poses only. | Prove spawn, retire, sleep/wake, body type changes, nested translation, teleport and raycast visibility. Include handoff and scatter costs in full-step time. Avoid copying the entire world every tick. |
| P7 | If candidate traversal dominates, move optional collision storage to a stable pool. Account for [parallel contact creation](../../engine/src/physics/physicsnarrowphase.cpp), e.g. worker-owned staging and serial commit. Preserve existing contacts across frames. | Verify warm-start impulses, triggers, loss of final witness, sleep, removal, event order and reuse. Compare clustered circles with a real contact container. |
| P8 | Measure the actual first batch, chosen width and occupancy in Swarm Relay. If warranted, trial one explicit pre-registration width hint or a bulk construction boundary. | Preserve idle query semantics, scene loading and world reset. Compare the same arena and motion. Avoid dynamic resizing in this trial. |
| P9 | Optional gameplay study. Compare one Swarm Relay steering loop with a Flecs query over movable records. Keep oneTBB physics and the same input, recycling, output and sync boundary. | Include handoff cost and assess how much registration code disappears. Document hierarchy, template, reference and editor migration costs before recommending a dependency. |

For P6–P9, write a focused design for the selected experiment before broad production changes. The roadmap does not authorize an engine rewrite or a new dependency on its own.
