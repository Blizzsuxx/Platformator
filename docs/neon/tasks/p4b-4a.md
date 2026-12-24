# Stable storage for individually created physics objects

```yaml
task_id: p4b-4a
branch: branch-for-testing-new-approach
base_commit: 24e6751d63644950f19dd05f235b55d35d93c7ab
prerequisite_patches:
  - from_astra/p4b-4a/loader-g.patch
  - from_astra/p4b-4a/contracts.patch
skills: [platformator-handoff, perf-prototype-protocol, review-swarm]
deliverables: [report.md, prototype.patch, verification.patch]
```

## Goal and experiment

Can type-specific storage preserve locality during ordinary one-at-a-time creation and churn without breaking ownership? Build an executable vertical slice in your disposable clone. Prefer the smallest design that covers GameObject, Rigidbody, BoxCollider and CircleCollider. Explore API changes freely. There is no requirement to retain raw component attachment, ABI, public construction routes or compatibility wrappers. Preserve the user-visible lifecycle and give a migration example for any API change.

1. Map owners and release sites for typed and raw attachment, duplicate replacement, queued removal, template cloning, scene staging, failed publication and teardown. Inspect GameObject::attachComponent, finishAttachment, GameManager::prepareComponentAttachment and the actual delete sites. Account for external subclasses. Explain which paths your prototype covers and which need a different owner. Make the lifetime of storage explicit.
2. Prototype stable type-specific blocks on the real procedural path. Keep normal per-object creation order and immediate visibility. Do not change solver, grid sizing, scheduling, registration order, retirement semantics or the system allocator. A past Rigidbody-only grouping trial was insufficient. Avoid class-specific delete that guesses provenance by size or assumes external global new cannot reach it. Protect storage from reuse while queued callbacks can still read retired objects. Keep scene and template behavior intact. If a full route is unsafe, provide the smallest compiling experiment that exposes why.
3. Compare the prerequisite baseline with the prototype on equal mixed box/circle creation, one-at-a-time replacement, partial churn and teardown. Cross multiple block boundaries. Verify surviving pointers and full handle generations, stale handles, dispatch order, mutating outcomes, cleanup after failed attachment and no leaks or double deletion. Use existing tests plus a compact probe. Run targeted sanitizer checks when feasible and state instrumentation coverage.
4. Report actual sizeof, alignment, per-type whole-object and union 4 KiB page counts, capacity slack, retained empty blocks, stride frequencies and any extra per-object metadata before and after churn. Keep this diagnostic separate from any proposed local timer. Include one counterexample or failure case that would lead you to reject the design.

## Starting point

Use an independent Gemini Website chat and disposable clone. Read the [project notes](../context/project.md) and [current research](../context/current-research.md) at the brief revision before checking out the code base. The two prerequisite paths above are relative to Platformator-Sync on Drive for this already issued task. Do not consult another prototype's conclusions. Use the exact commit even if the branch has moved. Apply the two raw prerequisites in order with git apply --check before each. The checkout alone lacks these changes. If files are missing or differ, identify the mismatch before making claims about G.

- loader-g.patch SHA-256 f2f548c6fe37dc5b4204a6f34d902cb59052f2ca8a11f76a3cc5826e0dba415d
- contracts.patch SHA-256 82c1343ca1f773950492b00189586ecb00df2fd19491247fcb9a3a498508af89

The prerequisites form the reference for this task. G groups allocations on scene load only. The revised tests include Astra's neutral filename fix. On local hardware G reduced median block mean step times by 16.65% in serialized clusters, 10.79% in lanes and 9.46% in loaded many pyramids. These are fresh loads. The second consecutive load replacement cost 4.63 ms more in one control. No claims for other creation paths. See docs/physics/README.md P4b-1 and P4b-2f for earlier pitfalls.

## Verification and delivery

Run the two scene contract tests with prerequisites and again after the prototype. Select relevant runtime, template, collision or mutation tests. Use modest builds for the cloud host. No cloud timing conclusions or performance campaigns. Report commands, exact revision, dependencies, toolchain, what ran, what failed and the smallest discriminating local test. Include a Go, Revise or Pivot verdict backed by code references. Clearly separate measured placement from possible mechanisms.

Use the prerequisite tree as the diff base, for example stage only those prerequisites in the disposable clone and use git diff against that index, including new files via git add -N. Exclude prerequisite changes from your outputs. Verify patch application in order on a clean copy of the prerequisite tree. Return raw files to from_gemini/p4b-4a/. Keep implementation and verification separate. If blocked, return the useful reproducer and findings and state any missing deliverable. No commits, pushes, binaries or build trees.
