# Accepted decisions

See the [physics roadmap](../../physics/README.md#roadmap) for the roadmap, measurements and scope of each decision.

- C1a is the baseline for the scene loader trials. Retain the accepted GameObject field ordering and direct collider shape dispatch. The branch also retains the small-cell grid path and grid regression coverage.
- Keep stored box corners. A contact-heavy control exposed the cost of recomputing endpoints repeatedly.
- Keep the default allocator. Alternative allocator results varied across workloads, including churn. Changing the whole allocator and changing object allocation order are separate experiments.
- Preserve registration and observable event behavior while exploring allocation order. Stable handles and correct lifetimes matter when components are retired during callbacks.
- Use independent dynamic grid checks and representative controls alongside timing. Include contacts and churn where the proposal affects them.
- Keep [P5b-1](../../physics/README.md#p5b-1-results) from `3ee3b126`. When the candidate pool is empty after cell processing, consume every immediate collider serially and preserve the deferred prefix. A contact-free scene can still have candidates.
- Keep [P5a-S](../../physics/README.md#p5a-s-results) from `fe2e7cf7` (60 B ordinary / 32 B structural geometry scratch split) and [P5c-2](../../physics/README.md#p5c-2-results) + [P5b-2](../../physics/README.md#post-p5c-2-diagnostic-profile) from `75a226f3` (parallel isolated-body sleep for `awakeDynamicBodies >= 1024 && timeDelta >= 0.0`, plus pair-queue collect/publish child diagnostics with zero timer-off codegen residue).

P4b-3l accepted the simplified grouped loader G after local integration. Commit `9f2d677e` includes G and the corrected regression tests. Commit `fcfabb3b` adds [typed procedural storage](../../physics/README.md#p4b-4e-audit-review-and-local-integration) for runtime-created GameObjects and live typed attachments of exact Rigidbody, BoxCollider and CircleCollider types. Commit `ac551141` ([P4b-5](../../physics/README.md#p4b-5-review)) extends `ProceduralStorage` to `Template::instantiate()` clones while keeping cached `TemplateResource::objects` prototypes, staged scene-builder objects, raw attachments and external subclasses heap-owned. Gameplay ECS remains a separate question.
