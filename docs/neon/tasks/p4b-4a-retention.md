# Bound storage retained by sparse procedural pools

```yaml
task_id: p4b-4a-retention
branch: branch-for-testing-new-approach
base_commit: 9f2d677e96fa93e3b5112756e0a8b8baccb163b0
skills: [platformator-handoff, perf-prototype-protocol, review-swarm]
deliverables: [report.md, retention.cpp]
```

Read [project notes](../context/project.md) and the [local review](../../physics/README.md#p4b-4-revision-2) before switching to the code base. Use a disposable clone. This is an independent design and executable modelling task. The timing experiment uses the unchanged revision 2 prototype. Leave engine files alone.

## Question

What is the simplest ownership policy worth considering if typed storage helps simulation? A single survivor of 1,024 boxes retained 828,672 bytes across three pools. Distinguish entirely empty blocks from a live slot in every block. Determine which memory can be returned without moving live objects.

## Experiment

Write a standalone C++20 model. Use the Git types or equivalent aligned storage with 256, 136, 272 and 224 byte strides. The reference has one pool per type, blocks of 32, 64, 128 then 256 slots each, a global LIFO free list reused before unused slots, and releases all blocks when that type reaches zero live slots at retirement drain. No per-slot prefix. If available, use your prior clone for comparison. No external patch is needed.

Compare the reference with the smallest plausible reclamation strategy at an existing safe boundary. Include a simpler coarse reset policy if useful. Consider block lookup, removal of free-list entries and costs of repeated empty/refill cycles. Avoid adding allocations or scanning all blocks on every ordinary frame. Preserve full pointer stability and do not make callbacks observe recycled objects.

Exercise a fresh population, a single survivor, one survivor per block, a 75% drop and partial refill, repeated bursts, and full teardown. Report live and reserved bytes, metadata, allocations, reclamation work, reuse order and forward/reverse adjacency. Count operations instead of cloud timings. Check survivor contents, no reuse before retirement, no dangling free-list links and destruction exactly once. Use sanitizers where feasible.

Separately inspect the baseline lifecycle for a viable reclamation point. Explain any observable difference from clearing a component slot before running its destructor. Show a minimal valid observation or explain why the contract excludes it. Rank the options including keeping current retention. Identify a condition that would reverse your recommendation.

## Delivery

Send raw files to `Platformator-Sync/from_gemini/p4b-4a-retention/`. Include revision, commands, toolchain, results and limitations in the report. No commits, pushes, binaries, engine patches or timing campaign.
