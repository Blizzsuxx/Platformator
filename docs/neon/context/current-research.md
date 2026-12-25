# Current research

[Revision 2 review](../../physics/README.md#p4b-4-revision-2) cleared typed storage for a local timing experiment only. The next independent briefs cover [pool retention](../tasks/p4b-4a-retention.md) and [idle-only batch setup](../tasks/p4b-4b-rev3.md). Neither design has entered production. Check [current assignments](../../physics/implementation.md#current-assignment) and the user's launch message before starting work.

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

Revision 2 preserved release grid layout and passed eight local tests. GameManager grows 200 bytes in both experimental modes. One surviving box kept six empty blocks per type. The local comparison isolates heap and typed allocation within the candidate binary.

The descriptor builder fixed the original ownership and invalid-box failures. In Simulation an incoming batch can still change the grid size and invalidate earlier pending colliders. The container caller runs during idle setup. Keep the alternate design focused on that boundary.

## Next design question

P4b-4 concerns ownership and locality across procedural creation, template instantiation and repeated replacement. The user welcomes substantial redesign. Compare alternatives on lifetime safety, API clarity, observable ordering, steady-state cost, churn and memory. No architecture is preselected. Await an explicit brief before starting a prototype.
