# P6-MG — Read-Only Design Audit: AVX2 SoA for Movement Integration and Geometry Preparation/Publication

```yaml
task_id: p6-move-geom-soa-design
branch: branch-for-testing-new-approach
base_commit: ac551141e3c4c475f9f94f0463752467c4694923
skills: [platformator-handoff, perf-prototype-protocol]
deliverables: [report.md]
```

Read `docs/neon/context/project.md` and `docs/neon/context/current-research.md` at the brief revision before inspecting `base_commit`. **Read-only design audit — no code patches, no compiles required.** No commits or pushes.

## Goal and evidence

In the post-P5c-2 diagnostic profile (`build/physics-reports/P5c2-p5b2-profile/`, 6 workers, 65,536 bodies), **ordinary step throughput is now overwhelmingly dominated by two sequential-scan stages**:

| Workload (65k ordinary steps) | Ordinary step | `move_ns` (`parallel` + `publish`) | `prepare_ns` + `publish_ns` | Combined share of ordinary step |
|---|---:|---:|---:|---:|
| Dynamic lanes | 3.598 ms | 1.589 ms (`1.002 + 0.587`) | 1.403 ms (`0.775 + 0.628`) | **83.2%** (`2.992 ms`) |
| Clusters | 5.079 ms | 1.867 ms (`1.260 + 0.606`) | 1.045 ms (`0.621 + 0.424`) | **57.3%** (`2.912 ms`) |

Meanwhile, our active prototypes (`P6-BP1`, `P5d-MC`, `P5d-RA`, `P5d-SG`) are about to shrink `pair_queue_ns`, `cells_ns`, `reduce_apply_ns`, and `structure_ns` dramatically. Once those land, **`move_ns` + `prepare_ns` + `publish_ns` will represent 70–85% of total runtime** on 65k scenes!

Unlike `CandidatePairSoA` (which does random-indexed pair gathers), **movement integration (`move_parallel_ns`) and geometry preparation (`prepare_ns`) iterate sequentially over dense active arrays** — the exact workload where true **8-wide AVX2 SoA** can crush both memory bandwidth and instruction count.

## Scope and constraints

Read the exact `ac551141` implementations of:
- `engine/src/physics/physicsmanager.cpp` (movement integration & serial publication `move_parallel_ns` / `move_publish_ns`)
- `engine/src/physics/rigidbody.{h,cpp}`, `engine/include/platformator/gameobject.h`
- `engine/src/physics/collider.cpp`, `engine/src/physics/boxcollider.cpp`, `engine/src/physics/circlecollider.cpp`
- `engine/src/physics/broadphase/grid.{h,cpp}` (`prepareGeometryRange`, `publishGeometryRange`, `applyImmediateChanges`, `ColliderChangeQueue`)

Design and compare concrete, incremental **AVX2-ready SoA architectures** that respect Platformator's invariants (public `GameObject`/`Rigidbody`/`Collider` APIs, hierarchy transforms, validation barrier before publishing geometry, exception/NaN safety, raycast visibility, sleep/wake, retirement, rendering visibility dirtying):

1. **Question 1 — Why does `move_parallel_ns` + `move_publish_ns` take `1.59–1.87 ms` at 65k bodies on 6 cores?**
   - Account for exact cache lines touched per body across `awakeDynamicBodies` → `Rigidbody` (136 B) → `GameObject` (256 B) → `Collider` (216 B) → `MoveCommitScratch`.
   - Separate the cost of **pointer chasing / working-set bandwidth** vs. **serial `move_publish_ns` (`0.58–0.61 ms`)** (writing `Collider::gridQueueIndex` & `dirty` and appending to `ColliderChangeQueue`).
2. **Question 2 — Why does `prepare_ns` + `publish_ns` take `1.05–1.40 ms` at 65k bodies even after `P5a-S`?**
   - Account for exact cache lines touched per collider in `prepareGeometryRange` (reading `Collider`, `GameObject`, `Rigidbody` velocity for fat-bound lead, writing 60 B `PreparedGeometry`) and `publishGeometryRange` (reading 60 B `PreparedGeometry`, writing `Collider` tight bounds + 4 box corners + `Bounds4` in `P6-BP1`).
   - Identify whether **fusing or bypassing intermediate `PreparedGeometry`** (while strictly preserving the all-or-nothing validation barrier for NaN/out-of-range projections!) is viable, OR whether a **translation-only fast path** (skipping `sin`/`cos` & recomputing box axes/corners via delta addition `corners[k] += delta` when rotation & scale are unchanged!) saves substantial work without breaking validation or shape edits.
3. **Question 3 — True 8-wide AVX2 Movement + Geometry SoA (`P6-Full` vs. Incremental `P6-MoveSoA`):**
   - Design a dense active-body SoA table (`posX[], posY[], velX[], velY[], forceX[], forceY[], invMass[], halfW[], halfH[] / radius[], fatMinX[], fatMaxX[], fatMinY[], fatMaxY[], ...`) for **isolated root bodies** (the 99% fast path — falling back cleanly for parented/child hierarchies, rotated boxes, or custom subclasses!).
   - Critically evaluate **authority & sync cost**:
     - If `GameObject::position` stays the public authority, when do scripts/renderer/raycasts read it? Can `GameObject::position` be synced lazily, or updated via a compact writeback, OR can `move + geometry + fat-bound containment check` run in **one fused 8-wide AVX2 pass** over isolated root bodies (writing `GameObject::worldPosition` + `tightBounds` only after finite/range validation succeeds!)?
     - Model exact memory footprint (MiB), cache lines touched per body, and expected millisecond savings on 65k lanes and 65k clusters for each option!
   - Also evaluate **`pair_queue_empty_ns` (`0.306 ms` lanes / `0.339 ms` churn)** and **`move_publish_ns` (`0.587 ms` lanes / `0.606 ms` clusters)**: if isolated movers stay in a dense SoA or contiguous flag array, can we eliminate both the serial `move_publish_ns` RFO storm AND the serial `pair_queue_empty_ns` clear?
4. **Deliver a ranked prototype plan (top 2–3 concrete prototypes)** with exact file scopes, LOC estimates, API/ABI impact, invariants/edge cases to test, and projected ms gains on 65k lanes, 65k clusters, 65k churn, and 22k `many_pyramids`.

## Verification

Read-only analysis: cite exact file paths, line numbers, field offsets, and struct sizes from `ac551141`. Verify all arithmetic and cache-line models explicitly. Do **not** fabricate benchmark measurements or claim unverified hardware speedups — clearly label modeled estimates vs. measured numbers from `P5c2-p5b2-profile`.

## Delivery

Return `report.md` to `Platformator-Sync/from_gemini/p6-move-geom-soa-design/`. No patches, no commits, no pushes.
