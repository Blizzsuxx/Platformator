# Verify typed storage ownership and reuse

```yaml
task_id: p4b-4e-storage-audit
branch: branch-for-testing-new-approach
base_commit: 9f2d677e96fa93e3b5112756e0a8b8baccb163b0
skills: [platformator-handoff, review-swarm, mutation-test-pass]
deliverables: [report.md, probe.cpp]
```

At the published brief revision read the [project notes](../context/project.md) and [current research](../context/current-research.md). Save the [implementation patch](../inputs/p4b-4e.patch) outside the clone before switching to the pinned code base. Verify SHA-256 `9a0f97318254915cee7c4b1f967964bc841f163ece905af24edc74db91fcb14b`, then `git apply --check` and apply once. No other patches are required. Work in an independent disposable clone. Local tests and timing artifacts are unavailable.

## Assignment

Focus on the allocator and attachment path. Treat the implementation as a candidate under review. Do not redesign teardown or change the pool policy.

1. Trace construction through the private typed helpers, `ProceduralStorage::Pool<T>::Entry`, existing ChunkedSlotPool, ownership transfer, per-origin destruction and final pool release. Check C++20 union lifetime and alignment, pointer conversion and exact destructor dispatch. Distinguish a demonstrable failure from a portability concern. Check compile coverage for all supported exact constructors and an external subtype.
2. Build a compact executable probe for mixed staged, raw, subclass and runtime allocations. Exercise failed construction, live replacement, an error after ownership transfer, retirement during callbacks, stale handle generations and reuse. Directly verify block release after the final survivor with disposable instrumentation if needed. Pointer adjacency between independently allocated blocks is unreliable. Explain how a minimal permanent test could verify release without new public hooks.
3. Check that grid users and their release layouts stay unchanged. Report any unnecessary dispatch or duplicated lifetime control only where removing it preserves the tested semantics. Prioritize correctness. Leave the timed build to the local host.

## Evidence and delivery

Use a targeted build and sanitizers where feasible. Compare to stock where relevant. No cloud timing, commits or pushes. Return raw files to `Platformator-Sync/from_gemini/p4b-4e-storage-audit/`. Include the probe or an equivalent small test patch, revision, commands, toolchain, measured outcomes, limitations, ranked findings with code references and a Go, Revise or Pivot verdict. If a blocker warrants a fix, verify a separate minimal patch against the candidate and state its order. Preserve the original input.
