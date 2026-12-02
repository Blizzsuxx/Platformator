# Platformator Engine Review and Cleanup Plan

**Baseline** `a6d3765e69eb6202282df0086e488e8477e4a86d`

**Scope** Engine runtime, public headers, physics, rendering, assets, scene I/O, engine-side editor integration, and the engine benchmark runner.

## Executive Summary

Fix detached-body integration, failed broadphase updates, and animation texture ownership first. Correct the benchmark manifest before collecting final paper results. Then remove duplicated code in small passes that preserve the existing physics and rendering contracts.

| Priority | Work | Evidence |
| --- | --- | --- |
| P1 | Make detached-body integration independent of solver dispatch | Reproduced in scalar, grouped AVX2, and both colored configurations |
| P1 | Preserve cell updates when a physics flush fails | Reproduced through a raycast after recovery |
| P1 | Retain textures during animation clip reload | Ownership path confirmed by inspection |
| P1 for evaluation | Correct worker, build, and sample-count metadata | Affinity mismatch reproduced. Build and completion predicates checked in source |
| P2 | Align sleep and wake decisions and fix scene round-trips | Reproduced with focused runtime fixtures |
| Cleanup | Remove repeated bookkeeping and improve test coverage of production paths | Track the diff and validate each change against its callers |

## Part 1 Correctness Fixes

### P1 Detached Bodies Integrate Differently Across Solver Paths

When a split check finds that a large island is still connected, it sets a cooldown. If a body then loses its last solver contact, the cooldown can keep it in the island's body list. The scalar single-island solver maps bodies from contacts. Grouped AVX2 and both colored solvers populate awake island members eagerly. A detached body can therefore receive a solver delta even when no constraint references it. [Island splitting](src/physics/physicsislands.cpp#L465) · [Scalar solver](src/physics/physicssolver_scalar.cpp#L35) · [Grouped solver](src/physics/physicssolver_wide.cpp#L156) · [Colored solver](src/physics/physicssolver_colored.cpp#L40)

The reproduced case applies an acceleration of 120 from rest for one 1/120 s tick. All paths finish with velocity 1. The displacement varies with the integration path.

| Dispatch path | Measured displacement | Acceleration term |
| --- | ---: | --- |
| Scalar single island | 0.00833333 | `a × dt²` |
| Grouped AVX2 | 0.00520833 | `0.625 × a × dt²` |
| Colored scalar and colored AVX2 | 0.00520833 | `0.625 × a × dt²` |

