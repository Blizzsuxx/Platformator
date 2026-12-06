# Step-by-Step Cleanup & Hardening Plan (Physics, Broadphase, Sprite)

This plan executes all findings recorded in [physics-and-sprite-review-findings.md](physics-and-sprite-review-findings.md) in small, dependency-ordered steps. Each step has clear invariants, targeted unit tests, and benchmark gates where performance-sensitive paths are touched.

**Baseline build & test commands:**
```bash
cmake --preset test
cmake --build --preset test
ctest --preset test
```
For performance-sensitive steps, follow the repository benchmark policy in `AGENTS.md` (focused comparison only, $\le 50\text{ MiB}$ output, $\le 600\text{ s}$ runtime, reusing `build/benchmark`).

---

## Phase 1 — Correctness & Lifecycle Contracts *(Completed)*

### Step 1: Invalidate fat AABBs when attaching or removing `Rigidbody` (F1.2) — Done
- **Files:** `engine/include/platformator/collider.h`, `engine/src/physics/collider.cpp`, `engine/src/core/gameobject.cpp`, `engine/src/physics/rigidbody.cpp`
- **Changes:**
  - Added `Collider::updateAttachedRigidbody(Rigidbody *rb)` shared by `GameObject::attachComponent()`, `GameObject::removeComponent()`, and `Rigidbody::setBodyType()`.
  - Whenever `hasNonStaticRigidbody()` changes (attach non-static RB, remove non-static RB, or switch static $\leftrightarrow$ non-static), invalidates fat bounds, schedules sync, and invalidates response.
- **Verification:**
  - Added `rigidbodyAttachRemoveUpdatesFatBounds()` in `engine/tests/physics_geometry_test.cpp`.

### Step 2: Enforce sleeping `Rigidbody` setter invariant (F1.3) — Done
- **Files:** `engine/src/physics/rigidbody.cpp`
- **Changes:**
  - Updated `setVelocity()`, `setAngularVelocity()`, `setForce()`, `addForce()`, and `setTorque()` so sub-threshold writes on a sleeping `DYNAMIC` body return early without storing dormant velocity/force/torque.
  - Preserved `KINEMATIC` force/torque round-trip storage required by `scene_saving_round_trip` in `engine/tests/regression_tests.cpp`.
- **Verification:**
  - Extended sleeping setter assertions in `engine/tests/physics_bookkeeping_test.cpp` and `engine/tests/physics_geometry_test.cpp`.

### Step 3: Remove redundant reconciliation passes & fix kinematic pushout transform sync (F1.4, F1.5) — Done
- **Files:** `engine/src/core/gamemanager.cpp`, `engine/src/core/gamemanagermutations.cpp`, `engine/src/physics/physicssolver.cpp`
- **Changes:**
  - Removed the redundant `physicsManager->reconcileChangedBodies();` after `checkForCollisions()` in `GameManager::runSimulationStep()`.
  - Guarded `GameManager::reconcilePhysicsRegistration()` on `registered != component->systemsRegistered` while preserving `Collider::callbackEligible` restoration on net-unchanged toggles.
  - Updated `PhysicsManager::resolveKinematicCollision()` to use `GameObject::applyLocalPosition()` so `immediateWorldPosition` stays coherent with `position` (including descendants).

### Step 4: Adopt Model B single-flush physics step order (F1.1) — Done
- **Files:** `engine/src/core/gamemanager.cpp`, `engine/src/physics/physicsmanager.h`, `engine/src/physics/physicsmanager.cpp`, `engine/src/physics/physicsnarrowphase.cpp`, `engine/src/physics/physicssolver.cpp`
- **Architectural Decision (Model B):**
  - Replaced the 2-flush `Detect → Solve → Move → Cleanup-Flush` hybrid with single-flush **Model B**:
    1. `reconcilePhysicsBeforeStep()`
    2. Dirty-only pre-step guard: if `!dirtyTransforms.empty()` sync dirty script transforms; if `hasPendingColliderOperations()` or `!pendingNarrowPhasePairs->empty()`, run `checkForCollisions()` + `advanceEventStage()` *(zero work on steady-state frames; guarantees zero phantom contacts from removed/teleported colliders and zero 1-frame delay on spawned overlaps or shape edits)*
    3. `physicsManager->advanceBodies(timeDelta)` (`solveDynamics` + `commitMovedBodies`)
    4. `synchronizeTransforms()` *(once per steady-state step)*
    5. `physicsManager->checkForCollisions()` *(once per steady-state step: `BroadPhase` Grid flush + `NarrowPhase` at $t_N$)*
    6. `physicsManager->finishStep(timeDelta)` (`updateSleepingStates` with fresh $t_N$ contacts/supports + `emitNarrowPhaseDebugDraw` + `AwakeDynamicBodyCount`)
    7. `stage(Phase::CollisionDispatch, ...)` *(single pass with step `timeDelta` for all movement `Enter`/`Exit`)*
  - Changed `PhysicsEvent::collision` from a raw `Collision *` to `std::optional<Collision>` with a chronological `stage` tag so events across pre-step and post-step checks never dangle and always dispatch in exact chronological order.
  - `Update`, `Animation`, `LateUpdate`, `Render`, and next `FixedUpdate` all observe globally consistent geometry at $t_N$, and `Cleanup` does zero moving-body Grid work on normal frames.
