# Design audit for Structure-of-Arrays (SoA) broad-phase and dense proxies

```yaml
task_id: p6-broadphase-soa
branch: branch-for-testing-new-approach
base_commit: 3ee3b126c5ccd6cbdf7485172d35ad71d87a9ef5
skills: [platformator-handoff, review-swarm, get-more-perspectives]
deliverables: [report.md]
```

Read the [project notes](../context/project.md), [current research](../context/current-research.md), [profile](../../physics/README.md#post-p4b-4e-profile) and [P6/P7 roadmap boundaries](../../physics/implementation.md#larger-experiments) at the latest revision on `branch-for-testing-new-approach`. Save these instructions outside the disposable clone before switching to `base_commit`. Note that P5a-S (geometry scratch split) is being integrated on top of `3ee3b126`; account for its split 60 B / 32 B scratch layout. Read-only architectural design task; no patches or cloud timing.

## Goal

After P4b-4e (pooled procedural storage), P5b-1 (empty-candidate queue shortcut) and P5a-S (geometry scratch split), 65,536-body broad-phase scenes remain bound by pointer-chasing across AoS objects (`GameObject` 256 B, `Rigidbody` 136 B, `BoxCollider` 272 B, `CircleCollider` 224 B, `ColliderPair` 160 B, per-collider heap `std::vector<ColliderPair*> adjacentPairs`, and `GridCell` storing raw `Collider*`).

Explore **Structure-of-Arrays (SoA)** and **dense proxy** designs across the broad-phase pipeline to identify the biggest potential broad-phase wins (including SIMD opportunities) before prototyping.

## Design Axes to Analyze

Audit the real code on `3ee3b126` (`engine/include/platformator/{collider,boxcollider,circlecollider,gameobject}.h`, `engine/src/physics/{collider,boxcollider,circlecollider}.cpp`, `engine/src/physics/broadphase/{grid,gridcell,aabb,gridmaps,segmentedintervallist}.{h,cpp}`, `engine/src/physics/colliderpair.h`) and evaluate four concrete SoA layers:

1. **Layer 1 — Dense Broad-Phase Proxy SoA (`uint32_t proxyId`)**
   - Store dense parallel arrays owned by `Grid` (indexed by a dense `uint32_t proxyId` repaired on swap-remove, alongside a `Collider*` back-pointer):
     - Tight bounds: `tightMinX[], tightMaxX[], tightMinY[], tightMaxY[]`
     - Fat bounds: `fatMinX[], fatMaxX[], fatMinY[], fatMaxY[]`
     - Filters & flags: `collisionGroup[], collisionMask[], flags[], dirty[], gridQueueIndex[]`
     - Optional shape/transform mirror: `width/height/radius`, `worldPos`, `cos/sin` vs. reading `GameObject` directly.
   - Analyze what happens to:
     - `prepareGeometryRange` / `publishGeometryRange` (can ordinary movers run over contiguous SoA arrays without touching 272 B `BoxCollider`s, or does writing `vertices[4]` / `publishedHalfWidth` still touch `BoxCollider`?)
     - `GridCell::flushPendingOperations` for small cells (≤4 members) and dense `AABB` cells (`ColliderBinding` reading `fatMinX..fatMaxY` and `group/mask`)
     - `collectNarrowPhasePairs` (reading `other`'s `tightMinX..tightMaxY`, `dirty`, `gridQueueIndex` without chasing `other`'s 272 B `Collider*`)
     - Raycasts (`forEachOverlappingAABB`) and `Collider` public getters (`getTightMinX()`, etc.).
2. **Layer 2 — Inline Small-Cell AoSoA + SIMD Pairwise Tests (`GridCell`, ≤4 members)**
   - In 65,536-body lanes and mixed-width scenes, **100% of occupied cells have ≤4 members** (`40,161–46,049` cells). Currently `GridCell` stores `Collider* smallMembers[4]`, so every small-cell flush chases 2–4 `Collider*` pointers to load fat bounds and filter masks.
   - Analyze storing 4-wide SoA bounds (`float minX[4], maxX[4], minY[4], maxY[4]`) + filter masks (`uint64_t group[4], mask[4]`) inline in `GridCell` (or fetching them via `proxyId`), plus SSE/AVX2 4-wide overlap tests. Quantify `sizeof(GridCell)` growth (`64 B -> ?`) and cache-line impact on `40,161` cells (`2.5 MiB -> ?`) vs. eliminated `Collider*` pointer chases!
3. **Layer 3 — Candidate Pair SoA & Compact Adjacency (P7 + `pair_queue_ns`)**
   - In 65k clusters (`86k–92k` candidates, 0 contacts) and `many_pyramids` (`58k` candidates), `pair_queue_ns` takes **1.21 ms** (clusters) and **0.75 ms** (pyramids).
   - Audit separating the 80 B `Collision` out of the 160 B `ColliderPair` (P7), storing candidate endpoints/indices in SoA or compact 32–48 B records, and replacing per-collider heap-allocated `std::vector<ColliderPair*> adjacentPairs` (65,536 separate heap vectors!) with a small inline buffer or pooled/intrusive/CSR adjacency structure — or even iterating dense candidate-pair SoA arrays directly in parallel (`collectNarrowPhasePairs` visiting each pair **once** instead of twice via both endpoints!).
   - **Check that direct pair-array idea closely!** With 86k candidates in clusters (or 58k in pyramids) where all bodies move, a single parallel pass over a dense SoA array of candidate pairs `(proxyA[], proxyB[], narrowPhaseIdx[], hasCollision[])` visits each pair **once** (no `other->gridQueueIndex < collider->gridQueueIndex` dedup, no `adjacentPairs` heap vectors at all!), while sparse motion (10 movers out of 50k sleeping bodies) still wants adjacency! Compare hybrid threshold vs. pure adjacency!
4. **Layer 4 — Dense `ColliderChangeQueue` / Dirty Bitset**
   - Evaluate whether dense `uint32_t proxyId` enables a flat dirty bitset or direct indexed traversal for `prepareGeometryRange`, `publishGeometryRange`, and `queuePairsForNarrowPhase`, preserving deterministic ordering and `ColliderChangeQueue` immediate/deferred visibility rules.

## Perspectives, Invariants & Recommendation

Use `review-swarm` and `get-more-perspectives` to scrutinize:
- **Authority & synchronization**: Single source of truth for transforms/bounds/filters, failed batch projection rollback (`raycast_test.cpp`), retirement lifetime through last witness removal, raycast tie-breaking order (`fatMinX, handle.slot, ptr`), and deterministic pair/event ordering across 1 and 6 workers.
- **Sparse vs. dense motion**: Ensure we don't optimize 65k all-moving benchmarks at the expense of typical games where 50 bodies move and 10,000 sleep.
- **Cost/benefit ranking**: Rank all 4 layers (and concrete sub-prototypes) by expected local speedup on lanes, clusters, churn and `many_pyramids`, implementation footprint, and risk.

Recommend the **single cleanest, highest-leverage first SoA prototype** (with exact file list, data structures, invariants, and verification/mutation plan) plus the recommended sequence for layers 2–3.

## Delivery

Return `report.md` via `platformator-handoff` to `Platformator-Sync/from_gemini/p6-broadphase-soa/`. Include tested revision, verified struct sizes/offsets on `3ee3b126`, cache-line/bandwidth estimates, ranked options table, and a concrete first-prototype spec. Read-only analysis only — no patches, no cloud timing, no commits or pushes.