- **Fix.** Give the solver paths the same rule for writable dynamic bodies. A body referenced by a usable solve constraint receives a solver delta. An awake body with zero usable contacts follows the existing free-body integration path. Share the body mapping where practical and keep slot creation stable before parallel constraint packing. Handle an empty usable-constraint set consistently. [Movement commit](src/physics/physicsmanager.cpp#L116) · [Solver body buffers](src/physics/physicssolvertypes.h#L150)
- **Regression.** Build four 33-circle chains for grouped dispatch and a 262-circle chain for colored dispatch. Use tangent circles with gravity off. Let contacts form, remove an extra static contact to establish a split cooldown without disconnecting the chain, then detach and accelerate an end body. Compare velocity and displacement with a free body. Run fresh processes with SIMD enabled and with `PLATFORMATOR_DISABLE_SIMD_SOLVER=1`. Check worker counts 1 and 6 and preserve the existing connected-island determinism assertions. [Existing contact-loss test](tests/physics_bookkeeping_test.cpp#L580)

### P1 Failed Grid Flushes Can Leave Stale Cell Membership

A step moved one box to `x = 1000` and a second beyond the supported grid range. The second box threw during preparation. After correcting it and stepping again, the first box's geometry was at `x = 1000` and its registered range still began at cell `-1` instead of `4`. A raycast at its new position missed. The retry sees the first box's prepared fat bounds and clears `broadPhaseSyncNeeded` before the structural work has been applied. [Collider preparation](src/physics/collider.cpp#L140) · [Grid preparation](src/physics/broadphase/grid.cpp#L675)

- **Fix the reproduced path first.** Keep a prepared structural update pending through retries and consume it when the cell update has been queued successfully. Validate derived geometry and the cell range before publishing changes that queries can observe. Keep the tight bounds, cached geometry, and state version coherent when range validation fails. [Collider publication](src/physics/collider.cpp#L147) · [Box geometry](src/physics/boxcollider.cpp#L80)
- **Harden structural rollback separately.** Review add, repair, remove, and filter-driven reinsertion at allocation boundaries. Preserve the old registered range until cell operations can be committed, and make partially queued operations safe to retry. Make the standalone `AABB::add` rollback allocation-free so a second allocation failure cannot bypass binding cleanup. [Cell range publication](src/physics/broadphase/grid.cpp#L572) · [AABB rollback](src/physics/broadphase/aabb.cpp#L50)
- **Regression.** After rejecting one collider edit and correcting it, require the other collider to be in the new cells, get picked up by a raycast, and generate the expected contact transitions. Exercise serial prep and a batch large enough to enter parallel prep. Extend the existing allocation-failure cases for any structural rollback changes. [Membership failure tests](tests/membership_exception_test.cpp) · [Raycast tests](tests/raycast_test.cpp)

### P1 Animation Clip Reload Can Release a Pending Texture

The rebind pass collects raw pointers to destination texture wrappers. Replacing an earlier frame can release its previous texture. When that frame held the final reference and a later pending entry targets the same wrapper, the later entry will refer to freed storage. The cache removes wrappers on final release. [Frame rebind](src/assets/assetstore.cpp#L354) · [Cache release](src/assets/assetstore.cpp#L100) · [Texture region ownership](include/platformator/texturewrapper.h#L64)

- **Fix.** Retain each selected destination in `PendingFrameRebind` before changing frame references. Keep the retained references alive for the duration of the rebind pass. Keep alias publication coherent if an update throws.
- **Regression.** Reload a multi-frame clip with reversed texture targets and no independent references to those targets. Verify the frame bindings, alias lookups, and final releases. Run this case with address and undefined behavior sanitizers. [Asset runtime tests](tests/asset_runtime_exception_test.cpp)

### P2 Sleep and Wake Decisions Disagree

**Mixed islands.** In a scripted fixture that kept an unsupported, gravity-enabled neighbor quiet and in contact, its neighbor fell asleep at steps 31, 62, and 93 and woke one step later each time. The sleep predicate ignores unsupported gravity, while the wake predicate treats it as a disturbance. The wake predicate also uses smaller motion thresholds. [Mixed-island sleep](src/physics/physicssleep.cpp#L70) · [Wake predicate](src/physics/physicsislands.cpp#L15)

- Align the mixed-island disturbance rule with the cases that immediately wake a body. Keep the separate quiet-body thresholds for entry to sleep and cover low-speed impacts, stationary support, moving platforms, and the repeated wake fixture.
- Check stationary kinematics separately. A stationary kinematic currently qualifies as a moving body for solver membership. It can keep sleeping dynamic contacts in islands even though both endpoints map to the static solver slot. Test stopping and restarting a platform before changing participation rules. [Body predicates](include/platformator/rigidbody.h#L172) · [Contact participation](src/physics/physicscontacts.cpp#L85)

**Shape changes.** Increasing a sleeping circle's radius from 5 to 10 produced a contact with a static circle. The dynamic body was still asleep and embedded six steps later. Size and offset setters queue geometry changes, and scaling the owner already wakes its body. [Collider setters](src/physics/collider.cpp#L69) · [Owner scale setter](src/core/gameobject.cpp#L231)

- Share the relevant shape-change bookkeeping and wake the attached dynamic body when a dimension or offset changes. Refresh inertia when the inputs to its existing formula change. Preserve no-op setters. Test a size increase and an offset edit against a static obstacle. [Existing geometry tests](tests/physics_geometry_test.cpp)

### P2 Scene Saving and Transform Validation

**Hierarchy depth.** A scene at depth 257 saved successfully and failed to reload. The loader allows a maximum depth of 256, counting the root as depth zero. Share the limit at the scene write boundary before replacing the destination. Test the accepted boundary and verify that a rejected save preserves the existing file. [Load validation](src/scene/scenebuilder.cpp#L23) · [Scene write](src/scene/scene.cpp#L92) · [Scene I/O tests](tests/scene_io_contract_test.cpp)

**Descendant positions.** The precheck adds a common delta to cached immediate world positions. The update adds each node's local position to its parent's new position. Near the float limit, one finite edit was rejected and another accepted edit produced infinity. Validate using the same parent-first arithmetic as the update. Keep the leaf case simple and avoid recomputing the same descendant positions if validation and publication can share the traversal result. Test finite opposite-sign moves and rejection before any object changes. [Position validation](src/core/gameobject.cpp#L135) · [Position update](src/core/gameobject.cpp#L197) · [Hierarchy tests](tests/transform_hierarchy_test.cpp)

### Scene Request Timing and Reconciliation

Deactivating one of two touching objects while the runtime was idle fired the other object's exit callback. The callback requested a scene clear. The objects remained until the next simulation step, which applied the clear. The scene contract explicitly keeps pending requests queued across idle local mutations. [Idle flush](src/core/gamemanagermutations.cpp#L203) · [Mutation commit](src/core/gamemanagermutations.cpp#L454) · [Scene transition contract](tests/scene_transition_contract_test.cpp#L133)

- Document and test the next-step behavior specifically for idle collision-exit callbacks. If the engine adopts an earlier boundary for these callbacks, define how their requests interact with already-queued requests and keep scene retirement outside the callback.
- Preserve queued reconciliation on a transient failure. Retirements can still be referenced by grid work, so drain them after safe reconciliation. Test a retry and preserve the original callback error when a subsequent failure would otherwise mask it. [Reconciliation retry](src/core/gamemanagermutations.cpp#L244) · [Scene transition tests](tests/scene_transition_contract_test.cpp)

### P3 API Hardening and Follow-Up Checks

| Area | Finding and next step |
| --- | --- |
| Asset lifetime | Bound `AssetReference<T>` values must be released within their owning runtime. Release removes the debug serial assertion, so access or destruction after teardown can touch freed storage. If hardened, check the serial before dereferencing or releasing a stored pointer and define the stale-binding result. Cover move, reset, and destruction after teardown. [Reference release](include/platformator/assetreference.h#L253) · [Lifetime assertion](include/platformator/assetreference.h#L280) |
| Script startup | Failed behaviors entering normal ticks is documented and explicitly tested. Preserve the policy during cleanup. A change to quarantine failed behaviors needs its own lifecycle contract. Duplicate factory names deserve a separate check because registering a second factory overwrites the first. [Startup test](tests/callback_mutation_test.cpp#L128) · [Factory registry](src/scripting/behaviorfactoryregistry.cpp#L8) |
| JSON input | Keep the existing scene/template preflight for object and component IDs. Audit enum and value fields at their entry points for coercion, overflow, and partial mutation. Extend the shared parsing helpers only where the accepted input and error behavior match. [Subtree validation](src/scene/scenebuilder.cpp#L25) · [Component I/O](src/scene/scenecomponentio.cpp#L457) · [Object references](include/platformator/objectreference.h#L145) |
| Body setters | Impulses use a momentum threshold to wake sleeping bodies, while velocity setters use a velocity threshold. Decide the wake rule in terms of applied velocity change and cover both light and heavy bodies. Define whether sleeping setters can store motion below the threshold and whether force and torque writes to non-dynamic bodies should round-trip. [Body setters](src/physics/rigidbody.cpp#L119) · [Impulse](src/physics/rigidbody.cpp#L338) |
| Raycast work | The endpoint tolerance grows with world-coordinate magnitude and can span many cells. The DDA also permits long empty traversals in sparse scenes. Add a large-coordinate boundary case and a sparse-world work check before changing the tolerance or fallback heuristic. Preserve tangencies, shared corners, and nearest-hit ordering. [DDA](src/physics/physicsraycast.cpp#L326) · [Fallback selection](src/physics/physicsraycast.cpp#L548) |
| Editor session | Direct launch options can reach descriptor cleanup before validation, while the normal CLI enforces descriptors 3, 4, and 5. Validate before adopting descriptors and test constructor-failure ownership. For the inspection gate, test a response followed by queued frame events under backpressure and release the gate when the response itself finishes writing. [CLI validation](src/core/runtimeoptions.cpp#L79) · [Descriptor setup](src/editor/editorsession.cpp#L168) · [Event flush](src/editor/editorsession.cpp#L823) |
| Rendering and playback | The first cropped sprite on a texture switch resolves dimensions before the batch adopts that texture. A later cropped sprite then fills the cache for the same batch. Carry the dimensions forward while preserving rejection of invalid source rectangles. Add playback contract tests before changing resume on a finished clip or the order of immediate audio replay operations. [Sprite batch](src/rendering/spriterenderer.cpp#L658) · [Animator resume](src/animation/animator.cpp#L100) · [Audio replay](src/audio/audio.cpp#L124) |

## Part 2 Benchmark and Paper Checks

- **Record requested and effective worker caps.** The manifest currently records the oneTBB global limit. With a six-worker request pinned to one CPU, that value was 6 and the physics cap was 1. Record both and have scaling drivers validate the effective cap for each plotted series. The cap describes available concurrency. Individual stages still choose serial execution below their thresholds. [Manifest fields](src/benchmark/benchmark_runner.cpp#L599) · [Physics worker cap](src/physics/physicsmanager.cpp#L26)
- **Align timing eligibility and completion.** Require the Release configuration for timing-eligible captures, matching the sweeper, and retain the existing debug, sanitizer, probe, and pacing checks. Make completion reflect the requested measured work and sample retention. A quit can currently yield `complete_capture: true` with fewer samples than requested. The sweeper checks both counts already. Test short capture, normal completion, and any schema compatibility needed by readers. [Eligibility](src/benchmark/benchmark_runner.cpp#L593) · [Sample completion](src/benchmark/benchmark.cpp#L236) · [Sweeper checks](benchmarks/sweep_scaling.py#L105)
- **Describe stationary and moving culling profiles accurately.** Stationary partial-visibility profiles place visible sprites first. Warmed stationary frames reuse the cached visible selection and skip the per-sprite visibility branch. The layout can still affect rebuilds and locality. If evaluating rebuild cost, use a deterministic interleaved profile with the same visible count and label it separately. [Profile construction](src/benchmark/benchmark_scenarios.cpp#L85) · [Selection reuse](src/rendering/spriterenderer.cpp#L396) · [Cache-hit assertions](tests/render_culling_test.cpp#L496)
- **State the physics boundaries.** Interactive simulation advances at 120 Hz. The broadphase uses grid-subdivided incremental sweep-and-prune with segmented endpoint lists. Velocity-expanded fat AABBs reduce broadphase updates and keep a conservative candidate set. The engine combines cell overlap deltas before generating discrete narrow-phase contacts. The four solver substeps operate on those contacts. Report solver dispatch thresholds and measured workload shape, since a dominant island and several similar islands take different paths. [Tick rate](src/core/constants.h#L10) · [Grid flush](src/physics/broadphase/grid.cpp#L975) · [Physics stage](src/core/gamemanager.cpp#L459) · [Solver dispatch](src/physics/physicssolver.cpp#L255) · [Substep count](src/core/constants.h#L46)
- **Label historical evidence by build and workload.** Keep focused comparisons within 50 MiB and 600 seconds per capture, with build identities, commands, and raw timings. Historical observations with deleted raw artifacts cannot substantiate checksum or sample-level claims. [Benchmark artifact policy](../AGENTS.md)

## Part 3 Cleanup Waves

### Wave A Local Deletions and Consolidation

1. Remove duplicate debug-object clearing from the two callers of `runSimulationStep()`. Give advance-request clearing one owner on success and preserve exception cleanup. [Frame loop](src/core/gamemanager.cpp#L425)
2. Use one private collider operation to mark geometry, filter, or response dirty and enqueue registered colliders. Reuse the existing cell traversal for filter removal. Keep remove/add witness deltas in one batch and retain the geometry work-probe semantics. Do this after fixing the grid retry path. [Dirty setters](src/physics/collider.cpp#L120) · [Cell traversal](src/physics/broadphase/grid.h#L131)
3. Use the existing `FlatCellMap::forEach` in its handful of engine and test callers, then remove the internal iterator and entry proxy if the callers compile without them. Keep iteration order and const access. [Cell map](src/physics/broadphase/gridmaps.h#L22) · [Test caller](tests/membership_exception_test.cpp#L528)
4. Remove the unreachable empty-clip frame application in `Animator::setCurrentClip()`. Share debug-draw option parsing between the normal runner and benchmark runner, removing the synthetic argument array. Preserve documented tokens and errors. [Animator](src/animation/animator.cpp#L238) · [Debug options](src/core/runtimeoptions.cpp#L114) · [Benchmark parser](src/benchmark/benchmark_runner.cpp#L267)

### Wave B Physics Simplification After Correctness

1. Share body mapping as part of the detached-body fix. After testing type changes, splits, merges, and body retirement, decide whether the unmapped-body fallback can become an assertion. Parallel island dispatch relies on each writable body belonging to one island. Keep `PLATFORMATOR_DISABLE_SIMD_SOLVER` for reproducibility. [Mapping fallback](src/physics/physicssolver_scalar.cpp#L47) · [SIMD switch](src/physics/physicssolver_simd.h#L15)
2. Shorten colored constraint packing with reserve and append if a focused comparison supports it. Treat masked SIMD tails as their own change with scalar and SIMD output checks and a representative single-island comparison. [Colored packer](src/physics/physicssolver_colored.cpp#L94)
3. Reduce grid pair-queue duplication while preserving endpoint ownership, stable publication order, and existing worker cutoffs. Keep the cheap tight-bounds predicate in the hot loop. Consolidate checkpoint or raycast traversal only with boundary and churn coverage. The invariants are minimum-before-maximum at equal coordinates, valid chunk links and checkpoints, inclusive overlap, and one global pair lifetime across all cell witnesses. [Pair queue](src/physics/broadphase/grid.cpp#L811) · [Projection ordering](src/physics/broadphase/projectionproxy.h#L13) · [Checkpoint operations](src/physics/broadphase/localsortarray.cpp#L119)

### Wave C Ownership and Serialization

1. Consolidate behavior registration storage if it preserves descriptor conflict checks, factory and inspector pairing, and discovery order. Keep macro changes readable and verify installed consumer headers. [Registry](src/scripting/behaviorfactoryregistry.cpp#L8) · [Public macros](include/platformator/scriptregistration.h)
2. Simplify `AssetReference<T>` storage once stale-binding behavior is decided. The bound path getter reads the asset's path, which makes the copied path a candidate for removal. Preserve unresolved paths and their serialization. Update allocation-failure tests only after verifying ownership and eviction through the new path. [Asset reference](include/platformator/assetreference.h#L90) · [Allocation tests](tests/asset_runtime_exception_test.cpp)
3. Consolidate repeated hierarchy and retirement walks where visitation order, mutation safety, and memory reuse match. Preserve published and immediate transform semantics and the teardown callback boundaries. [Transform traversal](src/core/gamemanagermutations.cpp#L46) · [Retirement traversal](src/core/gamemanagermutations.cpp#L308)

### Changes Requiring a Contract or Measurement

- Treat `ClipPoints`, `Collision::setContactPoints()`, and `BoxCollider::getSupportEdge()` as public API decisions. Move internal tests to production paths where practical and account for SDK callers before deleting public declarations. [Collision API](include/platformator/collision.h#L55) · [Box API](include/platformator/boxcollider.h#L71)
- Keep the advertised benchmark aliases while callers can rely on them. `freeSlotIndices` is filled on removal and consumed on respawn. A shorter churn implementation must preserve deterministic slot reuse and stable population. [CLI options](src/benchmark/benchmark_runner.cpp#L239) · [Churn](src/benchmark/benchmark_scenarios.cpp#L837)
- Substantiate performance-sensitive deletions one at a time. This includes checkpoint cancellation, AABB batch removal, weighted queueing, object-pool replacement, and SIMD tails. Judge each patch by code removed, clearer invariants, and preserved observable behavior.

## Verification

1. Land the P1 runtime changes with their smallest regressions. Run the engine's physics bookkeeping, geometry, support, raycast, membership exception, asset runtime, collision callback, and scene I/O tests as applicable. Add the detached-body case to the bookkeeping suite and keep scalar and SIMD test processes separate.
2. Test the benchmark metadata changes with the runner contracts and a single-CPU affinity case. Run renderer correctness with the existing culling and ordering tests after renderer edits.
3. Run the regular engine suite after each cleanup wave. Check the SDK consumer if a public header or dependency visibility changes. Use address and undefined behavior sanitizers for the texture reload and rollback cases.
4. After correctness passes, compare only the affected hot path with a focused capture under the repository limits. Track source-line changes per patch and report measured behavior for the tested workload.

At the baseline, 39 selected engine tests passed, two runtime tests also passed with debug drawing enabled, and nine focused tests passed in the follow-up review. A bounded check matched brute-force broadphase candidate membership for 220 colliders over 65 steps under worker caps of 1 and 6. The reproduced failures above concern cases outside those passing checks.

## Implementation Status

The detached-body solver paths share body mapping and use free-body integration when no usable contact remains. Clip reload retains the destination textures through rebinding. Standalone AABB insertion rolls back without allocating.

Grid preparation preserves the last valid published geometry of box and circle colliders when range validation fails. Cell additions, removals, and updates get queued before the new membership is published. A retry discards superseded additions and keeps at most one pending entry per cell. Allocation-injection coverage exercises a multi-cell move with both the original and a revised destination after a failure. Endpoint repair and removal inside an AABB and whole-grid cell-size rebuilds still need their own allocation-failure coverage and rollback.

The sleep and wake checks now share the disturbance predicate. Geometry edits wake the attached body, and a stationary kinematic neighbor leaves an otherwise sleeping dynamic contact out of the solver. Scene saving uses the loader's depth limit, local position edits validate descendant positions before publication, and idle collision-exit requests take effect at the next simulation step. Reconciliation preserves the original callback exception when a later failure interrupts the commit.

The frame loop, collider dirty setters, cell iteration, animator, debug option parsing, behavior registration storage, and cropped sprite texture-size lookup were simplified. The behavior registry continues to report inconsistent duplicate descriptors and discover registered names in sorted order.

The editor session rejects standard streams and invalid descriptor layouts before taking ownership. Malformed inherited pipe or mapping endpoints still follow the existing constructor cleanup contract. The inspection response releases its gate when the last byte of the response is written, even if later frame events are still queued.

New benchmark manifests record the requested and effective worker counts. Scaling capture drivers check both. Early termination and overwritten samples make the capture incomplete. A one-step Debug smoke test pinned to one CPU recorded a request of six workers and an effective cap of one. This was a metadata check. Performance comparisons for the modified hot paths are still pending.

The remaining API contract decisions and measurement-dependent cleanups are listed above. Verification passed 42 Debug tests, the SDK installation and relocation smoke test, a separate scalar solver run, and seven focused ASan/UBSan tests including the editor protocol and play session. Leak detection was disabled for the known SDL_mixer dependency leak.
