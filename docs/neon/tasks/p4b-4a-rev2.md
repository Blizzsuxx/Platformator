# Isolate typed procedural storage

```yaml
task_id: p4b-4a-rev2
branch: branch-for-testing-new-approach
base_commit: 9f2d677e96fa93e3b5112756e0a8b8baccb163b0
skills: [platformator-handoff, perf-prototype-protocol, mutation-test-pass]
deliverables: [report.md, prototype.patch, verification.patch]
```

Read the [project notes](../context/project.md), [original experiment](p4b-4a.md) and [local findings](../../physics/README.md#p4b-4-results) at the brief revision. Save the instructions before switching to the code base. That Git commit already contains loader G and the corrected contracts. Work in a disposable clone. You may reuse your own prototype in the clone. All deliverables must work directly from the pinned Git base.

## Decision

Can we test stable typed storage for individual creation without also changing the grid? Fresh forward strides were promising. The first patch increased release AABB and Grid sizes by 8 and 16 bytes on the local compiler. Its shared SlotPool also changed bookkeeping for cell, pair and binding storage.

## Prototype

- Keep shared `src/core/slotpool.h`, broad phase, solver, registry order and scheduling unchanged. Isolate storage for procedural GameObject and the exact Rigidbody, BoxCollider and CircleCollider types. Use the simplest safe ownership mechanism. Keep heap provenance for raw attachment, subclasses and scene/template ownership. Retain the immediate path and stable live pointers.
- Provide an experiment-only way to select heap or pool for the same caller before creation. Prefer one binary with identical manager and object layouts in both modes. Keep the selection out of the simulation loop and public SDK. Keep diagnostics in the verification patch. Explain unavoidable overhead relative to the original heap path.
- Audit teardown against `gamemanagermutations.cpp`. Preserve invalidation of all relevant handles before invoking destructors where the baseline does so. Check replacement, queued retirement and callback reentry. Avoid speculative allocator complexity. Quantify the one-survivor retention cost before adding any reclamation policy.

## Verification

Run the two scene contracts and a focused mixed creation and churn probe. Compare baseline, heap control and typed storage on identical histories. Check generations, order, surviving pointers, mutation during callbacks, failed attachment, destruction and reuse. Include a destructor observation or a targeted mutation that would detect premature reclamation or changed invalidation. Use sanitizers if feasible.

Record release sizes of AABB, GridCell, Grid, GameManager and pooled types. Report whole-object 4 KiB page counts per type and union, forward and reverse strides, retained blocks and bytes after churn, one survivor and teardown. Include the smallest local timing proposal and identify any remaining confounder. No timing campaign. If ownership or isolation fails, report the failing case before recommending timing.

## Delivery

Return raw files to `Platformator-Sync/from_gemini/p4b-4a-rev2/`. Supply complete replacement patches. Check and apply `prototype.patch` then `verification.patch` on a clean pinned tree with `git apply --check` before each. Include revision, toolchain, exact commands, results, limitations and verdict in `report.md`. Preserve previous submissions. No commits, pushes, binaries or build trees.
