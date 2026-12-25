# Challenge the runtime retirement boundary

```yaml
task_id: p4b-4e-retirement-audit
branch: branch-for-testing-new-approach
base_commit: 9f2d677e96fa93e3b5112756e0a8b8baccb163b0
skills: [platformator-handoff, review-swarm, mutation-test-pass]
deliverables: [report.md, probe.cpp]
```

At the published brief revision read the [project notes](../context/project.md) and [current research](../context/current-research.md). Save the [implementation patch](../inputs/p4b-4e.patch) outside the clone before switching to the pinned code base. Verify SHA-256 `9a0f97318254915cee7c4b1f967964bc841f163ece905af24edc74db91fcb14b`, then `git apply --check` and apply once. No other patches are required. Work in an independent disposable clone. Local tests and timing artifacts are unavailable.

## Assignment

Focus on observable component and behavior lifetime, independently of the storage implementation. Do not change allocation policy.

1. Trace callbacks, registry invalidation, detach, C++ destruction and phase restoration for whole objects, script removal and replacement, same-step removal plus owner destruction, scene replacement, shutdown, failed staging and templates. Identify which runtime and owner mutations are permitted at each point.
2. Build focused executable checks. Observe externally whether a destructor can mutate live queues or resurrect objects, including a component destructor with no retiring script. Test rejection on a valid unrelated live target and normal operation afterward. Catch expected exceptions inside destructors. Exercise script behavior lookups during destruction, checking both active and pending lists. Avoid dereferencing a saved pointer after its lifetime ends.
3. Investigate any remaining risks in hierarchy traversal or staged mutation under actual public call paths. Distinguish pre-existing problems, changes introduced by this patch and unsupported usage. Recommend the smallest actionable fix or an explicit scope boundary. Do not extend the runtime guard indiscriminately to normal setup or legitimate callbacks.

## Evidence and delivery

Use a targeted build and sanitizers where feasible. Compare to stock where relevant. No cloud timing, commits or pushes. Return raw files to `Platformator-Sync/from_gemini/p4b-4e-retirement-audit/`. Include the probe or an equivalent small test patch, revision, commands, toolchain, measured outcomes, limitations, ranked findings with code references and a Go, Revise or Pivot verdict. If a blocker warrants a fix, verify a separate minimal patch against the candidate and state its order. Preserve the original input.
