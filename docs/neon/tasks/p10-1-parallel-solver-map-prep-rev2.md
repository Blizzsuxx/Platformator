# P10-1-rev2 — Zero-Copy Direct-Placement Parallel Solver Map, Prepare & Writeback

```yaml
task_id: p10-1-parallel-solver-map-prep-rev2
branch: branch-for-testing-new-approach
base_commit: latest_published
skills: [platformator-handoff, perf-prototype-protocol, mutation-test-pass]
deliverables: [report.md, implementation.patch, tests.patch]
```

Pull the latest revision on `branch-for-testing-new-approach` (which includes `P5d-SG+fixes`, `P10` solver sub-phase instrumentation, and `P6-MG1-rev2` — record the exact tested commit SHA in `report.md`) and read `docs/neon/context/project.md` and `docs/neon/context/current-research.md`. Use an isolated clone. No commits or pushes.

## Context & Review Findings from `p10-1-parallel-solver-map-prep` (v1)

Review of the first prototype (`p10-1-parallel-solver-map-prep`, based on `a398bcfd`) confirmed clean `solver_map_ns` and `solver_writeback_ns` parallelization, clean `PHASE_TIMINGS=OFF` disassembly, and 3/3 mutation kills, **but identified three issues that must be resolved before local hardware timing and blind `review-swarm` audit**:

1. **`solver_prepare_ns` regressed on 2 vCPUs (`3.273 → 3.332 ms`) due to 4× scratch bandwidth + serial zero-init:**
   - v1 packed all wide blocks (`832 B` `WideConstraint8` + `192 B` `WideConstraint8Cold` = `1 KiB`/block ≈ `6.6 MiB` on `many_pyramids`) into temporary per-chunk `chunk.wide`/`chunk.cold` vectors, then ran a **serial** `batch.wide.resize(totalWide); batch.cold.resize(totalWide);` (memsetting all `6.6 MiB` to zero on the caller thread because `WideConstraint8`/`WideConstraint8Cold` have default member initializers `= {}`), then ran a second `tbb::parallel_for` (`scatterChunk`) copying all `6.6 MiB` again (total ~26.4 MiB traffic + 2 barriers + potential reallocation during `flushTail` `emplace_back()`).
   - Similarly, `SolverMapNs` ran serial `resize()` zero-initializations on `batch.jobs` (`1.68 MiB`), `buf.states`/`forces`/`prep` (`1.41 MiB`), and `buf.localIndices` (`88 KB`) — ~`9.8 MiB` total serial `memset` per step on `many_pyramids` immediately overwritten by workers.
2. **Atomic store contention on `participating`:**
   - `many_pyramids` visits each participating body ~4.8× across colors; unconditional relaxed `.store(1u)` dirties shared cache lines repeatedly across workers. A relaxed read-before-write (`if (flag.load(relaxed) == 0u) flag.store(1u, relaxed)`) keeps already-marked lines in Shared state.
3. **Missing correctness/parity coverage (Astra `P10-1` gates + `P6-MG1-rev2` base):**
   - Base must be the latest published revision on `branch-for-testing-new-approach` (which includes `P6-MG1-rev2` `7d383741`).
   - Add regression tests for: `mapped → unmapped → remapped` lifecycle transitions on the same bodies, active-list swap-removal before parallel solve, a completely contact-free following frame, mixed 1-point + 2-point contacts with `< 4` scalar tail remainders in a large single color, and `OVERFLOW_COLOR` serial ordering.
   - Report the **exact max position/velocity/angular-velocity diff** between `workers=1` and `workers=2` (and baseline vs patched) on `many_pyramids`, not only counter parity.

## Scope & Design Requirements

Implement the revised design cleanly in `engine/src/physics/physicssolver_colored.cpp`, `engine/src/physics/physicssolvertypes.h`, `engine/src/physics/physicssolver_simd.h`, and `engine/src/physics/physicsmanager.h` without changing solver math, public API/ABI, or benchmark schema (`schema_version = 7`, 97 `grid_diagnostics` keys):