- **Verification:**
  - Added `postStepSeparationExitBeforeUpdateWithStepDt()` (`engine/tests/contact_events_test.cpp`) and `testUpdateRaycastObservesPostStepPhysicsMovement()` (`engine/tests/raycast_test.cpp`).
  - Updated `checkSleepAndWakeUseTheSameDisturbanceRule()` (`engine/tests/physics_bookkeeping_test.cpp`) from tangential `CircleCollider(1)` (which geometrically separated on the first gravity step) to `BoxCollider(2, 2)` so vertical faces stay genuinely in contact while the unsupported neighbor slides downward, and updated `contact_events_test.cpp` assertions for `std::optional<Collision>`.
  - Verified full suite (`ctest --preset test`: 71/71 passed) and scalar solver parity (`PLATFORMATOR_DISABLE_SIMD_SOLVER=1`: 9/9 passed).

---

## Phase 2 — Broadphase & Grid Simplifications *(Completed)*

### Step 5: Remove `Collider::stateVersion` and `ColliderPair::objectA/BStateVersion` (F3.1) — Done
- **Files:** `engine/include/platformator/collider.h`, `engine/src/physics/collider.cpp`, `engine/src/physics/colliderpair.h`, `engine/src/physics/colliderpair.cpp`, `engine/src/physics/broadphase/grid.cpp`, `engine/src/physics/physicsnarrowphase.cpp`
- **Changes:**
  - Skipped narrowphase re-queueing for filter-only colliders (`(collider->dirty & Collider::Geometry) == 0`) in `Grid::queueNarrowPhasePairsSerial()`, `Grid::buildPairQueueRanges()`, `Grid::collectNarrowPhasePairs()`, and `Grid::queuePendingNarrowPhasePairs()` while updating the parallel ownership predicate so a geometry-dirty endpoint claims pairs when the earlier endpoint was filter-only.
  - Removed `Collider::stateVersion`, `getStateVersion()`, `ColliderPair::objectAStateVersion`, `objectBStateVersion`, `shouldUpdate()`, and `updateCachedCollisionVersions()`.
  - Moved `Collider::physicsManagerIndex` into bytes `60..63` to keep CL1 aligned on `cachedWorldPosition`, and made `processNarrowPhasePair()` unconditionally invoke `updateContactGeometry()`.
- **Verification:**
  - Added `test_filter_only_change_skips_surviving_narrowphase()` in `engine/tests/physics_layer_test.cpp` verifying `work.geometryPairs == 0` for surviving pairs on filter-only updates.

### Step 6: Remove `getOrCreateCell()` empty-check queueing & clean up broadphase dead checks (F2.1, F2.4, F2.5) — Done
- **Files:** `engine/src/physics/broadphase/grid.cpp`, `engine/src/physics/broadphase/gridmaps.h`, `engine/src/physics/broadphase/segmentedintervallist.h`
- **Changes:**
  - Removed `if (created) queueForEmptyCheck(&cell);` from `Grid::getOrCreateCell()` and dropped the `beforeCreate` callback from `FlatCellMap::getOrCreate()`.
  - Removed dead null/unregistered checks in `grid.cpp` and `segmentedintervallist.h`, and deferred boundary checks in `reclaimEmptyCellsAndMaybeResize()` until `removeGridCellIfEmpty(cell)` returns `true`.
  - Added single-bucket zero-copy fast path and `size <= 1` sort skip in `Grid::applyCollectedPairDeltas()`.

