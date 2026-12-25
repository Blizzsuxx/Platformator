# Current research

Both first [ownership prototypes](../../physics/README.md#p4b-4-results) were reviewed against `9f2d677e`. Neither is ready for local timing. The next independent briefs are [isolated procedural pools](../tasks/p4b-4a-rev2.md) and [safe batch construction](../tasks/p4b-4b-rev2.md). Check [current assignments](../../physics/implementation.md#current-assignment) and the user's launch message before starting work.

## Scene loading

A is the original loader. C is the earlier grouped prototype. G is the simplified P4b-3g loader with scoped owning vectors for GameObject, Rigidbody, BoxCollider and CircleCollider. It preserves the original reserve and consumes allocations in traversal order. Only scene loading uses grouping. Commit `9f2d677e` includes G and the corrected tests.

Local A/G complete-step comparisons after one fresh load, default allocator, six workers. Percentages are median block changes. Each row excludes scene loading.

| Experiment | Scene | Mean | p95 |
|---|---|---:|---:|
| P4b-3h | Many pyramids, 22,000 dynamic bodies and 20 floors | −9.46% | −9.22% |
| P4b-3j | Clusters, 16,384 bodies | −16.65% | −10.56% |
| P4b-3j | Lanes, 16,384 bodies | −10.79% | −7.50% |

Recorded state checks passed. The precise hardware cause remains open. P4b-3l accepted G locally. The six integrated files match the prerequisites and all 37 local Debug tests passed. P4b-3k on 16,384 clustered bodies found −6.10 ms on the initial load, −1.53 ms on the first replacement (split 4/8) and +4.63 ms on the second replacement. The three-call total was essentially flat at the block median. Cumulative peak RSS increased by 172–680 KiB. Post-reload simulation speed remains unmeasured.

The revised P4b-3i tests caught all four original mutations. Astra fixed one further diagnostic false positive by using a neutral filename.

## Procedural creation

Typed storage put nearly all fresh objects of each type in consecutive slots. The prototype also enlarged shared broad-phase structures and retained six empty blocks per type in a one-survivor probe. Isolate storage and quantify churn before timing.

Batch grouping reduced Rigidbody page counts relative to deferred interleaved creation but increased union pages in the local probe. A batch could publish a child of another discardable batch. An invalid collider remained visible after commit threw. Address these correctness failures before considering a local comparison.

## Next design question

P4b-4 concerns ownership and locality across procedural creation, template instantiation and repeated replacement. The user welcomes substantial redesign. Compare alternatives on lifetime safety, API clarity, observable ordering, steady-state cost, churn and memory. No architecture is preselected. Await an explicit brief before starting a prototype.
