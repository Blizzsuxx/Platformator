# Explicit grouped construction using ordinary heap ownership

```yaml
task_id: p4b-4b
branch: branch-for-testing-new-approach
base_commit: 24e6751d63644950f19dd05f235b55d35d93c7ab
prerequisite_patches:
  - from_astra/p4b-4b/loader-g.patch
  - from_astra/p4b-4b/contracts.patch
skills: [platformator-handoff, perf-prototype-protocol, review-swarm]
deliverables: [report.md, prototype.patch, verification.patch]
```

## Goal and experiment

Can an explicit bulk construction boundary give procedural or template-driven creation the locality of the grouped scene loader? Build an executable alternative using ordinary independent allocations and normal destruction. Keep persistent pools and replacement allocators out of this experiment. The user permits substantial API changes. Provide a realistic caller example and name any changes in observability.

1. Trace the existing immediate createGameObject/addComponent path, scene staging and registerGameObjectSubtree for template clones. Establish precisely when identities, scripts, queries, contacts and mutations become visible. Identify a caller that actually knows the population ahead of time.
2. Prototype a minimal explicit bulk creation API or internal builder with one real caller. Use a batch of mixed physics entities with components assigned by serialized or caller order even when physical allocations are grouped. Prefer sharing the ownership and preparation logic with G where useful. Preserve existing immediate semantics for legacy calls. If a batch introduces new visibility rules, specify and test them. No global batching flag, grid or solver changes, runtime-wide allocator changes, or optimization inside the measured simulation loop.
3. Isolate allocation grouping from deferring registration. Compare (A) existing one-at-a-time creation, (B) the same bulk boundary with interleaved allocations, and (C) that boundary with grouped allocations. Keep B and C registration, reserve, validation, entity graph and callbacks identical. If no deferral is necessary, justify dropping B. Test partial failure before publication, rollback, callbacks that deactivate the opposite pair, a second batch, removing and replacing a subset, and destruction. Compare stable identities and registration where histories agree. Explain any unavoidable differences from A. Include a sanitizer check if feasible.
4. Report actual per-type and union whole-object 4 KiB page counts, strides, temporary pointer storage and retained capacity for a mixed box/circle population, including after churn. Identify when grouping stops helping and what the API cannot cover. Assess whether repeated template instantiation can reuse the same boundary. Include one reason to reject your design.

## Starting point

Use an independent Gemini Website chat and disposable clone. Read the [project notes](../context/project.md) and [current research](../context/current-research.md) at the brief revision before checking out the code base. The two prerequisite paths above are relative to Platformator-Sync on Drive for this already issued task. Do not consult another prototype's conclusions. Use the exact commit even if the branch has moved. Apply the two raw prerequisites in order with git apply --check before each. The checkout alone lacks these changes. If files are missing or differ, identify the mismatch before making claims about G.

- loader-g.patch SHA-256 f2f548c6fe37dc5b4204a6f34d902cb59052f2ca8a11f76a3cc5826e0dba415d
- contracts.patch SHA-256 82c1343ca1f773950492b00189586ecb00df2fd19491247fcb9a3a498508af89

The prerequisites form the reference for this task. G groups allocations on scene load only. The revised tests include Astra's neutral filename fix. On local hardware G reduced median block mean step times by 16.65% in serialized clusters, 10.79% in lanes and 9.46% in loaded many pyramids. These are fresh loads. The second consecutive load replacement cost 4.63 ms more in one control. No claims for other creation paths. See docs/physics/README.md P4b-1 and P4b-2f for earlier pitfalls.

## Verification and delivery

Run the two scene contract tests with prerequisites and again after the prototype. Select relevant runtime, template, collision or mutation tests. Use modest builds for the cloud host. No cloud timing conclusions or performance campaigns. Report commands, exact revision, dependencies, toolchain, what ran, what failed and the smallest discriminating local test. Include a Go, Revise or Pivot verdict backed by code references. Clearly separate measured placement from possible mechanisms.

Use the prerequisite tree as the diff base, for example stage only those prerequisites in the disposable clone and use git diff against that index, including new files via git add -N. Exclude prerequisite changes from your outputs. Verify patch application in order on a clean copy of the prerequisite tree. Return raw files to from_gemini/p4b-4b/. Keep implementation and verification separate. If blocked, return the useful reproducer and findings and state any missing deliverable. No commits, pushes, binaries or build trees.