### Step 7: Simplify `Grid::syncColliderInternal()` for cached cells (F2.3) — Done
- **Files:** `engine/include/platformator/gridtypes.h`, `engine/src/physics/broadphase/grid.cpp`
- **Changes:**
  - Added `GridCellRange::contains()` and `GridCellRange::forEachOutside()`.
  - Simplified `Grid::syncColliderInternal()` so cached colliders (`cachedCellCount > 0`) classify kept vs. removed cells in one pass over `cachedCells` with zero `findOldCell` scans or hash lookups, and the uncached fallback computes `oldRange.intersection(newRange)` once.

### Step 8: Fix initial cell-size selection double range computation (F2.2) — Done
- **Files:** `engine/include/platformator/collider.h`, `engine/include/platformator/boxcollider.h`, `engine/include/platformator/circlecollider.h`, `engine/src/physics/boxcollider.cpp`, `engine/src/physics/circlecollider.cpp`, `engine/src/physics/broadphase/grid.cpp`
- **Changes:**
  - Added `Collider::computeTightExtent()` so `Grid::selectQuantizedCellSize()` determines the initial cell size *before* `prepareSyncFromCache()` computes cell ranges, computing ranges once and allowing large-coordinate worlds valid at `800.0f` to initialize without overflowing `200.0f`.
- **Verification:**
  - Added `testLargeWorldInitialCellSizeSelection()` in `engine/tests/raycast_test.cpp` (40 boxes of size `100x100` at `x = 1e12f`).

### Step 9: Move `GridCell` pending queues into `Grid::FlushScratch` and remove `Collider::gridCellRangeCache` (F3.1, F3.3) — Done
- **Files:** `engine/src/physics/broadphase/gridcell.h`, `engine/src/physics/broadphase/gridcell.cpp`, `engine/src/physics/broadphase/grid.h`, `engine/src/physics/broadphase/grid.cpp`, `engine/include/platformator/collider.h`, `engine/include/platformator/boxcollider.h`, `engine/include/platformator/circlecollider.h`, `engine/src/physics/collider.cpp`, `engine/src/physics/boxcollider.cpp`, `engine/src/physics/circlecollider.cpp`
- **Changes:**
  - Replaced `GridCell`'s 3 `std::vector<Collider *>` members and `queuedForOperations` with `uint32_t pendingOpIndex` indexing reusable `GridCellPendingOps` slots in `Grid::FlushScratch::cellPendingOps`.
  - Removed `Collider::gridCellRangeCache`, `getGridCellRangeCache()`, `calculateGridCellRange()`, and `updateGridCellRange()`. Returned `GridCellRange` transiently from `publishTightBounds()` / `updateColliderGeometry()` / `prepareSyncFromCache()` via `Grid::StructuralWorkItem`, and used a local `std::vector<GridCellRange>` in `rebuildGridForCellSize()` (eliminating its catch-block rollback loop).
- **Verification:**
  - Verified full suite (`ctest --preset test`: 71/71 passed) and scalar solver parity (`PLATFORMATOR_DISABLE_SIMD_SOLVER=1`: 9/9 passed).

---

## Phase 3 — Narrowphase, Solver, Broadphase Internals & Raycast *(Completed)*

### Step 10: Deduplicate `Collision::getResolutionType()` / `refreshSolverParticipation()` & drop transient `ColliderPair` flags (F2.7, F3.1) — Done
- **Files:** `engine/src/physics/physicscontacts.cpp`, `engine/src/physics/collision.cpp`, `engine/src/physics/colliderpair.h`, `engine/src/physics/physicsmanager.h`, `engine/src/physics/physicsnarrowphase.cpp`, `engine/src/physics/physicssolvertypes.h`
- **Changes:**
  - Classified solver participation directly inside `PhysicsManager::refreshSolverParticipation()` in a single `rbA`/`rbB` + `isActiveSolverBody()` pass without double-loading rigidbodies through `Collision::getResolutionType()`. Aligned `Collision::getResolutionType()` to also check `getGameObject()->getActive()`.
  - Removed `ColliderPair::resultHadContact`, `ColliderPair::resultTestedGeometry`, and `NarrowPhaseScratch::geometryCounts`. `processNarrowPhasePair()` returns `bool hadContact` directly, and `NarrowPhaseScratch::transitionChunks` stores `NarrowPhaseTransition { ColliderPair *pair; bool hadContact; }`.

