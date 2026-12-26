# P6-MG1.5 — Fused Speculative Translation Preparation During Movement (`p6-mg15-fused-translation-prepare`)

```yaml
task_id: p6-mg15-fused-translation-prepare
branch: branch-for-testing-new-approach
base_commit: latest_published
skills: [platformator-handoff, perf-prototype-protocol, mutation-test-pass]
deliverables: [report.md, implementation.patch, tests.patch]
```

Pull the latest revision on `branch-for-testing-new-approach` (must include `P10-1-det`; record the exact tested commit SHA in `report.md`). Use an isolated clone. **Fast cloud build:** unpack `docs/neon/prebuilt/debian12-x86_64-gcc12-deps-release.tar.gz` into `/tmp/deps-release` and pass `-DPLATFORMATOR_DEPS_PREFIX=/tmp/deps-release` (do not run ASan/UBSan/TSan on the cloud VM). No commits or pushes.

## Goal and evidence

In our clean post-Stopping-Point-A profile (`build/physics-reports/post-SPA-profile/report.md`), movement + geometry preparation + publication account for:
- `broad_phase_dynamic` ordinary (`2.951 ms`): `move_ns` `1.231 ms` + `prepare_ns` `0.767 ms` + `publish_ns` `0.638 ms` = **`2.637 ms` (89.3%)**.
- `broad_phase_clusters` ordinary (`4.211 ms`): `move_ns` `1.456 ms` + `prepare_ns` `0.599 ms` + `publish_ns` `0.316 ms` = **`2.371 ms` (56.3%)**.
- `broad_phase_churn` (`5.256 ms`): `move_ns` `1.286 ms` + `prepare_ns` `0.832 ms` + `publish_ns` `0.683 ms` = **`2.803 ms` (53.3%)**.

All 65,536 movers in lanes, clusters, and churn are isolated translation-only roots (`move_translation_only = 65,536`, `hierarchy_fallbacks = 0`). Today, `commitMovedBodies()` visits `Rigidbody -> GameObject -> Collider`, publishes colliders to `colliderChanges`, and then `Grid::prepareColliderGeometry()` immediately re-walks the same 65,536 `Collider -> GameObject` pointers (a 38.5–41.5 MiB working set) to prepare translation-only bounds inside fat bounds.

Before committing to a full `P6-CleanSoA` API/ownership migration, Astra designed **`P6-MG1.5`**: speculatively prepare inside-fat translation geometry **while the body, object, and collider are already hot in cache during `commitMovedBodies()`**, preserving the global validation barrier and zero API/ABI changes.

## Architecture & Requirements

### 1. Nonthrowing translation-only preparation helper (`Collider`)
Extract from the existing translation-only branch of `Collider::prepareSyncFromCache()` (`engine/src/physics/collider.cpp`):
```cpp
bool tryPrepareTranslationInsideFat(PreparedGeometry& geometry) const noexcept;
```
Requirements:
- Returns `true` **only** when the collider is grid-registered with valid fat bounds, has `!isBroadPhaseSyncNeeded()`, no `Filter` or `ShapeOrRotation` dirty flags, valid existing published shape dimensions/orientation, and the newly translated tight bounds remain strictly inside existing fat bounds (using the **exact** existing offset-center, extent, and ordered finite containment arithmetic — zero floating-point drift!).
- Writes **only** to `geometry` (`PreparedGeometry&`); **NEVER mutates any published collider state!**
- Returns `false` whenever ordinary inside-fat translation cannot be proven safe (escaping fat bounds, NaN/Inf/huge coordinates, rotated/scaled/filter-dirty, unregistered, or pending sync) so the existing full `prepareGeometry()` + validation path handles it unchanged!

### 2. Speculative preparation inside `PhysicsManager::commitMovedBodies()`
Enable speculative preparation **only** when ALL preconditions hold before movement workers start:
- Parallel movement publication is eligible (`allowParallel`),
- The grid already has a valid `cellSize` (`grid.hasCellSize()` / `activeCellSize > 0`),
- There are **no** preexisting queued grid changes (`colliderChanges.empty()`) and **no** pending transform work,
- This is the normal post-solve movement commit (`commitMovedBodies` -> immediately following post-solve broad-phase flush).

Implementation:
- Pre-size reusable grid preparation scratch (`PreparedGeometry` array) and a reusable per-mover prepared bitset (`std::vector<uint64_t>` — `8 KiB` for 65,536 bodies; or private per-chunk flag arrays / word-disjoint bitset slices where **each 64-bit word is owned by exactly one chunk/worker** so zero atomics or false sharing occur!) before spawning movement workers.
- Inside the parallel movement loop, for each isolated translation-only mover (`movement.colliderToSync && translated && !rotated`):
  - Call `collider->tryPrepareTranslationInsideFat(geometryScratch[i])` and record the resulting `prepared` bit for index `i`.
