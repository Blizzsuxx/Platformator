# Physics, Broadphase, and Sprite Review Findings

**Baseline commit:** `b5dad6382ce7125dc8fcd5149c5f632e70171f41`  
**Scope:** `Collider`, `BoxCollider`, `CircleCollider`, `Rigidbody`, `Collision`, `ColliderPair`, `AABB`, `SegmentedIntervalList`, `LocalSortArray`, `ProjectionProxy`, `Grid`, `GridCell`, `PhysicsManager`, `Sprite`, `SpriteRenderer`, and `GameManager` physics/transform lifecycle.

---

## 1. Lifecycle & Flow Issues

### F1.1 — Broadphase flushes during `Cleanup` instead of staying aligned with movement and `BroadPhase`
- **Locations:**
  - `engine/src/core/gamemanager.cpp` (`runSimulationStep`, lines 327–353)
  - `engine/src/core/gamemanagermutations.cpp` (`reconcilePending`, lines 285–307)
  - `engine/src/physics/physicscontacts.cpp` (`removePair`, lines 148–157)
- **Details:**
  1. `stepDynamics()` updated `GameObject::worldPosition` / `immediateWorldPosition` to $t + \Delta t$ and queued moved colliders in `grid.pendingColliderOperations`, without flushing the grid.
  2. `CollisionDispatch`, `Update`, `Animation`, and `LateUpdate` ran while `Collider::cachedWorldPosition`, tight/fat AABBs, `BoxCollider::vertices`, and `Grid` cells still reflected $t$. Scripts calling `raycast()` or `BoxCollider::getVertices()` during these phases observed pre-move collider geometry while `GameObject::getPosition()` returned post-move positions.
  3. At the end of the step, `Cleanup` (`commitMutations()` → `reconcilePending()`) called `physicsManager->flushPendingColliderOperations()`, which executed `grid.flushPendingCellUpdates()` for every moving body, populated `pendingNarrowPhasePairs` (left idle until the next step's `narrowPhase()`), and immediately dispatched any witness-loss `COLLISION_EXIT` events with `timeDelta = 0.0`.
  4. **Behavioral split & double flush:** Colliding pairs that separated outside their fat AABB in `stepDynamics()` fired `onCollisionExit` during `Cleanup` (after `LateUpdate`) with `dt = 0.0`, while pairs that separated within their fat AABB fired `onCollisionExit` on the next step's `CollisionDispatch` with `dt = FIXED_TIME_STEP`. Moving-body broadphase work was also billed to `Cleanup` and ran twice per step whenever scripts moved objects before the next `BroadPhase`.
- **Root Architectural Cause & Chosen Resolution (Model B — Single Flush After `advanceBodies`):**
  - Unlike a BVH engine (e.g., Box2D 3.2, where `b2BroadPhase_MoveProxy` updates leaf AABBs for queries without touching contact pairs), Platformator's Grid + Incremental SAP repairs endpoints in `AABB::repair()` which simultaneously updates spatial query state *and* emits `+1/-1` pair witness deltas.
  - Under **Model A** (`BroadPhase → NarrowPhase → Solve → Move`, flushing only at `BroadPhase`), `Grid`/`raycast()`/`DebugDraw` remain 1 step behind `GameObject::getPosition()` throughout `Update`, `LateUpdate`, `Render`, and next `FixedUpdate`.
  - Under **Model B** (`reconcilePhysicsBeforeStep → [if pre-step script/idle dirty: synchronizeTransforms + checkForCollisions + advanceEventStage] → advanceBodies (solveDynamics + commitMovedBodies) → synchronizeTransforms → checkForCollisions (BroadPhase + NarrowPhase) → finishStep (updateSleepingStates + DebugDraw) → CollisionDispatch`), the engine achieves:
    1. **Strictly 1 moving-body Grid flush and 1 `synchronizeTransforms()` per steady-state step:** On normal frames where scripts do not spawn/remove/teleport/resize colliders before physics, the pre-step dirty check is empty and skipped; `Cleanup` also sees empty moving-body queues and only flushes script-originated mutations/retirements.
    2. **Exact same-step handling of script mutations:** If user code spawns overlapping bodies, removes a collider, teleports a body, or edits a collider shape before `Phase::Physics`, the pre-step dirty-only pass processes only those dirty objects before `advanceBodies()`, preventing phantom contacts against removed/teleported colliders and eliminating any 1-frame spawn/resize delay.
    3. **1 `CollisionDispatch` pass** with the step's real `timeDelta` for all movement-driven `Enter` and `Exit` events. `PhysicsEvent` stores `std::optional<Collision>` by value plus a chronological `stage` tag, eliminating dangling `Collision*` pointers and preserving exact `Enter`/`Exit` ordering across pre-step and post-step checks.
    4. **Globally consistent geometry** (`GameObject::getPosition()`, `raycast()`, `BoxCollider::getVertices()`, `supportContactCount`, and `DebugDraw` all agree at $t_N$ across `CollisionDispatch`, `Update`, `Animation`, `LateUpdate`, `Render`, and next `FixedUpdate`).
    5. **Fresh sleep/support evaluation:** `updateSleepingStates()` runs in `finishStep()` after `checkForCollisions()` with up-to-date contacts and `supportContactCount`.

### F1.2 — Attaching or removing a `Rigidbody` leaves stale fat AABBs on a sibling `Collider`
- **Locations:**
  - `engine/src/core/gameobject.cpp` (`attachComponent`, lines 264–286; `removeComponent`, lines 318–324)
  - Compare with `engine/src/physics/rigidbody.cpp` (`setBodyType`, lines 264–274)
- **Details:**
  - `Collider::publishTightBounds()` adds fat margins and velocity lead only when `hasNonStaticRigidbody()` is true (`engine/src/physics/collider.cpp`, lines 176–199).
  - `Rigidbody::setBodyType()` calls `collider->invalidateFatBounds(); collider->scheduleSync();` whenever static vs. non-static status changes.
  - `GameObject::attachComponent(RIGID_BODY)` and `GameObject::removeComponent(RIGID_BODY)` update `attachedRigidbody` and `HAS_NONSTATIC_RIGIDBODY` and call `invalidateResponse()`, but do **not** call `invalidateFatBounds()` or `scheduleSync()`.
  - Removing a moving dynamic/kinematic `Rigidbody` leaves a now-static collider with permanently inflated velocity-lead fat bounds in the grid until an unrelated geometry change forces a sync.

### F1.3 — Sleeping `Rigidbody` setters store sub-threshold motion without waking
- **Locations:** `engine/src/physics/rigidbody.cpp` (lines 118–162, 179–212)
- **Details:**
  - `setVelocity()`, `setAngularVelocity()`, `setForce()`, `addForce()`, and `setTorque()` woke a sleeping body only when magnitude exceeded `WAKE_LINEAR_EPSILON` / `WAKE_ANGULAR_EPSILON`, yet still wrote the sub-threshold non-zero value onto the sleeping body, violating the zero-motion invariant established by `setIsSleeping(true)`.
  - Note on `KINEMATIC` `force`/`torque`: `scene_saving_round_trip` (`engine/tests/regression_tests.cpp`) explicitly requires `setForce()` and `setTorque()` values on `KINEMATIC` bodies to round-trip through scene serialization, so non-dynamic force/torque storage is preserved while sleeping `DYNAMIC` bodies ignore sub-threshold writes.

### F1.4 — Redundant reconciliation passes per simulation step
- **Locations:**
  - `engine/src/core/gamemanager.cpp` (lines 330–334)
  - `engine/src/core/gamemanagermutations.cpp` (`reconcilePhysicsBeforeStep`, lines 180–192; `reconcilePending`, lines 259–273)
  - `engine/src/physics/physicscontacts.cpp` (`flushSupportDeltas`, line 75)
- **Details:**
  - `gamemanager.cpp:333` calls `physicsManager->reconcileChangedBodies()` immediately after `physicsManager->checkForCollisions()`, even though `checkForCollisions()` → `narrowPhase()` → `flushSupportDeltas()` already unconditionally calls `reconcileChangedBodies()`.
  - `reconcilePhysicsBeforeStep()` processes `COLLIDER` and `RIGID_BODY` components but leaves them queued (`reconcileQueued = true`) in `reconciliations`, causing `reconcilePending()` at `Cleanup` to visit every physics component a second time and invoke `reconcilePhysicsRegistration()` unconditionally (without checking `desired != component->systemsRegistered`).

### F1.5 — `resolveKinematicCollision()` leaves `immediateWorldPosition` out of sync
- **Locations:** `engine/src/physics/physicssolver.cpp` (lines 413–416, 431–438)
- **Details:**
  - Positional pushout writes directly to `gameObject->position` and calls `queueTransform(gameObject)` without updating `immediateWorldPosition`.
  - It also sets `transformQueueIndex != SIZE_MAX`, forcing moving root-leaf kinematic bodies off the fast path in `commitMovedBodies()` (`engine/src/physics/physicsmanager.cpp`, line 143).

---

## 2. Unnecessary Checks, Sorting, Allocations & Redundant Work

### F2.1 — `Grid::getOrCreateCell()` queues every newly created cell for an empty check
- **Location:** `engine/src/physics/broadphase/grid.cpp` (lines 212–219)
- **Details:** The only callers of `getOrCreateCell()` are `addColliderInternal()` and `syncColliderInternal()`, both of which immediately push a collider into `cell.collidersToAdd`. Queueing every new cell into `potentiallyEmptyCells` wastes work in `reclaimEmptyCellsAndMaybeResize()` on scene load and movement. Cell removal already queues empty checks at line 225.

### F2.2 — Initial adaptive cell-size selection computes all collider cell ranges twice
- **Location:** `engine/src/physics/broadphase/grid.cpp` (`preparePendingColliders`, lines 581–639)
- **Details:** When `cells.empty() && opCount >= 32`, `preparePendingColliders()` runs `prepareSyncFromCache(200.0f)` (computing `computeGridCellRange(..., 200.0f)` for every collider), then calls `selectQuantizedCellSize()` and, if different from `200.0f`, recomputes `calculateGridCellRange(desiredCellSize)` for every collider a second time. A collider that fits in `800.0f` cells can also prematurely throw `std::out_of_range` at `200.0f`.

### F2.3 — Redundant range intersections and linear scans in `Grid::syncColliderInternal()`
- **Location:** `engine/src/physics/broadphase/grid.cpp` (lines 504–544)
- **Details:** When `oldRange != newRange`, `syncColliderInternal()` calls `oldRange.forEachDifference(newRange)`, `newRange.forEachDifference(oldRange)`, and `newRange.forEachSame(oldRange)` — computing `GridCellRange::intersection()` three times and linearly scanning `cachedCells[0..3]` via `findOldCell` for both difference and intersection keys. When `cachedCellCount > 0`, a single pass over `cachedCells` classifies each existing cell as either kept (`collidersToSync` + retain in new cache) or left (`collidersToRemove`), followed only by `newRange.forEachDifference(oldRange, add)`.

### F2.4 — Dead/redundant null and membership checks in broadphase hot loops
- **Locations:**
  - `engine/src/physics/broadphase/grid.cpp` (lines 74, 323, 791, 796)
  - `engine/src/physics/broadphase/segmentedintervallist.h` (lines 57, 71)
- **Details:**
  - `adjacentPairs` never contains `nullptr` (lines 323, 791).
  - Unregistered colliders have already been removed from cells and `adjacentPairs` before `collectNarrowPhasePairs()`, making `!other->getIsRegisteredInPhysicsManager()` redundant at line 796.
  - `pendingColliderOperations` and `owner->getColliders()` never contain `nullptr` (line 74).
  - `FlatPointerSet` iterators skip `nullptr` and `ProjectionProxy::getCollider()` is never null (`segmentedintervallist.h`, lines 57, 71).
  - `reclaimEmptyCellsAndMaybeResize()` (`grid.cpp`, lines 667–676) computes `wasBoundary` even when `removeGridCellIfEmpty(cell)` returns `false`.

### F2.5 — Unconditional copy/sort overhead in `Grid::applyCollectedPairDeltas()`
- **Location:** `engine/src/physics/broadphase/grid.cpp` (lines 425–468)
- **Details:** Always copies thread-local `PairDelta` vectors into `scratch.pairDeltas` and calls `std::sort`, even when only one thread bucket has data or `totalNewDeltas == 1`. (Keep sorting for `size > 1` because multi-worker determinism and `+1/-1` witness coalescing rely on it.)

### F2.6 — Per-call heap allocations and pointer-chasing tie-breaks in `AABB::addBatch()`
- **Locations:**
  - `engine/src/physics/broadphase/aabb.cpp` (lines 50–83)
  - `engine/src/physics/broadphase/projectionproxy.h` (lines 90–110)
- **Details:** `addBatch()` allocates two fresh `std::vector`s (`added`, `endpoints`) per cell bulk-load instead of reusing scratch buffers. During `std::sort`, `ProjectionEndpoint::operator<` dereferences `proxy->getCollider()->getHandle().slot` on every equal-coordinate tie (common in grid-aligned tilemaps and stacks).

### F2.7 — Duplicate rigidbody lookups and checks between `Collision::getResolutionType()` and `refreshSolverParticipation()`
- **Locations:**
  - `engine/src/physics/physicscontacts.cpp` (lines 85–98)
  - `engine/src/physics/collision.cpp` (lines 33–63)
- **Details:** `refreshSolverParticipation()` calls `getResolutionType()`, which reads both `attachedRigidbody` pointers and validates null/registered/retired/bodyType, then immediately re-reads both `attachedRigidbody` pointers and calls `isActiveSolverBody()` to repeat the same checks. Also note an inconsistency: `isActiveSolverBody()` checks `getGameObject()->getActive()`, while `getResolutionType()` does not.

### F2.8 — Solver dispatch overhead and dead fallback
- **Locations:**
  - `engine/src/physics/physicssolver.cpp` (`buildIslandWorkUnits`, lines 184–250)
  - `engine/src/physics/physicssolver_scalar.cpp` (`solvePersistentIsland`, lines 45, 56–63)
  - `engine/src/physics/physicsislands.cpp` (`wakePersistentIslandEndpoints`, line 727)
- **Details:**
  - `buildIslandWorkUnits()` runs a 129-bucket counting sort even when `activeIslandIds.size() < 4` or `!cpuSupportsAVX2()` (when no 8-wide groups can ever be formed).
  - `solvePersistentIsland()` calls `buf.reset(0, island.bodies.size(), false)` with `expectedDynamicBodies = 0` (unlike the wide and colored solvers), missing initial vector reservations.
  - `solvePersistentIsland()` includes an $O(N)$ linear fallback scan over `buf.writable` when `mapIslandDynamicBody()` returns `UNMAPPED_SOLVER_BODY`, which should be unreachable under island membership invariants.
  - `wakePersistentIslandEndpoints()` allocates a local `std::vector<Rigidbody *> wakeQueue` on every call instead of reusing a scratch vector in `PhysicsScratch`.

### F2.9 — Raycast deduplication limitations and linear scans
- **Location:** `engine/src/physics/physicsraycast.cpp` (lines 355–376, 567–607, 692–697)
- **Details:**
  - `visitRayHits()` uses a fixed `std::array<const Collider *, 64> seenMultiCell` with linear search; once > 64 multi-cell colliders are encountered, deduplication silently stops (causing repeated primitive tests in `raycast()` and relying on `std::sort` + `std::unique` in `raycastAll()`).
  - `visitRayCellsDDA()` linearly scans a 16-entry `recentCells` ring buffer on every cell visit.

### F2.10 — `SpriteRenderer` full re-sorts, redundant trig in culling, and headless over-reservation
- **Locations:**
  - `engine/src/rendering/spriterenderer.cpp` (lines 44–52, 78–92, 286–311, 348–397, 442–464)
  - `engine/src/rendering/camera.cpp` (line 110)
  - `engine/src/rendering/spriterendergeometry.h` (lines 132–140, 161–201)
  - `engine/src/core/gamemanagermutations.cpp` (line 87)
- **Details:**
  - Every single `SpriteRenderer::add()` or `remove()` clears `entries` and triggers a full $O(N \log N)$ rebuild + `std::sort` of all sprites, even when all sprites share the same `zOrder` (e.g., `0`) or when an appended sprite preserves sorted order (`zOrder >= entries.back().zOrder`).
  - `Camera::prepareSpriteGeometry()` converts `rotation` to degrees; `classifySpriteForRender()` → `computeRotationSinCos()` converts degrees back to radians and calls `SDL_sinf`/`SDL_cosf`; then `SpriteBatcher::appendQuad()` ignores `angleDegrees` and uses `GameObject::getCosRotation()` / `getSinRotation()`. Even on `reuseVisibility == true`, `angleDegrees` is computed and discarded.
  - `SpriteRenderer::add()` eagerly calls `visibleSprites.reserve(spriteComponents.capacity())` even in headless mode (when `spriteDrawOrder` is uninitialized and `render()` is never called) or when a moving camera prevents `visibleSprites` from being populated.
  - `GameManager::synchronizeTransforms()` unconditionally invalidates sprite visibility even when none of the moved objects have a registered `Sprite` (unlike `commitMovedBodies()`).
  - `SpriteBatcher` re-queries `SDL_GetTextureSize` (and texture blend/color/alpha mod) on every texture switch per frame; immutable texture dimensions can be cached on `TextureWrapper`.

---

## 3. Unnecessary or Simplifiable Fields

### F3.1 — `Collider`, `BoxCollider`, `ColliderPair`, `Collision`
| Type | Field(s) | Cost | Finding |
| --- | --- | --- | --- |
| `Collider` + `ColliderPair` | `stateVersion`, `objectAStateVersion`, `objectBStateVersion` | 4 B + **8 B in CL0** | Only used by `ColliderPair::shouldUpdate()`. If `queuePendingNarrowPhasePairs()` skips colliders without `Collider::Geometry` dirty, every queued pair needs testing and all 3 fields can be removed. |
| `Collider` | `gridCellRangeCache` | **16 B / collider** | Transient prep output used only between `preparePendingColliders()` → `applyStructuralColliderOps()` and `rebuildGridForCellSize()`. Can move to `Grid::FlushScratch` / local vector during resize. |
| `Collider` | `flags`, `dirty`, `responseQueued`, `fatBoundsValid`, `broadPhaseSyncNeeded` | 5 B → **1–2 B** | 8 single-bit flags spread across 5 bytes (with an unused `1 << 2` bit in `ColliderFlags`). Packing reclaims 3–4 B in Cache Line 1. |
| `BoxCollider` | `normals[2]` | 16 B → **8 B** | `normals[1]` is always `(-normals[0].y(), normals[0].x())`. |
| `BoxCollider` | `vertices[4]` | **32 B / box** | Eagerly recomputed on every move, only consumed by `getFaceEdge()` on colliding box-box pairs, `DebugDraw`, and 3 tests (`getVertices()` API change requires contract review). |
| `ColliderPair` | `resultHadContact`, `resultTestedGeometry` | 1–2 B in CL0 | Purely transient within `narrowPhase()`; can be returned by value / carried in `NarrowPhaseScratch::transitionChunks`. |
| `ColliderPair` | `cachedRbA`, `cachedRbB` | **16 B in CL0** | Maintained in 5 places in `physicsislands.cpp` and still dereferenced to check `isRetired()`. Candidate for A/B benchmark evaluation against reading `objectA/B->getAttachedRigidbody()`. |
| `Collision` / `BoxCollider` | `ClipPoints`, `Collision::setContactPoints()`, `BoxCollider::getSupportEdge()` | Public API | Unused in production (only referenced by `regression_tests.cpp`). |

### F3.2 — `Rigidbody`
| Field(s) | Cost | Finding |
| --- | --- | --- |
| `awakeDynamicIndex`, `movingKinematicIndex` | 8 B → **4 B** | Mutually exclusive by `bodyType`; can share one active-list index. |
| `BodyType bodyType` | 4 B → **1 B** | Unscoped `enum BodyType` defaults to 4-byte `int`, leaving 2 bytes of padding after `gravity`/`sleeping` in Cache Line 1. Changing to `: uint8_t` (and packing flags) reclaims 4 B in CL1. |
| `solverColorMask` | 4 B → **2 B** | Only `MAX_PARALLEL_COLORS = 16` bits are ever used (`uint16_t`). |
| `physicsManagerIndex`, `participationQueueIndex` | 8 B in CL1 | Cold lifecycle indices sitting in Cache Line 1 alongside hot solver state; move to Cache Line 2. |

### F3.3 — `GridCell`, `AABB`, `LocalSortArray`, `ProjectionProxy`
| Type | Field(s) | Cost | Finding |
| --- | --- | --- | --- |
| `GridCell` | `collidersToAdd`, `collidersToRemove`, `collidersToSync` | **72 B + 3 heap buffers / cell** | Permanently retained on every static cell and up to 4,096 recycled cells, despite only being live during `flushPendingWork()`. Replace with a `uint32_t pendingOpIndex` indexing into reusable `Grid::FlushScratch` batches. |
| `LocalSortArray` | `owner` | 8 B / chunk | Only read for `owner->getIsPrimary()` in `initFromSplit()` and `tryMergeWith()`, both called exclusively from `SegmentedIntervalList` (which already knows `isPrimary`). |
| `LocalSortArray` | `checkpoints` on Y-axis chunks | 32 B / Y-chunk | Never populated or read when `isPrimary == false`. |
| `LocalSortArray` | `size`, `chunkListIndex` | 16 B → **5–8 B** | `MAX_CHUNK_SIZE = 32` fits in `uint8_t`; `chunkListIndex` fits in `uint32_t`. |
| `ProjectionProxy` / `ColliderBinding` | 4× `Collider *collider` + 4× 7 B tail padding | **96 B / collider / cell** | `ColliderBinding` stores the same `Collider *` four times plus 28 B of alignment padding. |
| `AABB` | `activeDeltaSink` | 8 B / cell | Transient pointer only non-null inside `GridCell::flushPendingOperations()`. |

### F3.4 — `Sprite` & `SpriteRenderer`
| Type | Field(s) | Finding |
| --- | --- | --- |
| `SpriteRenderer` | `sequenceBySlot` + `SpriteDrawEntry::rank` | Storing `Sprite *` directly in `SpriteDrawEntry` removes the `spriteComponents[entry.rank]` indirection on every sprite draw and decouples entries from `spriteComponents` swap-remove indices. |
| `Sprite` | `windowIndex` (`size_t`) | 8 B vs. `uint32_t` used on `Collider`/`Rigidbody`. |