### Step 11: Solver micro-cleanups (F2.8) — Done
- **Files:** `engine/src/physics/physicssolver.cpp`, `engine/src/physics/physicssolver_scalar.cpp`, `engine/src/physics/physicsislands.cpp`, `engine/src/physics/physicssolvertypes.h`
- **Changes:**
  - Bypassed the 129-bucket counting sort in `buildIslandWorkUnits()` when `activeIslandIds.size() < 4 || !cpuSupportsAVX2()`, and bypassed `buildIslandWorkUnits()` entirely in `solveConstraintsSerial()` under the same condition.
  - Passed `island.bodies.size()` as `expectedDynamicBodies` to `buf.reset(...)` and replaced the unreachable linear fallback scan over `buf.writable` in `solvePersistentIsland()` with `assert(mapped != UNMAPPED_SOLVER_BODY)`.
  - Moved `wakeQueue` in `wakePersistentIslandEndpoints()` into `PhysicsScratch::wakeQueue`.

### Step 12: `LocalSortArray` & `AABB` internal cleanups (F2.6, F3.3) — Done
- **Files:** `engine/src/physics/broadphase/localsortarray.h`, `engine/src/physics/broadphase/localsortarray.cpp`, `engine/src/physics/broadphase/segmentedintervallist.h`, `engine/src/physics/broadphase/segmentedintervallist.cpp`, `engine/src/physics/broadphase/aabb.cpp`, `engine/tests/regression_tests.cpp`
- **Changes:**
  - Removed `LocalSortArray::owner` (passing `bool isPrimary` to `initFromSplit()` and `tryMergeWith()`), shrank `size` to `uint8_t` and `chunkListIndex` to `uint32_t`, and kept `checkpoints` inline on `LocalSortArray` where it fits inside the existing 64-byte alignment padding (`sizeof(LocalSortArray) == 576 B`) with zero heap allocation on non-primary axes.
  - Reused thread-local scratch buffers in `AABB::addBatch()` and sorted a temporary `BatchEndpoint` struct carrying `handleSlot` + `collider` to eliminate pointer chasing on equal-coordinate ties while keeping `ProjectionEndpoint` at 16 bytes in `LocalSortArray`.

### Step 13: Harden raycast multi-cell deduplication (F2.9) — Done
- **Files:** `engine/src/physics/physicsraycast.cpp`, `engine/tests/raycast_test.cpp`
- **Changes:**
  - Replaced the capped 64-entry linear scan in `visitRayHits()` with `SeenMultiCellSet` (32-entry zero-allocation stack array that spills to `FlatPointerSet<const Collider>` on overflow).
  - Replaced `std::unique` in `raycastAll()` with a debug `assert` verifying uniqueness after `std::sort`.
- **Verification:**
  - Extended `testDeduplicationAfterMultiCellCacheFills()` in `engine/tests/raycast_test.cpp` to 80 multi-cell colliders and asserted `work.raycastCandidateVisits == 80`.
  - Verified full suite (`ctest --preset test`: 71/71 passed) and scalar solver parity (`PLATFORMATOR_DISABLE_SIMD_SOLVER=1`: 9/9 passed).

---

## Phase 4 — Sprite & Renderer Simplifications *(Completed)*

### Step 14: Incremental `SpriteRenderer` draw ordering & direct `Sprite *` entries (F2.10, F3.4) — Done
- **Files:** `engine/src/rendering/spriterenderer.h`, `engine/src/rendering/spriterenderer.cpp`, `engine/tests/sprite_ordering_test.cpp`
- **Changes:**
  - Stored `Sprite *sprite` directly in `SpriteDrawEntry`, removing the `spriteComponents[entry.rank]` indirection on every submitted sprite.
  - Added $O(1)$ incremental append in `SpriteRenderer::add()` when `!orderDirty` and `entries.empty() || zOrder >= entries.back().zOrder`, and skipped `std::sort` in `prepareDrawOrder()` when the rebuilt entries are already sorted.
  - Guarded `visibleSprites.reserve(...)` inside `if (spriteDrawOrder)` so headless mode allocates zero `visibleSprites` storage while windowed rendering preserves warmed zero-allocation behavior.
- **Verification:**
  - Aligned the coalesced repeated-edit sort assertion in `engine/tests/sprite_ordering_test.cpp` (`spriteOrderSorts <= 1`).