- **Queue correspondence validation (after the movement join and existing ordered publication):**
  - Pass a **scoped, transient descriptor** directly from `commitMovedBodies()` to the immediately following post-solve flush ONLY if ALL hold:
    1. Zero hierarchy fallbacks occurred (`!anyFallback`),
    2. The queue started empty and every mover `0..N-1` emitted exactly one collider in exact movement-index order (`colliderChanges.size() == N` and 1:1 correspondence verified),
    3. No intervening transform synchronization introduced extra queued work.
  - Otherwise discard the speculative preparation descriptor completely and run the unmodified `Grid::prepareColliderGeometry()` path.
  - **CRITICAL:** Never store persistent speculative validity on `Grid` that could be read by a later idle commit, callback flush, or retry after a failed validation! Use a scoped RAII/stack descriptor consumed once by the post-solve flush and cleared unconditionally on scope exit.

### 3. Partial-reuse preparation inside `Grid::prepareColliderGeometry()`
When a valid scoped speculative descriptor is active:
- For each chunk `[start, end)`:
  - If **every** entry in the chunk is marked prepared (`allPrepared`), **skip the chunk's preparation loop completely** (and set `hasStructuralOut = 0` for that chunk!).
  - If **some** entries are prepared and some are unresolved (the critical **`broad_phase_churn`** case where ~10k colliders escape fat bounds while ~55k stay inside!), iterate only the unresolved entries (`!isPrepared(i)`) and run the existing full `prepareGeometry()` + structural classification on them!
  - If **none** are prepared, run the existing loop unchanged.
- **Preserve the global validation barrier:** All unresolved range projections and validation checks MUST still complete and throw before `publishColliderGeometry()` begins! An invalid projection in an unresolved entry must remain a retryable pre-publication `std::out_of_range` error (and MUST NOT trigger `movementCommitFailed` or `Phase::Failed`!).
- **Preserve `KnownUniqueRangeGuard`, `abortFlush()`, and `PHASE_TIMINGS` counters** (`prepare_ns`, `move_parallel_ns`, `fat_bound_replacements`, `move_translation_only`, etc.).

## Verification & Mutation Testing (`tests.patch`)

Add dedicated regression coverage (registered in `engine/tests/grid_pairs_test.cpp` `main()` table so `--filter P6Mg15` works, plus unwind check in `grid_unwind_test.cpp` if appropriate):
1. **Bit-exact 1-worker vs. N-worker parity:**
   - Pure inside-fat translation (100% prepared skip path, `>= 2,048` movers).
   - Mixed partial-reuse (churn-like: subset escaping fat bounds, subset rotating, subset filter-dirty, subset staying inside fat bounds -> verifies unresolved entries still trigger structural updates and exact same candidate pairs/poses/counters as serial!).
   - Fallback invalidation cases: (a) preexisting queued collider before movement -> speculative path disabled cleanly; (b) 1 hierarchy fallback body -> speculative path discarded cleanly; (c) body without collider -> 1:1 correspondence false -> discarded cleanly.
2. **Pre-publication validation & raycast retry safety:**
   - Place an out-of-range position (`{1e14f, 0.0f}`) on one mover in the **final** chunk while all earlier chunks succeed speculative translation preparation -> verify `std::out_of_range` throws before publication, **zero** colliders have published geometry mutated, raycasts still observe prior published geometry, runtime does **NOT** enter `Phase::Failed`, and correcting the position allows clean retry!
   - Verify a subsequent idle flush after a failed or successful speculative step never reads stale speculative scratch.
3. **Disposable negative controls (verify killed, then revert before generating patches!):**
   - **NC1:** Skip unresolved entries in a partially-prepared chunk -> verify mixed partial-reuse test catches missed fat-bound replacement / missed contact!
   - **NC2:** Skip checking `anyFallback` / queue correspondence -> verify fallback/preexisting-prefix test catches mismatched `geometryScratch[i]`!
4. **Cloud build & test checks** (using `/tmp/deps-release` unpacked from `docs/neon/prebuilt/debian12-x86_64-gcc12-deps-release.tar.gz`):
   - Debug `ctest -L '^physics$'` (14/14 pass, including `platformator_grid_unwind_test`).
   - Release `PHASE_TIMINGS=OFF` and `ON` benchmark contract tests (`3/3` pass each), verifying zero new diagnostic/timer symbols in `PHASE_TIMINGS=OFF`.
   - Separate `implementation.patch` and `tests.patch`, verified with clean sequential `git apply --check --whitespace=error` on a fresh detached checkout.

## Local Acceptance Gate (measured later on 6 cores)
- Target: **≥5%** reproducible ordinary-lane improvement, positive cluster ordinary result, and no material churn, Dense refresh, or `many_pyramids` regression.

## Delivery

Return `report.md`, `implementation.patch`, and `tests.patch` to `Platformator-Sync/from_gemini/p6-mg15-fused-translation-prepare/` via `platformator-handoff`. No commits or pushes.
