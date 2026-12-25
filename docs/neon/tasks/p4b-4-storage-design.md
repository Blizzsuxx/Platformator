# Simplify ownership of procedural storage

```yaml
task_id: p4b-4-storage-design
branch: branch-for-testing-new-approach
base_commit: 9f2d677e96fa93e3b5112756e0a8b8baccb163b0
skills: [platformator-handoff, cleanup-pass, review-swarm]
deliverables: [report.md, prototype.patch, verification.patch]
```

Read [project context](../context/project.md), [the original constraints](p4b-4a-rev2.md) and [the review](../../physics/README.md#p4b-4c-results) before switching to the code base. Use a disposable clone. This is an independent implementation candidate for review. Local stock controls are pending.

## Question

Can we keep stable typed storage while reducing the number of places that understand allocation, attachment and destruction? Map each owner and deletion site first. You may use your prior clone as a reference. Submit a standalone implementation against the pinned Git engine. No previous patches are required.

## Scope

- Preserve the measured allocation pattern. One runtime pool each for ordinary live procedural GameObject and exact Rigidbody, BoxCollider and CircleCollider. Initial block capacity 32, double up to 256, global LIFO reuse ahead of bump slots, no slot prefix, retain blocks until the type is empty after retirement. No trimming or compaction. Keep scene G, template staging, external subclasses and raw components heap-owned. Keep grid and solver unchanged.
- Remove experiment selectors and diagnostics from the candidate. Reduce duplicate dispatch, manual cleanup and SDK exposure where practical. Compare a narrow typed factory with the current attachment contract. Preserve constructor arguments, rollback before transfer and exactly one owner after transfer, including when idle reconciliation throws. Do not infer allocator origin from type or address alone.
- Preserve registry invalidation and the onDestroy phase. Clear a slot before destroying its pointee. Account for heap and pooled objects, mixed ownership and staged failure. Keep pointers stable until retirement callbacks end. Do not add compatibility layers solely for ABI. Identify any breaking changes and explain why they help.
- State where the simplification changes code layout, observable behavior or measured allocation order. If the design adds complexity, explain why keeping revision 2 or a smaller slice is preferable.

## Verification and delivery

Check release sizes and a mixed probe crossing multiple blocks, pointer and handle stability, replacement, failed construction, callbacks, external subclasses, template/scene ownership, teardown and release after the last survivor. Run relevant existing contracts and sanitizer checks where feasible. No timing campaign. Keep checks focused. Verify full replacement patches in order with `git apply --check` on clean pinned source. Return raw files to `Platformator-Sync/from_gemini/p4b-4-storage-design/` with commands, revision, toolchain, findings and limitations. No commits, pushes or build artifacts.
