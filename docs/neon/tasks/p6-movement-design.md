# Design and tradeoff audit for movement and sleep passes

```yaml
task_id: p6-movement-design
branch: branch-for-testing-new-approach
base_commit: 3ee3b126c5ccd6cbdf7485172d35ad71d87a9ef5
skills: [platformator-handoff, review-swarm, get-more-perspectives]
deliverables: [report.md]
```

Read the [project notes](../context/project.md), [current research](../context/current-research.md), [profile](../../physics/README.md#post-p4b-4e-profile) and [P6 boundary](../../physics/implementation.md#larger-experiments) at the published brief revision. Save these instructions outside the disposable clone before switching to the pinned commit. Read-only design task; no production edits, patches or cloud timing.

## Question

After integrating P4b-4e (pooled procedural storage) and P5b-1 (empty-candidate queue shortcut), ordinary 65,536-body steps spend roughly **2.04 ms** in lanes (`move_parallel_ns` 0.972 ms + `move_publish_ns` 0.549 ms + `sleep_ns` 0.515 ms) and **2.28 ms** in clusters (`move_parallel_ns` 1.199 ms + `move_publish_ns` 0.579 ms + `sleep_ns` 0.504 ms) on movement and sleep alone — roughly 44–50% of ordinary step time. Evaluate concrete incremental and structural options before selecting the next prototype.

## Scope and Analysis

Audit the actual code on `3ee3b126` across:
- [PhysicsManager::step](../../../engine/src/physics/physicsmanager.cpp) (exact order of `solveDynamics`, `commitMovedBodies`, `refreshCollisions(PostSolve)` and `updateSleepingStates`)
- [PhysicsManager::commitMovedBodies](../../../engine/src/physics/physicsmanager.cpp), `integrateDynamicBody` and `prepareBodyMovement` ([rigidbody.cpp](../../../engine/src/physics/rigidbody.cpp), [physicsmanager.h](../../../engine/src/physics/physicsmanager.h))
- [PhysicsManager::updateSleepingStates](../../../engine/src/physics/physicssleep.cpp)
- [Grid::queueSyncColliderKnownUnique](../../../engine/src/physics/broadphase/grid.h) and `ColliderChangeQueue` ([grid.cpp](../../../engine/src/physics/broadphase/grid.cpp))
- Current pooled Release layouts (`GameObject` 256 B, `Rigidbody` 136 B, `BoxCollider` 272 B, `CircleCollider` 224 B)

Compare at least three concrete options with exact code references, cache-line models, ordering/determinism invariants, failure boundaries and negative-control test requirements:

1. **Option A — Parallel isolated-body sleep inside `updateSleepingStates` (incremental).**
   - `updateSleepingStates` runs **after** `refreshCollisions(PostSolve)`, so bodies newly added to an island during post-solve narrow phase already have `islandId != INVALID_ISLAND_ID`.
   - Analyze parallelizing the isolated-body scan (`awakeDynamicBodies` above a threshold, collecting thread-local `toSleep` pointers and merging/sorting by `handle.slot` before calling `setIsSleeping(true)`), keeping island sleep evaluation serial or evaluating whether island loops can also stay deterministic.
   - Check memory safety, `setSleepTimer` validation, `benchmarkSleepingDisabled`, mixed island + isolated worlds, wake/sleep cycles, and TBB dispatch/join overhead on small vs. 65k worlds.
2. **Option B — Accelerating `MovePublishNs` (`0.55–0.63 ms` serial) without breaking B1 invariants (incremental).**
   - Trace what `MovePublishNs` actually touches per isolated mover (`moveScratch.bodyChanges[i]`, `moveScratch.fastColliders[i]`, `entries.push_back(collider)`, and `collider->gridQueueIndex = idx` write).
   - Evaluate whether reserving/bulk-appending `ColliderChangeQueue::entries` and writing `gridQueueIndex` in a parallel pass (or directly in `MoveParallelNs`? — recall why `P4a-2c` failed!) is safe, what happens when a collider is ALREADY queued (e.g., from a pre-solve edit or deferred queue), and whether visibility dirty checks (`visDirty`) or hierarchy fallback complicate batching.
   - Explicitly distinguish safe ideas from ideas that repeat already-rejected [P4a-2c / P4a-2d](../../physics/README.md#roadmap) tradeoffs.
3. **Option C — P6 persistent dense active-body movement proxies (structural).**
   - Analyze storing compact movement/velocity/sleep state in dense owner-maintained arrays indexed by `activeBodyIndex` (or syncing with `Rigidbody`/`GameObject`), including authority boundaries when scripts/callbacks call `getPosition()`, `setPosition()`, `getVelocity()`, `setVelocity()`, `addForce()`, `addImpulse()`, `setBodyType()`, `destroy()`, hierarchy reparenting, raycasts, and solver velocity writeback (`many_pyramids`).
   - Estimate modeled cache lines touched per body across `MoveParallelNs`, `SleepNs`, and `prepareGeometryRange` vs. the current pooled layout, and identify the exact handoff/scatter costs that could erase the gain.

## Perspectives & Ranking

Apply `review-swarm` and `get-more-perspectives` to stress-test each option across four criteria: (1) expected local speedup & affected workloads (lanes, clusters, churn, many pyramids, sleeping stacks, hierarchy), (2) invariant & concurrency risk, (3) API/ABI and maintenance footprint, and (4) cleanly testable isolation.

Recommend **one** clear first prototype (and whether P6 should stay deferred or be scoped to a narrow proof-of-concept), including an exact file boundary, failure-mode checklist and proposed regression/mutation tests.

## Delivery

Return `report.md` via `platformator-handoff` to `Platformator-Sync/from_gemini/p6-movement-design/`. Include tested revision, exact file/line references, layout sizes/offsets checked against `3ee3b126`, ranked comparison table, and a clear Go / Defer recommendation per option. Read-only analysis only — no patches, no builds required beyond optional static offset/size checks, no cloud timing, no commits or pushes.
