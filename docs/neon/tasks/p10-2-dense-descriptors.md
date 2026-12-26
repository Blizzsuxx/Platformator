# P10-2 — Dense Solver Contact Descriptors & Unique-Endpoint Snapshots (`p10-2-dense-descriptors`)

```yaml
task_id: p10-2-dense-descriptors
branch: branch-for-testing-new-approach
base_commit: latest_published
skills: [platformator-handoff, perf-prototype-protocol, mutation-test-pass]
deliverables: [report.md, implementation.patch, tests.patch]
```

Pull the latest revision on `branch-for-testing-new-approach` (must include `P10-1-det`, `P5b-3a`, and `P5d-Reduce-P`; record the exact tested commit SHA in `report.md`). Use an isolated clone.

**Fast cloud build instructions (keep total run ~3 minutes!):**
- Unpack `docs/neon/prebuilt/debian12-x86_64-gcc12-deps-release.tar.gz` into `/tmp/deps-release` and pass `-DPLATFORMATOR_DEPS_PREFIX=/tmp/deps-release -DPLATFORMATOR_BUILD_EDITOR=OFF -DPLATFORMATOR_INSTALL=OFF`.
- Do **NOT** run plain `cmake --build` over all 161 targets or build 3 full separate trees! Build **one** tree (`Debug` with `-DBUILD_TESTING=ON -DPLATFORMATOR_BUILD_BENCHMARKS=ON -DPLATFORMATOR_BENCHMARK_PHASE_TIMINGS=ON`) using **only** `--target platformator_grid_pairs_test platformator_grid_unwind_test platformator_physics_bookkeeping_test platformator_contact_events_test platformator_benchmark_runner platformator_benchmark_contract_test`.
- For the Release `PHASE_TIMINGS=OFF` symbol check, compile **only** the modified solver `.cpp.o` object(s) in a tiny Release `PHASE_TIMINGS=OFF` configure instead of rebuilding the full suite. Do **not** run ASan/UBSan/TSan on the cloud VM. No commits or pushes.

## Goal and evidence

Bare-metal 6-core `P10-2a` attribution (`build/physics-reports/P10-2a/report.md`, `many_pyramids`, 6 workers, 120 Hz, `complete_step = 4.97 ms`) confirmed Astra's Go gate decisively:
- Inside `solver_map_ns` (`0.927 ms`): **`solver_map_extract_ns` = `0.836 ms` (`90.15%`)**, `solver_map_gather_ns` = `0.088 ms` (`9.46%`), `setup` = `0.30%`, `compact` = `0.02%`.
- Inside parallel Step 1a extraction (`micro_diag.patch`, `+1.20%` complete-step perturbation):
  - **Sub-step 1 (`extractSolverContactPair`: collision presence + endpoint `GameObject`/active/retired/registered validation + orientation):** **`75.73%`** of worker sum.
  - **Sub-step 2 (`directSolverSlot`: active-slot resolution):** **`11.55%`** of worker sum.
  - **Combined validation + slot resolution = `87.28%` of extraction** across **`105,187` endpoint visits / `22,000` unique active bodies (`4.78×` redundant visits per unique body!)**.

This experiment implements Astra's **`P10-2` Dense Solver Contact Descriptors** specification: validate and resolve each unique participating `Rigidbody` **once** per step in parallel, then extract contact jobs via compact 16-byte descriptors and integer-indexed `SolverEndpointSnapshot` lookups.

## Architecture & Design Requirements (Astra `P10-2` Spec)

### 1. Replace `ConstraintGraph` bucket entries with 16-byte descriptors (`physicssolvertypes.h`)
```cpp
struct SolverContactDescriptor {
    ColliderPair* pair;
    uint32_t endpointA;
    uint32_t endpointB;
};
static_assert(sizeof(SolverContactDescriptor) == 16);

struct SolverEndpoint {
    Rigidbody* body;
    uint32_t referenceCount;
    uint32_t denseIndex;
};
static_assert(sizeof(SolverEndpoint) == 16);

struct SolverEndpointSnapshot {
    uint32_t solverSlot;
    uint32_t flags;
};
static_assert(sizeof(SolverEndpointSnapshot) == 8);
```
- Replace `std::array<std::vector<ColliderPair*>, TOTAL_BUCKETS> buckets;` with `std::array<std::vector<SolverContactDescriptor>, TOTAL_BUCKETS> buckets;`.
- `endpointA` and `endpointB` are stable, graph-owned endpoint IDs in **canonical pair order** (`pair->getObjectA()`'s cached RB and `pair->getObjectB()`'s cached RB).
- **Keep `ColliderPair` at `sizeof == 160` and `alignof == 32`** (`P5b-3a` layout untouched!). Retain `cachedRbA/B` on `ColliderPair` for island management and removal.
- **Do NOT store endpoint indices in `Rigidbody`** and do NOT allocate a registry-sized sparse array.

