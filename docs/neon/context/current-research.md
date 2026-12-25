# Current research

[P4b-4e](../../physics/README.md#p4b-4e-review) combines typed ownership and destructor visibility changes in a candidate patch. The [storage audit](../tasks/p4b-4e-storage-audit.md) and [retirement audit](../tasks/p4b-4e-retirement-audit.md) use the same [Git input](../inputs/p4b-4e.patch) on clean `9f2d677e`. Save it before switching revisions. The local verification patch and previous builds are unavailable in cloud clones. Follow your own brief and the user's launch message.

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

At 65,536 bodies the typed mode reduced median block mean step times by 32.36% for clusters and 8.37% for lanes versus heap mode in the same prototype. In a separate paired comparison against stock the same candidate improved clusters by 31.15%, lanes by 9.12%, churn by 12.22% and many pyramids by 17.58%. The contact-heavy result varied from 11.00% to 25.52% across four blocks. Recheck any revised design on local hardware. Keep the release-when-empty policy for now. One survivor can pin a large allocation. Empty-block reclamation helps only if whole blocks are empty.

The new candidate detaches all slots before C++ component destruction on whole-object retirement. The earlier onDestroy callback still sees its script. The runtime blocks structural mutation through reclamation. These choices are under review. The idle-only batch prototype passed the previous grid regression. Park it because it adds a second construction path for a single benchmark caller.

## Next design question

P4b-4 concerns ownership and locality across procedural creation, template instantiation and repeated replacement. The user welcomes substantial redesign. Compare alternatives on lifetime safety, API clarity, observable ordering, steady-state cost, churn and memory. No architecture is preselected. Await an explicit brief before starting a prototype.
