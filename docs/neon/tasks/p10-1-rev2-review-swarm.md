# P10-1-rev2 Blind Adversarial Review (`review-swarm`)

```yaml
task_id: p10-1-rev2-review-swarm
branch: branch-for-testing-new-approach
base_commit: latest_published
skills: [platformator-handoff, review-swarm]
mode: read-only
deliverables: [report.md]
```

Pull the latest revision on `branch-for-testing-new-approach` and read `docs/neon/context/project.md` and `docs/neon/context/current-research.md`. **This is a strictly read-only blind adversarial review — do not build, run tests, edit repo files, commit, or push.**

## Review Target

Audit the candidate `P10-1-rev2` solver parallelization patches published in Git:
- `docs/neon/inputs/p10-1-rev2-impl.patch` (`engine/src/physics/physicssolver_colored.cpp`, `engine/src/physics/physicssolver_simd.h`, `engine/src/physics/physicssolvertypes.h`)
- `docs/neon/inputs/p10-1-rev2-tests.patch` (`engine/tests/grid_pairs_test.cpp`)

Inspect them directly against the current repository sources (`physicssolver.cpp`, `physicssolver_colored.cpp`, `physicssolver_wide.cpp`, `physicssolver_scalar.cpp`, `physicssolver_simd.h`, `physicssolvertypes.h`, `physicsmanager.h`, `physicsmanager.cpp`).

## Required Audit Lenses (`review-swarm`)

Apply adversarial scrutiny across all five areas, ranking findings by severity (**P0** blocker / **P1** correctness or safety gap / **P2** minor or test gap) with exact file/line references and a single **Go / Revise / Reject** verdict:

1. **C++20 Lifetime & Uninitialized-Read Safety (`DefaultInitAllocator` / `DefaultInitVector`):**
   - Check every struct stripped of default member initializers (`WidePoint8`, `WideConstraint8`, `WideConstraint8Cold`, `SolverBodyForce`, `SolverBodyState`, `BodyPrepCache`, `SolverPreStepJob`) across the ENTIRE codebase (not only `physicssolver_colored.cpp`) for any default-initialized local/member read without explicit initialization.
   - Audit `packWideContactLane`, `packWideContactPoint`, `finalizeWideEffectiveMasses8AVX2`, `solveWide8SoftRangeAVX2`, `applyWarmStartWide8RangeAVX2`, `applyRestitutionWide8RangeAVX2`, and `storeWideImpulses` field-by-field for full 8-lane blocks (`resetMasks()`) and partial `4..7`-lane blocks (`WideConstraint8{}` / `WideConstraint8Cold{}`) under both 1-point (`pointCount == 1`) and 2-point (`pointCount == 2`) contacts, with and without restitution, and with static/sleeping (`slot == 0`) endpoints.
   - Audit `SolverBodyBuffers::prepareDirect` and `populateBodyRange` for unmapped bodies, `totalActiveBodies == 0`, `count == 0` early returns, and `WithCache` vs `WithoutCache` transitions across consecutive steps.
2. **Concurrency & C++20 Memory Model:**
   - Audit `std::atomic_ref<uint8_t>` usage on `solverParticipating` and `bucketAnyInvalid` (alignment, lifetime overlap with non-atomic reads/writes, `memset` / TBB barrier happens-before).
   - Audit shared static and shared moving-kinematic endpoints across contacts within the same color bucket and across chunks during Step 1a, Step 1b, direct-placement `SolverPrepareNs`, constraint iterations, and `SolverWritebackNs`.
   - Audit `tasks` / `batch.wide` / `batch.cold` / `batch.scalar` disjointness across concurrent `runPrepareTask` workers and `SolverWritebackNs` workers (including empty intermediate colors and `OVERFLOW_COLOR`).
3. **Direct-Placement Pre-Count, Chunk Alignment & Deferred Tail Merge:**
   - Verify the `chunkCount`, 8-aligned chunk boundary clamping (`std::clamp((rawEnd + 4) & ~size_t(7), begin, jobCount)`), `(c0, c1, c2)` pre-count, `tailWide1`/`tailScalar1`/`tailWide2`/`tailScalar2`, and `finalWide`/`finalScalar` formulas for all edge cases (e.g., `jobCount == 256`, empty chunks if clamped, all-kinematic color, all-1-point, all-2-point, mixed 1-pt/2-pt, `totalTail` = 0, 3, 4, 7, 8, 11, 12, 15, `batch.jobKinds` lockstep compaction when `bucketAnyInvalid != 0`, and serial map + parallel prepare when `totalActiveBodies > 4 * graph.contactCount && batch.jobs.size() >= 256`).
   - Verify `ConstraintGraph::OVERFLOW_COLOR` stays strictly serial (`BatchMode::Scalar`) with exact constraint order preserved.
4. **Exception Safety & Cleanup:**
   - Trace what happens if `resize()` or TBB throws inside `SolverMapNs` or `SolverPrepareNs` (stale `buf.localIndices`, partially populated `batches`, `PhysicsScratch::clear()`).
5. **Regression Coverage & `PHASE_TIMINGS=OFF` Hygiene:**
   - Audit `docs/neon/inputs/p10-1-rev2-tests.patch` for ineffective assertions, missed transitions, or hidden dependencies on `PHASE_TIMINGS=ON`.
   - Confirm all diagnostic-only reductions (`mappedBodyCount`, `chunkMappedCounts`) are strictly guarded out when `PHASE_TIMINGS=OFF`.

## Delivery

Return `report.md` to `Platformator-Sync/from_gemini/p10-1-rev2-review-swarm/`. No commits or pushes.
