# Implementation handoff for Gemini Helium or Neon

## Current assignment

**P5c — Skip redundant isolated-body sleep timer resets.** B1 production code matches `f83785f5`. The P5a-1 rollback, geometry test correction and [B1 diagnostic profile](README.md#why-try-p5c-first) passed review. Preserve the retained tests, docs, AGENTS.md and existing runners and reports. Follow the [workflow](../../AGENTS.md#optimization-workflow).

1. Verify the preserved timer-off B1 runner and establish the targeted sleep tests on B1.
2. Make only the [P5c change](#p5c--sleep-timer-resets). Follow [P5c validation](testing.md#p5c-validation) for one timer-off comparison, then stop for review. Leave P8 queued.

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

Later candidates require separate review. Check optimized code before changing range loads. Filter-only work still needs the published range and a pending broad-phase sync can require a projected range inside the old envelope. For a translation-only trial, consider using already published shape fields before adding caches. Shape edits must win when combined with movement and survive rejected batches. Check direct sync, hierarchy, centered and offset circles, registration and mixed scratch reuse. Devirtualization remains a separate question.

## Experiments after profiling

The [diagnostic checkpoint](testing.md#post-p5a-1-diagnostics) is complete. Only P5c is assigned.

### P5c — Sleep timer resets

In [updateSleepingStates](../../engine/src/physics/physicssleep.cpp), change only the awake dynamic loop for bodies with an invalid island ID. Evaluate isBodyQuiet once. Skip advanceSleepTimer only when the body exceeds a quiet threshold and its current timer is already zero. A slowly moving body may still be quiet. Preserve the existing call for quiet accumulation and genuine resets. Leave the shared helper and island evaluation unchanged. Check generated code for the extra read, branch and avoided calls to advanceSleepTimer and [setSleepTimer](../../engine/src/physics/rigidbody.cpp). Keep the public setter's input validation. Preserve quiet-body accumulation, resets from a positive timer, sleep threshold crossings, wake-up, moving kinematics, islands and deterministic deferred membership updates. Test those transitions at one and six workers. Keep scheduling unchanged. Judge by full-step time including the cost of the check.

### P5b — Pair queue

If pair queueing remains material, distinguish the serial empty-world path from the path with candidates. In [queuePairsForNarrowPhase](../../engine/src/physics/broadphase/grid.cpp), test one mechanism at a time.

- With no candidates **after** cell processing, compare skipping adjacency reads while still consuming every immediate entry. If clearing queue indices and dirty flags dominates, measure a parallel clear separately, including dispatch and join costs.
- A single unrelated candidate disables the shortcut. Include a mixed fixture with isolated movers and a persistent pair. Consider a per-collider adjacency bit only if such workloads demonstrate material unnecessary traversal. Audit insert, final removal, swap removal, retirement, reset and both clearAll paths. In Debug check equality with adjacency non-emptiness at stable boundaries. Avoid duplicating state without a measured benefit.
- Verify zero-to-nonzero and nonzero-to-zero transitions, pending exits, deferred edits, failed projection and callback changes. Preserve order and the earliest eligible endpoint rule. Never clear indices while pair workers can still read them.

### P8 — Check world sizing early

**Proposed direction, deferred until selected.** Keep the width fixed during play. If exposing manual control, prefer an optional `RuntimeOptions::gridCellSize` in world units, supplied before constructing the runtime. No live setter, automatic rebuilding or general mutation batching in this trial. Preserve [automatic selection](README.md#4-initial-grid-sizing-depends-on-how-the-world-is-built) when unset. The 13-unit floor belongs to the heuristic. Explicit values below it are meaningful for small worlds.

- Validate a finite positive override once at the options boundary. Keep the configured value for the runtime lifetime and the selected width for the current scene. Use the same selection rule for first procedural publication and [staged scene validation](../../engine/src/scene/scenebuilder.cpp). [Scene commit](../../engine/src/core/gamemanagerscene.cpp) installs the validated width after clearing the old grid. Avoid initializing twice or silently losing the override after a clear. Keep idle attachments queryable immediately.
- Test automatic and explicit modes, an idle first attachment, negative coordinates, multi-cell queries, first scene via constructor, reload, failed scene preparation preserving the live scene, clear and repopulation. Preserve existing projection errors. Extremely small widths can produce expensive cell spans even when the projected indices fit.
- For a later diagnostic, check [Swarm Relay](../../examples/swarm_relay/README.md) startup, first batch and selected width. Record actual active counts, occupied cells, maximum and typical cell membership, candidates, structural adds/removes, cell repairs and physics time. Compare the default with fixed 13 and 5 in separate fresh runtimes only if warranted. Use the same deterministic input and seed and verify equivalent contacts and gameplay. Confirm the full wave actually spawned before sampling. The normal reset starts with `WaveSizes.front()`. Keep temporary instrumentation outside the public API and follow the shared capture limits.

## Larger experiments

Write a focused design before any storage or ownership change. Keep the [gameplay ECS study](README.md#architecture-decision) separate from physics.

| ID | Implementation boundary | Checks and decision |
|---|---|---|
| P4b | Optional trial of [type-specific stable blocks](../../engine/src/core/slotpool.h) if fresh measurements implicate scattered object access. First inventory allocation, clone, user-owned attachment, failed attachment, deletion and retirement routes. Pair allocation and destruction by provenance. Keep external components and typed deletes safe. Preserve iteration order and math. | Run lifecycle, scene, reference and template tests plus P1. Compare lanes and churn. Pool storage must outlive every object. Abandon if pointer stability or teardown cannot be preserved. |
| P6 | Pick one measured pass. Start with persistent dense proxies for published bounds or active movement data. Use stable handles at boundaries, owner-maintained dense indices internally, and repair moved indices on swap removal. Keep one authority per field and publish changed poses only. | Prove spawn, retire, sleep/wake, body type changes, nested translation, teleport and raycast visibility. Include handoff and scatter costs in full-step time. Avoid copying the entire world every tick. |
| P7 | If candidate traversal dominates and measurements implicate record density, move optional collision storage to a stable pool. Account for [parallel contact creation](../../engine/src/physics/physicsnarrowphase.cpp), e.g. worker-owned staging and serial commit. Preserve existing contacts across frames. | Verify warm-start impulses, triggers, loss of final witness, sleep, removal, event order and reuse. Compare clustered circles with a real contact container. |