### 1. Eliminate Serial Zero-Initialization (`DefaultInitAllocator<T>`)
- Add a small standard C++20 `DefaultInitAllocator<T>` (inheriting `std::allocator<T>`, overriding 0-arg `construct(U* p)` to `::new (static_cast<void*>(p)) U;` and forwarding multi-arg `construct`) in `physicssolvertypes.h`, with an alias `DefaultInitVector<T> = std::vector<T, DefaultInitAllocator<T>>`.
- Make `WidePoint8`, `WideConstraint8`, `WideConstraint8Cold`, `SolverBodyState`, `SolverBodyForce`, `BodyPrepCache`, and `SolverPreStepJob` trivially default-constructible aggregates (remove `= {}`/`= 0`/`= nullptr` default member initializers while keeping value-initialization `T{}` zeroed everywhere an empty/sentinel/partial block is constructed). Verify with `static_assert(std::is_trivially_default_constructible_v<...>)` and keep existing `sizeof`/`alignof`/`offsetof` `static_assert`s intact!
- Add `WideConstraint8::resetMasks() noexcept` (zeroing only the 6 `uint8_t` mask fields).
- Use `DefaultInitVector` for `SolverBatch::jobs`, `SolverBatch::wide`, `SolverBatch::cold`, `SolverBatch::jobKinds`, and `SolverBodyBuffers::{states, forces, prep, localIndices}`:
  - For **full 8-lane wide blocks**, call `wide.resetMasks()` in the worker before packing all 8 lanes via `packWideContactLane` + `finalizeWideEffectiveMasses8AVX2` (confirm every single read field of `WideConstraint8` and `WideConstraint8Cold` is written across all 8 lanes for both 1-point and 2-point groups!).
  - For **partial wide blocks (`4..7` lanes)**, explicitly value-initialize `wide = WideConstraint8{}; cold = WideConstraint8Cold{};` before packing lanes `0..count-1`.
  - In `SolverMapNs`, explicitly initialize slot `0` (`STATIC_SOLVER_BODY_SLOT`) with `SolverBodyState{}`, `SolverBodyForce{}`, and `BodyPrepCache{}` (when `WithCache`), and ensure every `1..totalActiveBodies` entry is written by `populateBodyRange` (including zeroing unmapped `states`/`forces` and setting `UNMAPPED_SOLVER_BODY`).

### 2. Parallel `solver_map_ns` + 1-Byte `jobKinds` Classification
- Retain the serial lazy-map fallback when `!allowParallel || totalActiveBodies > 4 * graph.contactCount`.
- Add `DefaultInitVector<uint8_t> jobKinds` to `SolverBatch` (cleared in `SolverBatch::clear()`, resized alongside `jobs` in parallel map and pushed alongside `jobs` in serial map so **both** paths populate `jobKinds` identically for any color that may split in `SolverPrepareNs`):
  - `0` = scalar (either endpoint is moving kinematic: `slot > awakeDynamicCount` on parallel map, `isMovingKinematic()` on serial map),
  - `1` = 1-point wide-eligible (`pointCount != 2`),
  - `2` = 2-point wide-eligible (`pointCount == 2`).
- In Step 1a (`tbb::parallel_for` over `0..totalPairs`, grain 256, `tbb::static_partitioner()`):
  - Mark `participating` using `std::atomic_ref<uint8_t>` with relaxed read-before-write (`if (flag.load(std::memory_order_relaxed) == 0u) flag.store(1u, std::memory_order_relaxed);`).
  - Write `jobs[idx]` and `jobKinds[idx]` for valid pairs; set `jobs[idx].collision = nullptr` and per-bucket `bucketAnyInvalid[bIdx]` for invalid pairs.
  - Compact any flagged bucket serially in-place, preserving order for both `jobs` and `jobKinds` in lockstep.
