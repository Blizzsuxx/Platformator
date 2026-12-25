# Explicit grouped construction using ordinary heap ownership

```yaml
task_id: p4b-4b
branch: branch-for-testing-new-approach
base_commit: 9f2d677e96fa93e3b5112756e0a8b8baccb163b0
skills: [platformator-handoff, perf-prototype-protocol, review-swarm]
deliverables: [report.md, prototype.patch, verification.patch]
```

## Goal and experiment

Can an explicit bulk construction boundary give procedural or template-driven creation the locality of the grouped scene loader? Build an executable alternative using ordinary independent allocations and normal destruction. Keep persistent pools and replacement allocators out of this experiment. The user permits substantial API changes. Provide a realistic caller example and name any changes in observability.

1. Trace the existing immediate createGameObject/addComponent path, scene staging and registerGameObjectSubtree for template clones. Establish precisely when identities, scripts, queries, contacts and mutations become visible. Identify a caller that actually knows the population ahead of time.
2. Prototype a minimal explicit bulk creation API or internal builder with one real caller. Use a batch of mixed physics entities with components assigned by serialized or caller order even when physical allocations are grouped. Prefer sharing the ownership and preparation logic with G where useful. Preserve existing immediate semantics for legacy calls. If a batch introduces new visibility rules, specify and test them. No global batching flag, grid or solver changes, runtime-wide allocator changes, or optimization inside the measured simulation loop.
3. Isolate allocation grouping from deferring registration. Compare (A) existing one-at-a-time creation, (B) the same bulk boundary with interleaved allocations, and (C) that boundary with grouped allocations. Keep B and C registration, reserve, validation, entity graph and callbacks identical. If no deferral is necessary, justify dropping B. Test partial failure before publication, rollback, callbacks that deactivate the opposite pair, a second batch, removing and replacing a subset, and destruction. Compare stable identities and registration where histories agree. Explain any unavoidable differences from A. Include a sanitizer check if feasible.
4. Report actual per-type and union whole-object 4 KiB page counts, strides, temporary pointer storage and retained capacity for a mixed box/circle population, including after churn. Identify when grouping stops helping and what the API cannot cover. Assess whether repeated template instantiation can reuse the same boundary. Include one reason to reject your design.

## Reproducing the issued experiment

The original task used `24e6751d` with `loader-g.patch` and `contracts.patch`. Astra verified that the six affected engine files match the Git base above byte for byte. Use that commit directly to reproduce the experiment. Both patches are already included.

G groups allocations on scene load only. The revised tests include Astra's neutral filename fix. On local hardware G reduced median block mean step times by 16.65% in serialized clusters, 10.79% in lanes and 9.46% in loaded many pyramids. These are fresh loads. The second consecutive load replacement cost 4.63 ms more in one control. No claims for other creation paths. See docs/physics/README.md P4b-1 and P4b-2f for earlier pitfalls.

## Verification and delivery

Run the two scene contract tests on the Git base and again after the prototype. Select relevant runtime, template, collision or mutation tests. Use modest builds for the cloud host. No cloud timing conclusions or performance campaigns. Report commands, exact revision, dependencies, toolchain, what ran, what failed and the smallest discriminating local test. Include a Go, Revise or Pivot verdict backed by code references. Clearly separate measured placement from possible mechanisms.

Verify the implementation and verification patches in order on a clean copy of the Git base. Return raw files to from_gemini/p4b-4b/. Keep implementation and verification separate. If blocked, return the useful reproducer and findings and state any missing deliverable. No commits, pushes, binaries or build trees.