### 2. Graph-owned endpoint table inside `ConstraintGraph`
Maintain inside `ConstraintGraph`:
- `std::vector<SolverEndpoint> endpoints` — stable indexed storage with an intrusive free list (`std::vector<uint32_t> freeEndpointIds` or intrusive index chain).
- `std::vector<uint32_t> denseEndpoints` — dense list of currently occupied endpoint IDs (for cache-friendly parallel Stage 1 resolution!).
- Internal `Rigidbody* -> uint32_t endpointIndex` hash map (using existing `FlatHashMap` infrastructure with integer slot value — **used ONLY on serial graph insertion and removal**, NEVER during solver traversal!).
- `DefaultInitVector<SolverEndpointSnapshot> endpointSnapshots` (or reusable `std::vector<SolverEndpointSnapshot>`) indexed by stable endpoint ID.

### 3. Ownership, Synchronization & Exception Safety (All Persistent Graph Mutations Remain Serial)
Verify every lifecycle boundary:
- **Graph insertion (`insertContactIntoGraph` in `physicscontacts.cpp`):** Establish allocation capacity (bucket + endpoint lookup/vectors) and acquire both endpoint IDs from the original `cachedRbA/B` under RAII/rollback safety **before** publishing `solverColor`, `solverColorSlot`, `solverColoredMask`, and `contactCount`. Increment endpoint `referenceCount`s and append `SolverContactDescriptor{pair, idA, idB}`.
- **Graph removal (`removeContactFromGraph`):** Swap-remove the descriptor in `buckets[color]`, repair the moved `descriptor.pair->solverColorSlot`, release original color reservations (`solverColoredMask`), and decrement `referenceCount` for `descriptor.endpointA` and `descriptor.endpointB`.
- **Last endpoint reference (`referenceCount == 0`):** Erase `body` from the lookup map, swap-remove its `denseIndex` in `denseEndpoints`, repair the moved endpoint's `denseIndex`, clear `body = nullptr`, and push the stable endpoint ID onto the free list.
- **Rigidbody replacement (`ensureDynamicContact` in `physicsislands.cpp`):** Existing removal + reinsertion path releases old descriptors/endpoints before acquiring replacement endpoints.
- **Collider/body retirement (`removeRigidBodyComponent` in `physicsmanager.cpp`):** Descriptors are released before storage reclamation; never resolve removal ownership through current component attachments — always use the descriptor's own `endpointA/B`.
- **Sleep/wake & body-type change & active-list swap-removal:** No descriptor updates needed on active-list swap-removal; Stage 1 resolves fresh `activeBodyIndex` / sleep / moving-kinematic state each step after `wakeIslandEndpoints()` and the final `reconcileBodyParticipationChanges()`.
- **Scene clearing (`ConstraintGraph::clear()`):** Clear descriptors, `endpoints`, `denseEndpoints`, `freeEndpointIds`, endpoint lookup map, and `endpointSnapshots`.

### 4. Solver Execution (`physicssolver_colored.cpp`)
- **Zero-contact guarantee:** When `graph.contactCount == 0`, keep the existing early return in `solveDynamics()` — zero endpoint allocations, zero snapshot traversal, zero hash lookups!
- **Stage 1 — Resolve unique endpoints (parallel when `allowParallel` and `denseEndpoints.size() >= 256`, else serial):**
  - Resize `graph.endpointSnapshots` to `graph.endpoints.size()` (remember `.clear()` before `.resize()` if using `DefaultInitVector`!).
  - For each occupied `id = denseEndpoints[i]`:
    - Validate `Rigidbody* rb = endpoints[id].body` (registered, not retired, owning `GameObject` non-null and active) **once per unique endpoint**.
    - Compute `solverSlot` using the exact P10-1 direct-slot convention:
      * Invalid endpoint -> `solverSlot = UINT32_MAX`, valid flag = `0`
      * Static or sleeping -> `solverSlot = 0` (`STATIC_SOLVER_BODY_SLOT`), valid flag = `1`
      * Awake dynamic -> `solverSlot = 1 + rb->getActiveBodyIndex()`, valid flag = `1`
      * Moving kinematic -> `solverSlot = 1 + awakeDynamicCount + rb->getActiveBodyIndex()`, valid flag = `1`, moving-kinematic flag = `1`
