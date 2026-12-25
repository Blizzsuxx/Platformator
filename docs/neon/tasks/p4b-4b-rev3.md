# Simplify grouped construction for idle setup

```yaml
task_id: p4b-4b-rev3
branch: branch-for-testing-new-approach
base_commit: 9f2d677e96fa93e3b5112756e0a8b8baccb163b0
skills: [platformator-handoff, cleanup-pass, mutation-test-pass]
deliverables: [report.md, prototype.patch, verification.patch]
```

Read [project notes](../context/project.md), the [prior brief](p4b-4b-rev2.md) and the [local reproduction](../../physics/README.md#p4b-4-revision-2) before checking out the pinned base in a disposable clone. You may reuse your previous prototype in your clone. Return standalone patches against the Git base.

## Decision

Can the known-population caller use a much smaller internal setup path? The benchmark runner constructs its container before simulation. Drop batch publication during Simulation. Keep normal individual creation and grid rules intact. Do not add a general transaction or predict later frame mutations.

## Counterexample

In an initially unsized physics-only runtime, use GameManager::simulateFrame with a callback that creates 20 immediate 1 × 1 boxes. Put the first at (1e11f, 0) and the rest at (5i, 0). Commit 12 nearby 1 × 1 box descriptors at (5i, 20) and make no other mutations. Revision 2 returns all 12 new objects. The frame then throws because the previous pending outlier was valid at width 200 and fails at width 13. Adding 11 succeeded. The submitted test put the outlier in the incoming batch.

## Scope and verification

- Restrict the internal builder to a supported main-thread idle boundary. Reject unsupported phases before effects. Demonstrate that the counterexample rejects publication, the 20 earlier objects survive, and the next frame succeeds. Check 31 and 32 total with the prior path if available. No special-case guard for the threshold.
- Remove deferred sizing and queue prediction where possible. Inspect idle pending work and the actual initialization path. Preserve pre-publication validation on sized and unsized grids, the original invalid box regression and no escaped staged pointers. Keep allocation grouping independent of registration order. Share the descriptor configuration loop between interleaved and grouped modes. Prefer a smaller existing mechanism if it achieves these properties. Document remaining post-publication failures.
- Exercise the real container caller in a headless test. Verify mixed object state and registration, active contacts, event order and callback mutation across the two deferred allocation orders. Verify scene contracts, invalid projection after a valid prefix, subsequent successful creation, teardown and a targeted disposable fault. Keep ordinary immediate creation and unrelated scenarios unchanged. No timing campaign.

If the complexity remains disproportionate for one internal caller, recommend stopping with evidence. Report actual revision, commands, toolchain, changed surface, results and limitations. Send raw files to `Platformator-Sync/from_gemini/p4b-4b-rev3/`. Verify `prototype.patch` then `verification.patch` in order with `git apply --check` before applying each on a clean pinned tree. Preserve prior submissions. No commits or pushes.
