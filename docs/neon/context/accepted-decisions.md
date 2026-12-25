# Accepted decisions

See the [physics roadmap](../../physics/README.md#roadmap) for the roadmap, measurements and scope of each decision.

- C1a is the baseline for the scene loader trials. Retain the accepted GameObject field ordering and direct collider shape dispatch. The branch also retains the small-cell grid path and grid regression coverage.
- Keep stored box corners. A contact-heavy control exposed the cost of recomputing endpoints repeatedly.
- Keep the default allocator. Alternative allocator results varied across workloads, including churn. Changing the whole allocator and changing object allocation order are separate experiments.
- Preserve registration and observable event behavior while exploring allocation order. Stable handles and correct lifetimes matter when components are retired during callbacks.
- Use independent dynamic grid checks and representative controls alongside timing. Include contacts and churn where the proposal affects them.

P4b-3l accepted the simplified grouped loader G after local integration. Commit `9f2d677e` includes G and the corrected regression tests. Refer to [current research](current-research.md) for the review status. No ECS migration or production pool has been chosen.
