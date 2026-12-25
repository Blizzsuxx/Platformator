# P5d-SG-unwind-fix — Grid Exception-Recovery Transaction Boundary & Lifetime Interlock

```yaml
task_id: p5d-sg-unwind-fix
branch: branch-for-testing-new-approach
base_commit: latest_published_after_p6_mg1
skills: [platformator-handoff, perf-prototype-protocol, mutation-test-pass]
deliverables: [report.md, implementation.patch, tests.patch]
```

Pull the latest revision on `branch-for-testing-new-approach` (record the exact tested commit SHA in `report.md`) and read `docs/neon/context/project.md` and `docs/neon/context/current-research.md`. Use an isolated clone. No commits or pushes.

## Motivation (Astra Independent Audits of `ac551141..a398bcfd` & `7d383741`)

Independent audits identified one conditional **P0 use-after-free** and five related **P1** unwind / determinism gaps across grid mutation and `P6-MG1` movement commit:

1. **P0 — Premature retirement unregistration (`grid.cpp:1072–1100`, `gamemanager.cpp:233–268`):** `applyStructuralChangesParallel()` clears `IS_REGISTERED_IN_GRID` during retirement compaction *before* potentially throwing staging allocations and before cell removal. If a staging allocation throws, `runSimulationStep()`'s `AfterStep` cleanup can skip those colliders (flag already false) and destroy entities still referenced by grid cells.
2. **P1 — `MediumCell` preallocation unwind gap & stale `pendingOpIndex` (`grid.cpp:187–279`, `grid.cpp:528–550`):** `ReleaseMediumTransfers` is constructed *after* `createMediumCell()` preallocation, and `ClearDirtyCells` clears dirty lists while unvisited cells can retain valid-looking `pendingOpIndex` values.
3. **P1 — Partial Step B & `eraseAndMaybeRecycle()` unwind (`grid.cpp:1214–1324`, `gridmaps.h:74–95`):** `refreshSize()` and `hasShardPendingEmpty` publish only after Step B completes, and `FlatCellMap::eraseAndMaybeRecycle()` extracts a cell from the hash table before a potentially allocating `recycledCells.push_back()`.
4. **P1 — Movement publication unwind boundary (`physicsmanager.cpp:342–426`, `grid.h:247–263`):** Chunk-vector growth / `publishOffsets.resize()` can throw after integration has mutated world poses (leaving colliders dirty but unqueued), and `reserveKnownUniqueRange()` resizes the queue before parallel writes (an exceptional interruption can leave null/partial suffix entries).
5. **P1 — Failed preparation + reactivation drops `ShapeOrRotation` (`grid.cpp:1637–1675`, `collider.cpp:136`):** `queueRemoveCollider()` retains only `Filter` and `queueAddCollider()` restores only `Geometry`; if preparation throws before retirement removes the collider and it is then reactivated, translation-only preparation can reuse stale published axes/dimensions.
6. **P1 — Mixed hierarchy publication ordering (`physicsmanager.cpp:417–450`):** Parallel movement publishes all isolated colliders before replaying fallback bodies (`A → C → B`), diverging from serial active-body order (`A → B → C`), which alters narrow-phase pair ownership and solver color assignment.

## Recovery Contract

Distinguish two failure boundaries (preserving normal execution, physics semantics, SDK, and benchmark schema `7`):

| Failure point | Required behavior |
| --- | --- |
| Geometry preparation, before publication | Preserve existing grid, raycasts, candidate set, and transparent retry semantics (U6). |
| Geometry publication through structural commit, reduction, and reclamation | **Fail-closed recovery state:** preserve entity ownership, propagate the original exception, disallow further simulation or ordinary structural mutation against partially committed physics state, and recover cleanly via explicit `clearScene()` or shutdown. |

## Required Implementation Changes

### A. `Grid::applyStructuralChangesParallel()` & `stageColliderRemovals()`

- Preserve existing stable retirement compaction, duplicate suppression, Step A/B parallelism, shard ordering, and cache-slot assignment.
- Move predictable staging-vector growth (`shardStagingChunks`, `chunkBounds`) before clearing retirement registration flags where possible.
- Remove `pendingRetiredColliders.clear()` from the end of Step A (and from `stageColliderRemovals()`). Retain the compacted retirement list until the entire immediate flush succeeds, clearing it immediately before `colliderChanges.finishImmediate()`.

### B. `Grid::updateDirtyCells()` & `abortFlush()` transfer sweep