### Step 15: Eliminate redundant sin/cos in sprite culling & cache texture dimensions (F2.10) — Done
- **Files:** `engine/src/rendering/spriterendergeometry.h`, `engine/include/platformator/camera.h`, `engine/src/rendering/camera.cpp`, `engine/include/platformator/texturewrapper.h`, `engine/src/rendering/texturewrapper.cpp`, `engine/src/rendering/spriterenderer.cpp`
- **Changes:**
  - Added `makePaddedBoundsFromSinCos()` and a `(rotated, sine, cosine)` overload of `classifySpriteForRender()`, plus `Camera::prepareSpriteDestination()`, so `SpriteRenderer::renderSpritesBatched()` reuses `GameObject::getSinRotation()`/`getCosRotation()` directly without `radians → degrees → radians → SDL_sinf/SDL_cosf` and skips `angleDegrees` entirely.
  - Cached immutable `(width, height)` on `TextureWrapper` at construction so `SpriteBatcher::resolveUVs()` avoids per-frame `SDL_GetTextureSize()` calls.

### Step 16: Avoid unconditional sprite-visibility invalidation on non-sprite transforms (F2.10) — Done
- **Files:** `engine/src/core/gamemanagermutations.cpp`, `engine/tests/render_culling_test.cpp`
- **Changes:**
  - Replaced unconditional `window->invalidateSpriteVisibility()` at the top of `GameManager::synchronizeTransforms()` with per-node `invalidateSpriteVisibility(*node)` inside `synchronizeSubtree()` when `worldPosition` changes.
- **Verification:**
  - Extended `checkStationaryVisibilityReuse()` in `engine/tests/render_culling_test.cpp` to confirm moving a sprite-less `GameObject` preserves cached sprite visibility (`renderVisibilityChecks == 0`).
  - Verified full suite (`ctest --preset test`: 71/71 passed).

---

## Phase 5 — Struct Packing & Measurement-Gated Layout Changes *(Steps 17–18 Completed)*

### Step 17: Pack `Collider` and `Rigidbody` fields and cache lines (F3.1, F3.2) — Done
- **Files:** `engine/include/platformator/collider.h`, `engine/src/physics/collider.cpp`, `engine/src/physics/broadphase/grid.cpp`, `engine/src/physics/physicscontacts.cpp`, `engine/src/physics/physicsmanager.cpp`, `engine/include/platformator/rigidbody.h`, `engine/src/physics/rigidbody.cpp`, `engine/src/physics/physicsbodyindexes.cpp`, `engine/src/physics/physicssolver.cpp`, `engine/src/physics/physicsislands.cpp`, `engine/include/platformator/sprite.h`, `engine/src/rendering/sprite.cpp`, `engine/src/rendering/spriterenderer.cpp`
- **Changes:**
  - `Collider`: Packed `FAT_BOUNDS_VALID`, `BROADPHASE_SYNC_NEEDED`, and `RESPONSE_QUEUED` into `ColliderFlags` (`uint8_t`), moved `offset` into bytes `120..127` to fill CL1 cleanly, and added `static_assert(sizeof(Collider) <= 216)`.
  - `Rigidbody`: Narrowed `enum BodyType : uint8_t` and `solverColorMask` (`uint16_t`), unified `awakeDynamicIndex`/`movingKinematicIndex` into `activeBodyIndex` + `ActiveList`, packed all hot solver/integration/sleep fields into CL1 (bytes `64..127`), moved cold `physicsManagerIndex`/`participationQueueIndex` to CL2, and added `static_assert(sizeof(Rigidbody) <= 160)`.
  - `Sprite`: Narrowed `windowIndex` from `size_t` to `uint32_t` (`INVALID_WINDOW_INDEX` sentinel) and reused cached `TextureWrapper::getWidth()`/`getHeight()` in `Sprite`'s default-size constructor.

### Step 18: Simplify `BoxCollider` axis storage (F3.1) — Done
- **Files:** `engine/include/platformator/boxcollider.h`, `engine/src/physics/boxcollider.cpp`
- **Changes:**
  - Replaced `std::array<Eigen::Vector2f, 2> normals` with a single `Eigen::Vector2f xAxis` and added `getPublishedYAxis()` returning `(-xAxis.y(), xAxis.x())`, preserving `getAxes()` by value for compatibility.
  - Kept `vertices[4]` intact so public `const & getVertices()` stays zero-overhead and ABI/API-compatible (deferred removal to optional Step 19 evaluation).
- **Verification:**
  - Verified full suite (`ctest --preset test`: 71/71 passed, including all 4 `package` tests) and scalar solver parity (`PLATFORMATOR_DISABLE_SIMD_SOLVER=1`: 9/9 passed).