- If `count == 0`, call `buf.localIndices.clear()` and return early.
- Step 1b: populate `0..totalActiveBodies` in parallel (`parallelOrSerialRange` / balanced chunks), guarding `mappedBodyCount` strictly under `#if PLATFORMATOR_ENABLE_BENCHMARKS && PLATFORMATOR_BENCHMARK_PHASE_TIMINGS`.

### 3. Zero-Copy Direct-Placement Within-Color Parallel `solver_prepare_ns`
- Keep `ConstraintGraph::OVERFLOW_COLOR` strictly serial (`BatchMode::Scalar`, preserving exact constraint order).
- For any color with `allowParallel && allowWide && batch.jobs.size() >= 256`:
  - Partition `batch.jobs` into `chunkCount = std::max<size_t>(2, balancedChunkCount(batch.jobs.size(), 256))` chunks using `balancedChunkRange`.
  - Pre-count each chunk's `c0` (`kind == 0`), `c1` (`kind == 1`), `c2` (`kind == 2`) by scanning the tiny `uint8_t` `batch.jobKinds` slice (no pointer chases!).
  - Compute exact deterministic per-chunk output offsets BEFORE launching workers:
    - `chunkFullWide = (c1 / 8) + (c2 / 8)`
    - `chunkScalar = c0`
    - `chunkTail1 = c1 & 7`, `chunkTail2 = c2 & 7`
  - Sum `totalTail1` and `totalTail2` across the color's chunks to compute the **exact final output sizes**:
    - `tailWide1 = (totalTail1 / 8) + ((totalTail1 % 8) >= 4 ? 1 : 0)`
    - `tailScalar1 = (totalTail1 % 8) < 4 ? (totalTail1 % 8) : 0`
    - `tailWide2 = (totalTail2 / 8) + ((totalTail2 % 8) >= 4 ? 1 : 0)`
    - `tailScalar2 = (totalTail2 % 8) < 4 ? (totalTail2 % 8) : 0`
    - `finalWide = sumChunkFullWide + tailWide1 + tailWide2`
    - `finalScalar = sumChunkScalar + tailScalar1 + tailScalar2`
  - Call `batch.wide.resize(finalWide)`, `batch.cold.resize(finalWide)` (zero memset!), and `batch.scalar.resize(finalScalar)` **once** before the single parallel dispatch.
- Run **ONE** `tbb::parallel_for` over all `prepareTasks` (split chunks + unsplit small/overflow colors):
  - Split chunks write full 8-lane wide blocks **directly** into `batch.wide[wideWriteIdx]` / `batch.cold[wideWriteIdx]` (using `resetMasks()`), kinematic scalar constraints **directly** into `batch.scalar[scalarWriteIdx]`, and store only the `0..7` remaining jobs per group in `alignas(64) SolverPrepareChunkScratch` (`tailLanes[2][8]`, `tailCounts[2]`, `restitution`) — **zero heap vectors inside `SolverPrepareChunkScratch` and zero `scatterChunk` pass!**
  - Assert in Debug that `wideWriteIdx == task.wideOffset + chunkFullWide` and `scalarWriteIdx == task.scalarOffset + chunkScalar`.
- After the single `tbb::parallel_for` joins, merge each split color's deferred `tailLanes` serially in chunk order directly into `batch.wide[tailWideOffset..finalWide)` / `batch.cold[...]` / `batch.scalar[tailScalarOffset..finalScalar)` using the exact `>= 4` wide / `< 4` scalar flush rule (`group 1` then `group 0`, zero-initializing partial `4..7` blocks with `WideConstraint8{}`/`WideConstraint8Cold{}`), and OR `chunk.restitution` into `batch.restitution`. Assert exact final write cursor equality (`tailWideIdx == finalWide && tailScalarIdx == finalScalar`).

### 4. Parallel `solver_writeback_ns`
- Retain v1's flat parallel `(color, wideRange)` and `(color, scalarRange)` impulse writeback and parallel `awakeDynamicBodies` velocity writeback (`parallelOrSerialRange`).