- Keep the successful-path fast loops untouched (zero overhead when `!hadActiveMedium && preallocatedCount == 0`).
- Close the `MediumCell` preallocation unwind gap via a **failure-only transfer sweep** inside `abortFlush()` covering every serial and shard `mediumCellTransfer` vector (including entries allocated before `ReleaseMediumTransfers` construction), nulling released slots and clearing `mediumCheckIndices`.
- *(P2 polish while in `updateDirtyCells()`)* Replace the remaining per-cell `upper_bound` in the `PHASE_TIMINGS=ON` post-pass (`grid.cpp:455`) with a direct `(shardIdx, localIdx)` nested loop.

### C. Dirty-cell publication (`ensureCellPendingOps` / `ensureShardPendingOps`)

- Publish `cell.pendingOpIndex = index` **last**, after `pendingOps.resize(index + 1)` and `dirtyCells.push_back(&cell)` succeed, in both serial and shard helpers.
- Keep `GridCell::FinishFlush` clearing completed/executing cells on normal execution (do not add a second successful-path walk over dirty cells).
- On exceptional exit, let `abortFlush()` clean up after TBB has joined all workers.

### D. `FlatCellMap::eraseAndMaybeRecycle()` & `Grid::reclaimEmptyCells()`

- Use the existing single-probe slot API (`table.findSlot(key)` / `table.eraseSlot(found.slot)`): perform potentially throwing `recycledCells.push_back(cell)` **before** extracting ownership from `table`, keeping everything after `push_back()` strictly `noexcept`:
  ```cpp
  const auto found = table.findSlot(key);
  if (!found) {
      return false;
  }
  GridCell* cell = found.value;
  if (recycledCells.size() < maxRecycled) {
      recycledCells.push_back(cell);
      table.eraseSlot(found.slot);
      cell->releaseDenseStorage();
  } else {
      table.eraseSlot(found.slot);
      cellPool.destroy(cell);
  }
  return true;
  ```
- Preserve `assert(!cell->isMedium())`, `queuedForEmpty` clearing before `releaseDenseStorage()`, normal `cells.refreshSize()`, and normal `hasShardPendingEmpty` handling.
- On failure, **never** dereference partially drained `potentiallyEmptyCells` / `ws.potentiallyEmptyCells` pointer lists (earlier iterations may already have destroyed or recycled entries).

### E. Single outer transaction boundary & `Grid::abortFlush() noexcept`

- Keep geometry preparation **outside** the failure boundary so pre-publication validation preserves existing retry semantics.
- Place **one** transaction-level `try { ... } catch (...) { abortFlush(); throw; }` immediately before geometry publication through `pendingRetiredColliders.clear(); colliderChanges.finishImmediate();` (zero individual allocation try/catch blocks!).
- Implement private `Grid::abortFlush() noexcept` (runs on calling thread after TBB joins, zero allocations) + private failed-state flag:
  1. Mark the grid failed.
  2. Release all orphaned serial and shard `MediumCell` transfers (failure-only sweep).
  3. Discard dirty, pending-operation, empty-cell, and staged-operation scratch **without** dereferencing potentially reclaimed pointers.
  4. Discard worker-local and gathered pair deltas.
  5. Invalidate spatial caches on registered, queued, and pending-retirement colliders while their owners remain alive.
  6. Destroy spatial cells **before** clearing `mediumCellPool`; assert `activeMediumCellCount == 0`.
  7. Reset cached size, active bounds, `hasShardPendingEmpty`, `usedParallelStructure`, and `pairDeltasPending`.
  8. Keep candidate-pair storage and entity owners alive until coordinated physics/scene teardown releases solver/contact references (**never** call `Grid::clearAll()` independently while the solver still holds pair pointers!).

### F. `GameManager` lifetime interlock & movement-commit boundary (`gamemanager.cpp`, `gamemanagermutations.cpp`, `physicsmanager.cpp`, `grid.h`)

- When simulation catches an exception from a failed grid transaction **or an exceptional movement commit after integration has mutated authoritative body/world pose state**, bypass ordinary `AfterStep` mutation replay and retirement destruction.
- Give `reserveKnownUniqueRange()` a rollback guard that, on unwind after workers join, resets any successfully written `gridQueueIndex` values in the reserved suffix and truncates the suffix cleanly (no null/partial entries left in `colliderChanges`); pre-size predictable movement scratch before integration where practical.
- Apply equivalent protection to immediate commits and scene-transition failures.
- Preserve existing cleanup behavior for unrelated script exceptions and pre-publication geometry failures.
- Keep failed runtimes unavailable for simulation and ordinary structural mutation until explicit `clearScene()` or shutdown (ensure `PhaseGuard` restoration cannot accidentally restore a failed runtime to ordinary idle operation).
- Clear the failed state only after coordinated bulk teardown succeeds.

### G. `P6-MG1` correctness follow-ups (`grid.cpp`, `physicsmanager.cpp`, `grid_pairs_test.cpp`)