### Step 19: Measurement-gated evaluations (F3.1, F3.3) — Evaluated & Applied Where Beneficial
Focused Release benchmark comparison (`build/benchmark/platformator_benchmark_runner`, 6 workers, 5 repetitions per workload, well within `AGENTS.md` 50 MiB / 600 s budgets):
1. **`ColliderPair::cachedRbA` / `cachedRbB` removal — Rejected (Kept Cache):**
   - Removing the 16 B cache reduced `ColliderPair` size and slightly sped up `large_pyramid`, **but regressed `many_pyramids` solver time (`resolve_collisions`) by +11.2%** (`2.388 ms → 2.656 ms`) due to extra `BoxCollider` dereferences during solver packing. Kept `cachedRbA`/`cachedRbB`.
2. **`ProjectionProxy` / `ColliderBinding` compaction (`96 B → 72 B`) — Applied:**
   - Stored `Collider *` once at offset 0 of standard-layout `AABB::ColliderBinding` and replaced the 4 duplicated `Collider *` fields in `ProjectionProxy` with a 1-byte `byteOffsetToCollider`, shrinking `ProjectionProxy` from 24 B to 16 B and `ColliderBinding` from 96 B to 72 B (-25% binding memory, verified by `static_assert`).
   - Focused A/B benchmark confirmed neutral-to-improved runtime across broadphase, churn, and solver workloads (`broad_phase_stress_2k`: `2.702 ms → 2.684 ms`, `moving_add_remove_2k`: `0.249 ms → 0.243 ms`, `rigid_body_container_1k`: `0.171 ms → 0.170 ms`, `large_pyramid`: `1.348 ms → 1.346 ms`).
3. **`BoxCollider::vertices[4]` removal — Deferred:**
   - Kept intact so public `const std::array<Eigen::Vector2f, 4> &BoxCollider::getVertices() const` stays zero-overhead and ABI/API-compatible.
4. **Unused public API retirement (`ClipPoints`, `Collision::setContactPoints()`, `BoxCollider::getSupportEdge()`) — Deferred:**
   - Left intact per `engine/ENGINE_REVIEW.md` public SDK compatibility policy.

---

## Final Verification & Focused Benchmark Summary
- **Debug full test suite (`ctest --preset test`):** **71 / 71 passed (100%)** (including 38 editor tests, 4 SDK `package` tests, 12 physics tests, 6 rendering tests).
- **Scalar solver parity (`PLATFORMATOR_DISABLE_SIMD_SOLVER=1`):** **9 / 9 passed (100%)**.
- **Release benchmark invariant smoke checks (`persistent_contacts`, `render_culling` with `--validate-invariants`):** Passed.
- **Focused Release Benchmark Snapshot (`build/benchmark/platformator_benchmark_runner`, `--workers 6`, 5 reps, median of per-run averages):**

| Workload | `complete_step` (ms) | `physics` (ms) | `broad_phase` (ms) | `narrow_phase` (ms) | `resolve_collisions` (ms) | `render` (ms) |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| `broad_phase_stress` (2,000 bodies) | 2.6841 | 2.6164 | 2.5639 | 0.0002 | 0.0002 | — |
| `moving_add_and_remove` (2,000 steady + 200 churn) | 0.2431 | 0.1319 | 0.0841 | 0.0022 | 0.0001 | — |
| `narrow_phase` (96 dense) | 0.3816 | 0.3772 | 0.1269 | 0.2453 | 0.0004 | — |
| `rigid_body_container` (600 box + 400 circle) | 0.1698 | 0.1676 | 0.0645 | 0.0190 | 0.0523 | — |
| `large_pyramid` (5,050 bodies) | 1.3462 | 1.3355 | 0.1475 | 0.1614 | 0.9255 | — |
| `many_pyramids` (22,000 bodies, 20 islands) | 5.7567 | 5.7366 | 1.1789 | 1.0193 | 2.4319 | — |
| `render_culling` (`moving_both`, 2,000 sprites) | 0.0526 | 0.0150 | 0.0001 | 0.0001 | 0.0001 | 0.8796 |
| `render_culling` (`half_visible`, 2,000 sprites) | 0.0007 | 0.0004 | 0.0000 | 0.0001 | 0.0001 | 0.5993 |

*(Note: `cleanup` and `deferred_grid_flush` dropped to ~0.0001 ms / ~0.00003 ms on steady-state physics workloads under Model B.)*