### 5. Clean `PHASE_TIMINGS=OFF` Codegen
- Verify Release `PHASE_TIMINGS=OFF` `objdump -dr -C` on `physicssolver_colored.cpp.o` has **0** benchmark/diagnostic symbols and **0** compiler warnings.

## Verification

1. **Build & Test Matrix:**
   - Debug (`PHASE_TIMINGS=ON`), Release (`PHASE_TIMINGS=OFF`), Release (`PHASE_TIMINGS=ON`): all 13 `ctest -L '^physics$'` and all `ctest -L '^benchmark$'` tests must pass.
   - If ASan/UBSan is available in the cloud toolchain, run `platformator_grid_pairs_test` and `platformator_physics_bookkeeping_test` under ASan/UBSan to verify zero uninitialized reads or bounds bugs with `DefaultInitAllocator` (report whether run).
2. **Regression tests (`tests.patch` -> `engine/tests/grid_pairs_test.cpp`):**
   - Retain all 4 v1 tests (`PartialParticipation`, `MixedKinematicStatic`, `InvalidCompaction`, `LargeSingleColor`) AND expand/add coverage for:
     - **Lifecycle transitions (`mapped → unmapped → remapped`) + contact-free following frame:** Move contacting bodies off the floor so `graph.contactCount == 0` on the next frame (assert free gravity integration and no stale `localIndices`/`states`), then restore contact and verify remapping parity (`1` vs `6` workers).
     - **Active-list swap-removal before parallel solve:** Deactivate/sleep/destroy bodies from the middle of `awakeDynamicBodies` so trailing bodies swap into lower `activeBodyIndex` slots, then step with `1` vs `6` workers and assert exact parity.
     - **Mixed 1-point + 2-point contacts with `< 4` scalar tail remainders + `OVERFLOW_COLOR` parity:** Single color with `>= 600` contacts containing a non-multiple-of-8 mix of 1-point (e.g., circle-floor or angled corners) and 2-point (box-floor) contacts whose remainders are `1..3` (triggering scalar tail emission), plus a high-degree hub triggering `OVERFLOW_COLOR` serial ordering; assert `1` vs `6` worker parity and exact `solver_wide_blocks`/`solver_scalar_constraints`/`solver_overflow_contacts` counter parity.
3. **Negative-control mutations (disposable, report kills):**
   - **M1:** Report `buf.states.size() - 1` instead of `mappedBodyCount` for `SolverMappedBodies`.
   - **M2:** Omit `buf.localIndices[i] = UNMAPPED_SOLVER_BODY` for unmapped bodies.
   - **M3:** Drop `awakeDynamicCount` offset for moving kinematic bodies in `directSolverSlot`.
   - **M4:** Omit `wide.resetMasks()` on direct-placed full 8-lane wide blocks (or offset `wideOffset` by `+1` on a split chunk) and confirm tests detect the corruption.
4. **Cloud `PHASE_TIMINGS=ON` sanity & exact `many_pyramids` parity:**
   - Run `many_pyramids` (Release, `PHASE_TIMINGS=ON`, 10 warmup + 20 measured steps, `--validate-invariants`) at `workers=1` and `workers=2`, AND compare against stock baseline at `workers=1` and `workers=2`.
   - Report all 11 `solver_*_ns` medians (explicitly labeled sanity-only), `sum(11 solver_*_ns) <= resolve_collisions + 64`, all 7 solver counters, AND **exact max abs/rel state diff** (or final-state checksum/summary diff) on `many_pyramids`! Confirm `solver_prepare_ns` now scales **down** from `workers=1` to `workers=2` (fixing v1's regression).

## Delivery

Return `report.md`, `implementation.patch`, and `tests.patch` to `Platformator-Sync/from_gemini/p10-1-parallel-solver-map-prep-rev2/`. Verify both patches apply cleanly in order (`git apply --check --whitespace=error`) against a fresh checkout of the tested base commit. No commits or pushes.