- **Reactivation shape invalidation (`grid.cpp`):** In `Grid::queueAddCollider()`, always set `Geometry | ShapeOrRotation` (cold registration path, zero ordinary movement overhead).
- **Mixed hierarchy deterministic publication order (`physicsmanager.cpp`):** Record each fallback entry's position within its chunk's fast-collider sequence. When `anyFallback` is true, merge isolated fast colliders and fallback bodies in original active-body order during serial publication; preserve the exact zero-overhead parallel fast path when `!anyFallback`.
- **Sharded exception test fix (`grid_pairs_test.cpp:3489`):** Replace infinity in `setPosition()` with `{1e14f, 0.0f}` and specifically assert `std::out_of_range` so the test exercises `prepareGeometryRange()` rather than input validation.

### Performance Constraint

- **Zero additional per-collider, per-cell, per-shard, or per-pair work on successful execution.** No new successful-path scratch passes, atomics, or allocation wrappers. Verify Release `PHASE_TIMINGS=OFF` disassembly / codegen in `report.md`.

## Verification & Failure-Injection Regressions (`tests.patch`)

Add deterministic compile-time-only test failpoints (compiled completely out of production builds; **no public SDK methods added solely for test setup**) and a dedicated regression suite (`engine/tests/grid_unwind_test.cpp` or `grid_pairs_test.cpp`) throwing `std::bad_alloc` at named checkpoints (avoid global allocation countdowns for parallel tests):

- **U1 — Retirement lifetime:** Fail after retirement compaction, before Step A staging (672 retired colliders across 96 cells). Exception propagates; no premature destruction or stale spatial references; explicit `clearScene()` destroys each entity exactly once, and fresh scene reuse passes oracle/raycast checks. Also exercise direct shutdown after failure.
- **U2 — Medium preallocation:** Fail immediately after several successful `createMediumCell()` calls on serial and sharded paths (with and without pre-existing Medium cells). Zero orphaned transfers and zero live pool slots after teardown.
- **U3 — Partial Step B:** Fail after one shard inserts a cell and publishes pending ops while other work remains. No stale `pendingOpIndex`, no orphaned empty queues, cached size consistent, subsequent clear and reuse succeed.
- **U4 — Partial cell flush:** Fail after one Medium cell demotes and another remains unprocessed. Balanced transfer ownership, no stale dirty indices, no double destruction or surviving worker deltas.
- **U5 — Partial reclamation:** Fail before `recycledCells.push_back()` after at least one earlier successful erase. Failed insertion preserves table ownership; previously reclaimed pointers are never dereferenced; serial and parallel cleanup remain safe.
- **U6 — Pre-publication validation & reactivation control:** Existing non-finite/out-of-range geometry preparation failure still preserves previous grid, raycasts, and candidate set and allows normal simulation after fixing the input without clearing the scene. Also cover the rotated/scaled box deactivation → out-of-range preparation throw → reactivation sequence proving `ShapeOrRotation` is preserved and fresh axes/dimensions are published.
- **U7 — Movement commit failure & mixed-hierarchy order:** (a) Fail during movement commit after integration / `reserveKnownUniqueRange()` and assert clean suffix rollback, fail-closed interlock, and safe `clearScene()` teardown; (b) interleave rotating parented bodies and isolated movers above the parallel threshold with shared dynamic contacts, asserting identical raw pending-pair order, solver colors, and multi-step state at 1 vs. 6 workers.

### Negative Controls (disposable, report kills)

Confirm the test suite kills all seven mutations:
1. Restoring premature retirement destruction on failed grid flush.
2. Removing the preallocation transfer cleanup sweep.
3. Restoring early `pendingOpIndex` publication before `pendingOps.resize()` / `dirtyCells.push_back()`.
4. Restoring table extraction before `recycledCells.push_back()`.
5. Replaying partially reclaimed `potentiallyEmptyCells` pointer lists during failure cleanup.
6. Restoring `Geometry`-only (dropping `ShapeOrRotation`) in `queueAddCollider()` (killed by U6 reactivation check).
7. Publishing all isolated colliders before fallback bodies when `anyFallback` is true (killed by U7 mixed-hierarchy order check).

### Build & Sanitizer Matrix

- All 13 Debug physics tests + new unwind test suite.
- Release benchmark contracts (`PHASE_TIMINGS=OFF` and `ON`).
- ASan/UBSan on every injected failure path (U1–U6).
- TSan on multithreaded injection and normal reclamation where supported in cloud.

## Delivery

Return `report.md`, `implementation.patch`, and `tests.patch` to `Platformator-Sync/from_gemini/p5d-sg-unwind-fix/`. Verify both patches apply cleanly in order (`git apply --check --whitespace=error`) against a fresh checkout of the tested base commit. No commits or pushes.
