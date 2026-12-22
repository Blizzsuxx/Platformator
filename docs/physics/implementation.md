# Implementation handoff for Gemini Helium or Neon

## Current assignment

**Next task for Helium is P4a-2c (C1), deferred index writes against B1.** P4a diagnostics, P4a-1 and their test fixes are in `0c5a5da4`. Preserve the reviewed A1, B1 and P4a-2b-fix changes even if still uncommitted. Follow the [workflow](../../AGENTS.md#optimization-workflow). P3g remains deferred. The public `Collider::prepareSync()` was removed during P3b.

The filter-edit and [pair-order](testing.md#p4a-2b-fix) corrections passed. First establish the post-solve failure and retry test on B1. Then change only the timing of index writes for B1's known-unique insertion path. Use the [queue invariants](#queue-invariants-established-during-review), the [P4a-2c failure boundary](#conditional-experiments-after-a1-review) and [C1 validation](testing.md#p4a-2c-validation). Stop for review after one focused comparison.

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

### P3d — Dense-cell diagnostics (reviewed)

The [roadmap](README.md#roadmap) records the cancellation model. If the local script and saved P3d JSON are available, run `python3 -B build/p3d_witness_review.py` from the repository root. It reconstructs the original clustered workload offline. Its assertions describe the **baseline**. Use its 91,492 local witness changes per run as a prediction for P3e. The script and reports live under ignored `build/` and may be absent in a fresh checkout.

### P3e — Suppress temporary endings during dense repair

**Question.** Can we avoid erasing a surviving cell pair and emitting a cancelling −1/+1 while preserving every real exit? The test concerns final published geometry. It must work for any legal displacement and collider size. The performance benefit depends on how often temporary separations occur.

1. **Establish the invariant first.** Trace [Grid geometry publication and cell commit](../../engine/src/physics/broadphase/grid.cpp), [dense cell flush order](../../engine/src/physics/broadphase/gridcell.cpp) and [AABB repair](../../engine/src/physics/broadphase/aabb.cpp). Confirm that removals precede retained-member repairs and additions follow them. At an eligible crossing both endpoints must remain in this cell and have valid published bounds for this commit. A deferred edit can leave a collider's live settings ahead of the grid. Check standalone AABB callers as well. Document a counterexample if the invariant fails.
2. **Keep the decision local.** In [SegmentedIntervalList::swap](../../engine/src/physics/broadphase/segmentedintervallist.cpp), examine the end branch for opposite endpoint types on different colliders. After the slot and checkpoint updates, suppress only the repair-generated end when both final fat boxes still overlap inclusively and both directional filters allow the pair. Keep the existing begin path. The subsequent begin will find an existing pair. If the predicate or publication guarantee fails, use the existing end path. Preserve existing behavior for deferred filters. A narrow internal helper is fine.
3. **Keep actual exits unconditional.** Explicit removal also calls `AABB::axisOverlapEnd`. Never apply this shortcut there. Departure from a cell, retirement and filter rebuilds must remove witnesses even when geometry overlaps. Keep promotion, small cells, endpoint ordering, chunk checkpoints, worker-local sinks, global sorting and cross-cell reduction unchanged. Avoid new storage, speed thresholds and padding changes.
4. **Verify the mechanism.** Force dense storage. Move two overlapping boxes together far enough that the first repaired interval misses the other's old interval while their final bounds overlap. Observe raw deltas before global reduction in a focused test or diagnostic. A surviving candidate alone would also pass before the change. Check exact per-cell pair membership, witness counts, identity and callback counts through the batch.
5. **Exercise the boundaries.** Cover both repair orders and directions, X, Y, diagonal motion, unequal sizes, large displacements, touching endpoints, real separation and entry, mixed repair/removal, chunk boundaries, and departure from just one shared cell. Include deferred filter disable, enable and cancellation, motion during pending edits and promotion. Reuse existing fixtures for already covered cases. Run the P1 oracle with one and six workers where available.
6. **Decide on evidence.** Follow [P3e validation](testing.md#p3e-validation). Any behavioral difference blocks acceptance. Report lower raw work separately from measured speed. A reproducible cluster gain with stable lanes justifies a P3f check. If adding the predicate costs as much as it saves, report the tradeoff and stop. If no safe local predicate exists, report the smallest failing case before changing strategies.

### P3f — Check sensitivity to size and speed (completed)

P3f-1 used a longer paired lane control. P3f-2 added [mixed clusters](../../engine/src/benchmark/broadphaseworkload.h) with opposing row directions, mixed diameters and staggered refreshes. The [reviewed results](README.md#why-keep-p3e) support retaining the repair change. Keep the original four scenarios available for historical comparisons.

### P3g — Optional deferred pair reconciliation

Revisit this if repair-time suppression is unsafe or significant same-cell churn remains. A cell worker could collect canonical pairs affected by endpoint crossings, deduplicate them, then compare previous pair membership with final eligible overlap once per affected pair after the batch. Emit only actual changes to the existing worker-local sink. Preserve structural exits, deferred filters, survivor identity and cross-cell reduction. Summing raw X and Y crossings cannot establish two-axis overlap. Compare the cost of temporary storage, key insertion and the extra pass against the reviewed approach. Consolidating already-emitted deltas alone still pays for the cell's temporary hash erases and insertions.

## P4a — Locate movement and publication costs (completed)

**Decision.** Determine how much movement time is spent in the parallel batch and the following serial loop, and which side effects the serial loop actually performs. Select one next experiment. Leave movement, queueing, component storage and rendering behavior unchanged.

1. Trace [commitMovedBodies](../../engine/src/physics/physicsmanager.cpp) through integration, `prepareBodyMovement` and `publishBodyMovement`. Trace [sprite visibility invalidation](../../engine/src/core/gamemanagermutations.cpp), [collider queue insertion](../../engine/src/physics/broadphase/grid.cpp) and [indexedAdd](../../engine/src/core/membership.h). Identify worker-owned writes, main-thread side effects, the immediate/deferred queue boundary and publication order. Distinguish the fused serial path from the parallel path. Check the cost of benchmark-only counter calls when interpreting timings.
2. Extend the existing optional `grid_diagnostics` under both P0 compile guards. Keep `move_ns` inclusive and `move_publish_ns` scoped to the post-join loop. Add calling-thread wall time around the existing `parallel_for` including its wait, and around the interleaved serial path. Compute the unassigned remainder offline. Preserve the existing loop order, scheduler, math, thresholds, scratch layout and timer-off output. Avoid per-body clocks, worker writes to the recorder and summing worker durations.
3. Count bodies visited, unchanged bodies, changed isolated roots and changed fallback bodies. For changed bodies, distinguish translation only, rotation only and both. Count isolated-root results with a collider to sync. Use existing results and serial local totals with one reduction per batch. Avoid another object traversal. Distinguish requests from successful insertions. The existing `queued_sync_count` covers the entire step and can include other sources.
4. Determine how often publication encounters an already-dirty visibility cache versus a sprite lookup, and how often it actually invalidates visibility. Scope counts to movement. Prefer a local tally of the existing branch outcomes. Avoid repeated component lookups or a recorder call for each body. If these outcomes cannot be collected without materially changing the path, use a focused test probe and document the limit.
5. Preserve published transforms, parent/child propagation, translation and rotation flags, existing dirty flags, duplicate suppression, callback order, sprite invalidation and worker safety. Exercise empty, serial and parallel paths. Test unchanged, rotating, translated, parented and collider-free objects as applicable. Use targeted fixtures for rendering and fallback paths that headless lanes cannot cover.
6. Follow [P4a validation](testing.md#p4a-validation). Report nested times, path counts and measurement limitations. Counts establish frequency only. If costs within a fused loop remain ambiguous, propose a single controlled experiment that can distinguish the leading explanations. Avoid claims about individual instructions, cache misses or speedups from aggregate times.

### P4a-1 — Skip redundant visibility work (accepted)

Keep the [post-join loop](../../engine/src/physics/physicsmanager.cpp) in awake-dynamic then moving-kinematic order. An unchanged body needs no publication. When visibility is already dirty, a changed isolated root-leaf body can publish from `bodyChanges` and `fastColliders` alone. Preserve transform work counts even for a null collider. When clean, keep checking moving objects until a registered sprite invalidates visibility. A fallback body can cause this transition too. Only [rendering](../../engine/src/rendering/spriterenderer.cpp) clears it.

The reviewed tests cover clean and dirty visibility, one and multiple workers, mixed motion and hierarchy. Keep optional collider vertices in the render comparison and the fixed 260 dynamic + 40 kinematic fixture above the parallel threshold. See the [measured result](README.md#why-keep-p4a-1).

## P4a-2 queue design

### P4a-2a benchmark accounting

Compare A0 (accepted P4a-1) with A1 (batched accounting). Under `PLATFORMATOR_ENABLE_BENCHMARKS`, tally successful isolated movement insertions locally and add their total to `QueuedSyncCount` once per movement batch. Preserve the count on exceptional exits, across multiple phases and through frame resets. Keep ordinary requests outside that tally accounted for exactly once. The counter must work with phase timings disabled.

Keep [indexedAdd](../../engine/src/core/membership.h), per-collider insertion, duplicate checks, immediate index assignment, visibility handling, scratch layout, TBB scheduling, work probes and schema 7 unchanged. Keep accounting out of benchmark-disabled builds. No pre-reservation, bulk transfer, deferred indices or geometry changes in A1. Stop with the [review packet](testing.md#review-packet).

### Queue invariants established during review

- **At entry.** In [PhysicsManager::step](../../engine/src/physics/physicsmanager.cpp), pre-solve synchronization drains dirty transforms and pending grid changes, including the deferred prefix. A kinematic position correction triggers another refresh. The dynamics solver adds no queue entries. Both queues are empty on normal entry to `commitMovedBodies`. This holds at that boundary only.
- **Isolated results.** The [active lists](../../engine/src/physics/physicsbodyindexes.cpp) are disjoint. Each live object has at most one Rigidbody and one Collider. A non-null `fastColliders[i]` identifies a unique registered collider with dirty geometry on an isolated root-leaf outside the transform queue. Later subtree synchronization cannot revisit it. Unchanged bodies, collider-free bodies and rotations of centered circles can produce null slots.
- **Fallback.** A rotating child can enqueue immediately. Its translating parent can later cause [subtree synchronization](../../engine/src/core/gamemanagermutations.cpp) to request the same child again. Keep fallback indices valid immediately and suppress that duplicate. Preserve the ordering of fallback entries relative to isolated entries.
- **Order and lifetime.** The [queue](../../engine/src/physics/broadphase/grid.h) owns a deferred prefix and immediate suffix. Indices are absolute positions in the full vector. Cancellation, membership queries and duplicate suppression rely on them. [Parallel pair collection](../../engine/src/physics/broadphase/grid.cpp) uses the earliest eligible endpoint to own each pair. Preserve structural processing, pending pair order, callbacks and retirement safety.

### Conditional experiments after A1 review

Select one change at a time. Keep accounting equivalent on both sides of every engine comparison. Continue only when the evidence justifies the added complexity.

1. **P4a-2b — Simplify serial insertion.** Target the already-dirty isolated branch in the post-join loop. Give proven unique non-null results a small internal append operation. Assert the invalid index in Debug, append in existing order, then immediately assign the absolute queue index. Preserve A1 accounting, diagnostic categories and work probes. Keep ordinary insertion for hierarchy, clean visibility and the fused serial path. Leave allocation policy, scheduling and geometry unchanged. Compare with A1. If this is sufficient, stop here or consider P5a.
2. **P4a-2c — Defer isolated index writes.** First try the existing ordered publication loop. Append just the eligible pointers to the queue while preserving P4a-1 visibility behavior. Leave fallback fully indexed. In `Grid::publishGeometryRange`, after the validation barrier, assign each outstanding index using the deferred prefix size plus the local position. Ensure all indices are valid before pair collection. Compare with the reviewed immediate-index path.
3. **P4a-2d — Optional bulk transfer.** Only if pointer traversal still matters, compare a contiguous copy for dense eligible batches with the existing mixed loop. Keep eligibility detection separate from the indexing experiment. Neither `parallel_reduce` nor fixed chunk summaries have demonstrated a benefit over scanning the existing pointers. Avoid assuming a vector swap is free. Swapping with an empty queue makes the next scratch resize initialize 128 KiB of pointers at 16,384 bodies on this build. A separate parallel indexing pass adds another launch and wait.

**Failure boundary for P4a-2c.** A post-solve projection can fail after movement has populated the queue. Track whether any indices are outstanding. A single non-throwing scope guard should cover the first unindexed append through post-solve refresh in `PhysicsManager::step`. Starting it in `updateColliderGeometry` alone misses earlier exits during movement or transform synchronization. On unwind, repair outstanding membership in place before [AfterStep reconciliation](../../engine/src/core/gamemanager.cpp) or any caller can inspect, defer, cancel or retry. Clear the outstanding state after successful index publication. Never publish partially validated geometry. See [queue recovery tests](testing.md#queue-recovery-tests).

If a focused queue trial is inconclusive, regresses mixed workloads or needs disproportionate recovery machinery, prefer the simpler reviewed path and consider P5a. A winning engine change can later be checked against P4a-1 with benchmarks compiled out and an external timer. This is a separate follow-up.

## Later assignments

Select one only after reviewing the earlier results. Each is a separate experiment.

| ID | Implementation boundary | Checks and decision |
|---|---|---|
| P4b | Optional trial of [type-specific stable blocks](../../engine/src/core/slotpool.h) if the P4a review points to locality. First inventory allocation, clone, user-owned attachment, failed attachment, deletion and retirement routes. Pair allocation and destruction by provenance. Keep external components and typed deletes safe. Preserve iteration order and math. | Run lifecycle, scene, reference and template tests plus P1. Compare lanes and churn. Pool storage must outlive every object. Abandon if pointer stability or teardown cannot be preserved. |
| P5a | Preserve the translation distinction from [prepareBodyMovement](../../engine/src/physics/physicsmanager.cpp) through geometry staging. Cache orientation-dependent extents and rotated offset only after success. Full invalidation wins over translation when edits coalesce. Rebuild vertices from the new center and cached frame without cumulative drift. | Cover rotation plus translation, scale, offset, dimensions, reparenting, direct sync, mixed shape slot reuse and invalid ranges. Preserve [getVertices and getFaceEdge](../../engine/include/platformator/boxcollider.h) and concurrent read safety. |
| P5b | Separately test avoiding adjacency reads when the candidate pool is empty **after** structural work. Consume every immediate entry once. Leave deferred entries and existing pending events intact. | Empty→nonempty during the batch, pending removals, filter changes, failed preparation and callback mutations. Drop if the residual flag pass dominates. |
| P6 | Pick one measured pass. Start with persistent dense proxies for published bounds or active movement data. Use stable handles at boundaries, owner-maintained dense indices internally, and repair moved indices on swap removal. Keep one authority per field and publish changed poses only. | Prove spawn, retire, sleep/wake, body type changes, nested translation, teleport and raycast visibility. Include handoff and scatter costs in full-step time. Avoid copying the entire world every tick. |
| P7 | If candidate traversal dominates, move optional collision storage to a stable pool. Account for [parallel contact creation](../../engine/src/physics/physicsnarrowphase.cpp), e.g. worker-owned staging and serial commit. Preserve existing contacts across frames. | Verify warm-start impulses, triggers, loss of final witness, sleep, removal, event order and reuse. Compare clustered circles with a real contact container. |
| P8 | Measure the actual first batch, chosen width and occupancy in Swarm Relay. If warranted, trial one explicit pre-registration width hint or a bulk construction boundary. | Preserve idle query semantics, scene loading and world reset. Compare the same arena and motion. Avoid dynamic resizing in this trial. |
| P9 | Optional gameplay study. Compare one Swarm Relay steering loop with a Flecs query over movable records. Keep oneTBB physics and the same input, recycling, output and sync boundary. | Include handoff cost and assess how much registration code disappears. Document hierarchy, template, reference and editor migration costs before recommending a dependency. |

For P6–P9, write a focused design for the selected experiment before broad production changes.
