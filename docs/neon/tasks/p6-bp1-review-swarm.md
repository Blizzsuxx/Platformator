# P6-BP1 — Adversarial Read-Only Review Swarm Audit

```yaml
task_id: p6-bp1-review-swarm
branch: branch-for-testing-new-approach
base_commit: 6fab3704e5ec775b4a478655c84477057f901be9
skills: [platformator-handoff, review-swarm]
deliverables: [report.md]
```

At the published brief revision read [project.md](../context/project.md) and [current-research.md](../context/current-research.md). Save [docs/neon/inputs/p6-bp1.patch](../inputs/p6-bp1.patch) outside the clone before checking out `base_commit` (`6fab3704`). Verify SHA-256 `2ffaa40c6d3f0083a31ed7e169c3a84fb2aacbeb097a02b989454c8e30c1cf00`, then `git apply --check --whitespace=error` and inspect the patched tree. **Strictly read-only audit — no builds, no compiles, no patches to produce.** No commits or pushes.

## Assignment

Treat `p6-bp1.patch` as an unreviewed candidate before local hardware timing and integration. Perform an adversarial `review-swarm` audit covering invariants, state transitions, concurrency, layout, hot-path overhead, and alternatives:

1. **Proxy & candidate lifetime / swap-removal invariants:**
   - Trace every path touching `Collider::gridProxyIndex`, `Grid::proxySoa`, `Grid::candidatePairSoa`, `ColliderPair::denseIndex`, and `retiredProxiesThisFlush`: `queueAddCollider`, `queueRemoveCollider` (registered vs. unregistered, immediate vs. deferred), `stageColliderRemovals`, `applyImmediateChanges`, `clearAll`, `resetColliderState`, and standalone local `Grid` instances (`owner == nullptr`, as used in `regression_tests.cpp`).
   - Check failed-batch exception safety: if `prepareGeometryRange` throws (e.g., out-of-range projection) after `queueAddCollider` called `ensureProxy`, what state is left behind across retries, raycasts, and teardown?
   - Check `proxySoa.tightBounds` authority: can ANY code path update a live registered collider's tight bounds without updating `proxySoa.tightBounds[proxyIdx]`?
   - Check `candidatePairSoa.hasCollision` synchronization: trace **every** call site of `getOrCreateCollisionNoEvent()`, `clearCollisionNoEvent()`, `applyNarrowPhaseTransition()`, `onCandidatePairRemoved()`, `setIsTrigger()`, `setBodyType()`, retirement, and `clearAll()`. Can `candidatePairSoa.hasCollision[k]` ever go stale relative to `pair->getCollision() != nullptr`?
2. **Concurrency, ordering, and determinism:**
   - Audit `queueNarrowPhasePairsDirect`, `collectNarrowPhasePairsDirect`, and `publishNarrowPhasePairsDirect` for data races, ABA bugs, or subtle assumptions (e.g., uniqueness of `changes` in `finishChunk` writing `flags[proxyIdx] = 0u`, `pair->geometryChangedMask |= ...` across disjoint chunks, pre-existing queued pairs from `mergePairWitnessDeltas`, and single-worker vs. multi-worker parity).
   - Check whether changing `pendingNarrowPhasePairs` population order (from collider-queue order in the adjacency path to `CandidatePairSoA` swap-removed order in the direct path) can change narrow-phase processing order, solver graph coloring, `Collision` enter/exit order, or any benchmark/determinism contract!
3. **Layout, hot-path efficiency, and simplification opportunities:**
   - The patch grows `Collider` from `216 -> 224 B` (`+8 B`). Inspect `engine/include/platformator/collider.h` field-by-field: **is there existing 4-byte padding in `Collider` where `uint32_t gridProxyIndex` fits at 0-byte growth (`sizeof(Collider) == 216 B`)?**
   - Audit the extra `tbb::parallel_for` barrier in `queueNarrowPhasePairsDirect` that marks `immediateGeomFlag[proxyIdx] = 1` before `collectNarrowPhasePairsDirect`, and check whether `publishGeometryRange` (or another existing pass) could eliminate that extra barrier — or if deferred/filter-only entries complicate it.
   - Check SSE2 `overlapsBounds4` for edge cases (NaN, `-0.0f`, grazing equality `<=`/`>=`, unaligned loads, non-x86 fallback) and check how `p6-bp1.patch` will interact with `P5b-2`'s diagnostic timers in `queuePairsForNarrowPhase()` on `ac551141`.

## Evidence and delivery

Return `report.md` to `Platformator-Sync/from_gemini/p6-bp1-review-swarm/`. Include:
- A single **Go**, **Revise**, or **Pivot** verdict.
- Ranked findings (**P0 / P1 / P2**) with exact file paths, symbol names, and line numbers.
- The smallest concrete checks or fixes that would change the verdict (especially whether `Collider` can stay 216 B and whether `pendingNarrowPhasePairs` order changes anything observable).
- Explicitly note any limitations of a read-only audit. No commits or pushes.
