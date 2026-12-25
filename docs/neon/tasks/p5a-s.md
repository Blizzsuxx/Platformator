# Split ordinary and structural geometry scratch

```yaml
task_id: p5a-s
branch: branch-for-testing-new-approach
base_commit: fcfabb3bc59f7cc33a39b59a6740a5b9aa5ba65f
skills: [platformator-handoff, perf-prototype-protocol, mutation-test-pass]
deliverables: [report.md, implementation.patch, tests.patch]
```

Read the [project notes](../context/project.md), [current research](../context/current-research.md), [profile](../../physics/README.md#post-p4b-4e-profile) and [design](../../physics/implementation.md#p5a-s--geometry-scratch-split) at the published brief revision. Save the instructions outside your disposable clone before switching to the pinned base. Start from that commit alone. The local P5b-1 trial is independent.

## Question

Can ordinary movers avoid touching fat bounds and projected ranges in scratch while preserving the visibility and validation guarantees of a batch? Preparation plus publication took 35.45% of ordinary lane time and 21.50% of ordinary cluster time on the local diagnostic build. Those percentages cover all geometry work. Cloud evidence should establish correctness and generated access patterns. Leave timing to the local comparison.

## Prototype

Implement the first candidate in the design. Restrict production changes to `engine/include/platformator/collider.h`, `engine/src/physics/collider.cpp` and `engine/src/physics/broadphase/grid.{h,cpp}`. Keep existing shape math, flag timing, chunking, diagnostics, publication order and structural work records. Preserve direct sync, staged validation and the all-chunks preparation barrier before any publication. No new public API, translation shortcut, pool changes or pair-queue edits.

Use two private records, targeting 60 ordinary bytes and 32 structural bytes. Measure actual sizes and alignment. Use local storage for direct sync and parallel indexed vectors for grid scratch. Grow before dispatch and clear both on reset. Preserve normal vector initialization. Handle each case in the design table, including pending sync within valid bounds. A filter edit alone must use the current range. For combined edits test registration before publication and the sync flag after publication. Avoid reading an unwritten or stale structural slot. Report whether optimized ordinary code actually loads or stores structural data after capacity stabilizes.

## Verification

1. Extend the existing [grid regression](../../../engine/tests/grid_pairs_test.cpp) using the [serial sequence](../../physics/implementation.md#p5a-r-regression) and the 576-row design with alternating boxes and circles. Exercise one and six workers, report effective workers and show that the second run enters the parallel path. Check every range, unchanged envelopes on the small edit, exact witnesses, the dynamic oracle and trigger-inclusive rays across chunk boundaries. Use the normal engine path.
2. Run the tests on the unmodified base and the candidate. Include the Debug grid, raycast recovery, physics geometry and scene I/O contracts. Check Release compilation with phase timers both off and on. Report unavailable checks explicitly.
3. On separate disposable variants inject an unconditional scratch range read, use of the old range for every filter edit and a decision based on the pre-publication sync flag. Report the failing assertion and edit for each. If a fault survives, explain the gap and improve the test where reachable. Discard mutations and rerun the clean candidate.

## Delivery

Return raw files via `platformator-handoff` to `Platformator-Sync/from_gemini/p5a-s/`. Include the tested base, compiler, commands, diff summary, record layouts, optimized access evidence, tests, negative controls, limitations and recommendation in `report.md`. Keep implementation and tests separate. Check both patches with `git apply --check --whitespace=error` and apply in order on a fresh copy of the base. Confirm the result matches what you tested. Include no binaries, build trees or captures. No commits or pushes.
