# A safe internal construction boundary

```yaml
task_id: p4b-4b-rev2
branch: branch-for-testing-new-approach
base_commit: 9f2d677e96fa93e3b5112756e0a8b8baccb163b0
skills: [platformator-handoff, perf-prototype-protocol, review-swarm]
deliverables: [report.md, prototype.patch, verification.patch]
```

Read the [project notes](../context/project.md), [original experiment](p4b-4b.md) and [local findings](../../physics/README.md#p4b-4-results) at the brief revision. Save the instructions before switching to the code base. That commit contains loader G and the corrected tests. Use a disposable clone. You may reuse your own prototype in the clone. Deliver a self-contained replacement against Git.

## Decision

Can a caller with a known population group ordinary heap allocations safely behind a small internal boundary? Reproduce or explain both failures in the original design. If safe publication requires invasive changes, document the boundary and recommend a pivot.

1. Create a parent in batch A and a child in B. A accepts `addRigidbody(child)`. Call `parent->addChild(child)` and commit B. The live child points to a staged parent that A can still discard. Check lifecycles without dereferencing freed objects.
2. Create an object named bad at (1e12f, 0) with a 16 × 16 box in an empty runtime. Commit throws on grid projection, yet the batch is committed, lookup finds bad and the next simulation frame throws again.

## Prototype

Use one real caller and an internal descriptor-based builder or equivalent. Keep mutable staged pointers private until successful publication. A flat set of roots suffices if the interface cannot express hierarchy or foreign ownership. Avoid a public batch API, global flags, changes to unrelated workloads or a new allocator. Keep immediate creation, G and grid sizing policy intact.

Map validation, ownership transfer, registration, queueing, flush and callback boundaries. Reject unsupported phases before effects. Validate the final projected geometry against the grid the runtime will actually use, including existing and initially unsized grids. Share engine logic where practical. Specify which errors can occur after publication and what callers observe. Avoid a blanket atomicity promise or a general transaction framework.

## Verification

Make the original ownership fault impossible by construction or test that it is rejected. Cover invalid projection after a valid prefix, old scene and pending work intact, lookup absent, a successful next frame and subsequent valid batch. Test an empty runtime and a populated grid. Include the automatic sizing threshold and check for handling of transforms. Run scene contracts, mixed registration and callback-order checks including mutation, replacement, teardown and sanitizer checks if feasible.

Compare deferred interleaved and deferred grouped allocations under identical publication, reserve, validation, grid and caller histories. Report page counts, transient storage, state and raw callback outcomes. Explain immediate-path differences separately. No timing campaign.

## Delivery

Return raw files to `Platformator-Sync/from_gemini/p4b-4b-rev2/`. Check and apply the complete replacement `prototype.patch` then `verification.patch` on a clean pinned tree with `git apply --check` before each. Include revision, commands, toolchain, findings, limitations and verdict in `report.md`. Return useful reproducers even if blocked. Preserve earlier submissions. No commits, pushes, binaries or build trees.
