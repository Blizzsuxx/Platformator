# P6-MG1 — Adversarial Read-Only Review Swarm Audit

```yaml
task_id: p6-mg1-review-swarm
branch: branch-for-testing-new-approach
base_commit: ac55114145b920d95a1a82c3ffff11441f91f40a
skills: [platformator-handoff, review-swarm]
deliverables: [report.md]
```

At the published brief revision read [project.md](../context/project.md) and [current-research.md](../context/current-research.md). Save [docs/neon/inputs/p6-mg1.patch](../inputs/p6-mg1.patch) outside the clone before checking out `base_commit` (`ac55114145b920d95a1a82c3ffff11441f91f40a`). Verify SHA-256 `692fe20162add20dedc860099f1bdfff2692b591d96f2259eab755ae17bfcae6`, then `git apply --check --whitespace=error` and inspect the patched tree. **Strictly read-only audit — no builds, no compiles, no patches.** No commits or pushes.

## Assignment

Treat `p6-mg1.patch` as an unreviewed candidate before local hardware timing and integration. Perform an adversarial `review-swarm` audit covering invariants, state transitions, concurrency, floating-point parity, hot-path overhead, and alternatives across all three mechanisms:

1. **Zero-RFO parallel `move_publish_ns` (`physicsmanager.cpp`, `grid.{h,cpp}`, `spriterenderer.h`, `gamemanager.h`):**
   - Check `canParallelPublish = manager.isSpriteVisibilityDirty() || !manager.hasRegisteredSprites()`: can a sprite be attached, activated, deactivated, or moved via hierarchy/callback in a way that breaks visibility invalidation or leaves `SpriteRenderer` stale?
   - Check `reserveKnownUniqueRange` / `writeKnownUniqueRange` for data races, duplicate `Collider*` entries (what if a collider was ALREADY in `colliderChanges` from a pre-move script `setPosition()` or deferred edit?!), exact `colliderChanges.entries` order vs. the serial loop, `gridQueueIndex` invariants, and exception safety if resizing throws.
   - Check whether `MovePublishNs` and `MoveParallelNs` diagnostic timers + `QueuedSyncCount` / `MoveIsolatedSyncEnqueues` counters stay exact!
2. **Fused empty-clear & parallel `pair_queue_empty_ns` (`grid.{h,cpp}`):**
   - Audit `fuseEmptyClear`: can `prepareGeometryRange` ever miss setting `anyStructuralWork = true` for ANY case that requires `applyStructuralChanges`, `commitCellChanges`, `reclaimEmptyCells`, or `queuePairsForNarrowPhase` (e.g., pending retirements, filter-only edits, `BROADPHASE_SYNC_NEEDED`, unregistered colliders, deferred queue entries, newly added colliders, or standalone `Grid` tests)?
   - Check `publishGeometryRange` clearing `gridQueueIndex` and `dirty` while `P5b-2` diagnostics (`PairQueueNs`, `PairQueueEmptyNs`, `PairQueueEmptyEntries`) and `benchmark_contract_test` invariants (`pairQueueChildrenNs <= pair_queue_ns + 16`) are evaluated!
   - Check the parallel `pair_queue_empty_ns` loop in `queuePairsForNarrowPhase()` for data races (can two entries in `colliderChanges.immediate()` alias?) and `P5b-2` timer-off codegen residue.
3. **Translation-only geometry fast path (`collider.{h,cpp}`, `boxcollider.h`, `gameobject.cpp`, `physicssolvertypes.h`):**
   - Trace **EVERY** path that can change a collider's shape, scale, rotation, offset, or world-space axes without setting `Collider::Dirty::ShapeOrRotation`: `setWidth`, `setHeight`, `setRadius`, `setOffset`, `setScale`, `setRotation`, `addChild`/`removeChild`/parent scale/rotation propagation, `Rigidbody::integrateAngular`, `GameObject::setActive`, deserialization, template instantiation, `Collider` re-attachment, or failed-batch retry after an exception!
   - Check floating-point parity & drift: `BoxCollider::translateShape(dx, dy)` adds `(dx, dy)` incrementally to `vertices[0..3]` instead of recomputing from `cachedWorldPosition ± axes`, and `prepareGeometry` shifts `tightMin..Max` by `(dx, dy)`! Can accumulated ULP drift over 384–1,000 steps cause `physical_invariants`, `counters`, or narrow-phase contact tie-breakers to diverge from `ac551141` on `broad_phase_dynamic`, `broad_phase_clusters`, `broad_phase_churn`, or `many_pyramids`?
   - Check whether `dx`/`dy` in `publishGeometry` (if recomputed from `newCenter - oldCenter` vs. stored) or NaN/Inf poses preserve the all-or-nothing validation barrier cleanly.
   - Check `PreparedGeometry` (60 B) and `Collider` (216 B) layout/padding claims and whether any hot-path overhead is introduced on non-eligible (rotating / contact-heavy) scenes like `many_pyramids`.

## Evidence and delivery

Return `report.md` to `Platformator-Sync/from_gemini/p6-mg1-review-swarm/`. Include:
- A single **Go**, **Revise**, or **Pivot** verdict.
- Ranked findings (**P0 / P1 / P2**) with exact file paths, symbol names, and line numbers.
- The smallest concrete checks or fixes that would flip the verdict.
- Explicitly note the limitations of a read-only audit. No commits or pushes.