- **Stage 2 — Extract contact jobs (parallel Step 1a, or serial lazy-map fallback when `!allowParallel || totalActiveBodies > 4 * graph.contactCount`):**
  - Traverse `SolverContactDescriptor`s in existing bucket order.
  - Read `const auto& snapA = snapshots[desc.endpointA];` and `const auto& snapB = snapshots[desc.endpointB];`.
  - If either endpoint is invalid OR `Collision* collision = desc.pair->getCollision()` is null or has `contactCount == 0`: mark invalid and flag `bucketAnyInvalid[bIdx]`, preserving P10-1's exact lockstep compaction of `jobs` and `jobKinds`!
  - **CRITICAL — Never persist reference/incident orientation in the descriptor!** Box-box narrow phase (`physicsgeometry.cpp:185`) can reverse `referenceObject` while keeping the same graph membership. Always determine orientation from the current `collision->getReferenceObject()` (comparing against `pair->getObjectA()` or `pair->getObjectB()`), then place `(slotRef, slotInc)` and `(rbRef, rbInc)` in exact reference/incident order!
  - Classify `jobKind` (`JOB_KIND_SCALAR` if either snapshot has the moving-kinematic flag, else `1-pt` / `2-pt` from `collision->getContactPoints().count`) without calling `isMovingKinematic()` again!
- **Stage 3 — Gather, Prepare, Iterations & Writeback:**
  - Preserve P10-1's exact participation marking (an endpoint in `denseEndpoints` with zero usable contacts this step must remain unmapped!), `LocalIndicesGuard`, `P10-1-det`'s global-rank `wideLimit[2]` scalar-tail identity preservation, and exact solver mathematics.
  - Preserve **0/384 exact counter parity** on `many_pyramids` and bit-exact 1-vs-N worker parity!

## Verification & Mutation Testing (`tests.patch`)

Add focused tests (registered in `engine/tests/grid_pairs_test.cpp` `main()` table so `--filter P10_2` works!):
1. **Endpoint ref-counting, swap-remove, free-list reuse & clear:** Create/destroy/churn dynamic + static + kinematic contacts across multiple steps, replace `Rigidbody` on a contacting object, retire bodies mid-contact, and assert `endpoints` ref-counts, `denseEndpoints` / `denseIndex` bijection, free-list recycling, and `clear()` cleanliness.
2. **Reference/incident orientation flip while staying in graph:** Construct a persistent box-box contact where the box rotates/slides so `collision->getReferenceObject()` flips between `objectA` and `objectB` without leaving `ConstraintGraph`, and verify exact impulse/motion parity against serial/unmodified behavior!
3. **Invalid endpoint / zero-point collision compaction & partial participation:** Deactivate a body in `Phase::Simulation` (`InvalidCompaction`), test `LifecycleRemap` (`600/300`), test an endpoint in `denseEndpoints` whose collision becomes empty (must stay unmapped), and test `P10ParallelSolverScalarTailIdentity` (257 bodies, `0.0f` bit-exact 1-vs-N parity!).
4. **Disposable negative controls (verify killed, then revert before generating patches!):**
   - **NC1 (Stale orientation):** Hardcode canonical `(A, B)` instead of checking `collision->getReferenceObject()` -> verify orientation-flip / pyramid test fails!
   - **NC2 (Broken `denseIndex` repair):** Skip updating `endpoints[movedId].denseIndex` on last-ref swap-remove -> verify endpoint lifecycle test catches corruption!
   - **NC3 (Invalid snapshot bypass):** Skip checking snapshot validity flag during Step 1a -> verify `InvalidCompaction` catches it!
5. **Cloud build & checks (fast lean workflow):**
   - Build ONLY `--target platformator_grid_pairs_test platformator_grid_unwind_test platformator_physics_bookkeeping_test platformator_contact_events_test platformator_benchmark_runner platformator_benchmark_contract_test` in Debug (`PHASE_TIMINGS=ON`) and run them (including `grid_pairs_test --filter P10`).
   - Report retained `ConstraintGraph` memory footprint (`buckets`, `endpoints`, `denseEndpoints`, `endpointSnapshots`, lookup map capacity) on `many_pyramids` and after `clear()`.
   - Compile only `physicssolver_colored.cpp.o` in Release `PHASE_TIMINGS=OFF` and verify `0` diagnostic/timer symbols via `nm -C`.
   - Verify clean sequential `git apply --check --whitespace=error` for `implementation.patch` and `tests.patch` on a fresh detached checkout.

## Delivery

Return `report.md`, `implementation.patch`, and `tests.patch` to `Platformator-Sync/from_gemini/p10-2-dense-descriptors/` via `platformator-handoff`. No commits or pushes.
