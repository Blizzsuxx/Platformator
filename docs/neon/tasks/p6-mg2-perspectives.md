# P6-MG2 — Strategic Perspectives on SoA Authority and SDK API Design

```yaml
task_id: p6-mg2-perspectives
branch: branch-for-testing-new-approach
base_commit: ac55114145b920d95a1a82c3ffff11441f91f40a
skills: [platformator-handoff, get-more-perspectives]
deliverables: [report.md]
```

Read `docs/neon/context/project.md`, `docs/neon/context/current-research.md`, `docs/physics/README.md` (section "P6-MG movement and geometry AVX2 SoA design review"), and `AGENTS.md` at the brief revision before inspecting `base_commit`. **Strictly read-only strategic analysis — no builds, no compiles, no patches.** No commits or pushes.

## Decision Question

Once our current broad-phase wave (`P5d-MC`, `P5d-RA`, `P6-BP1`, `P5d-1DSAP`, `P5d-SG`) and `P6-MG1` land, ordinary 65k step time will be dominated by AoS pointer chasing across `GameObject` (256 B), `Rigidbody` (136 B), and `BoxCollider` (272 B) (~77 MiB/step). `p6-move-geom-soa-design` proposed moving isolated dynamic root bodies into a 3.31 MiB 8-wide AVX2 `IsolatedBodySoA` (`P6-MG2`), surfacing a major architectural fork:

- **Option A — `P6-MG2 (B1)` Eager AoS Writeback:** Keep `GameObject`/`Rigidbody`/`Collider` public headers and inline reference-returning getters (`getLocalPosition()`, `getVelocity()`, `getVertices()`) unchanged. Run fused 8-wide AVX2 move + geometry + fat-check on `IsolatedBodySoA`, then write updated positions/tight bounds/vertices back into AoS every step (~19.3 MiB/step, modeled −1.9 to −2.3 ms on 65k lanes).
- **Option B — `P6-MG2 (B2)` Lazy AoS Sync (SoA Authoritative, Signatures Preserved):** Keep existing reference-returning getter signatures intact, add `mutable` `aosStale` sync-on-read checks in inline getters + internal readers (`physicsgeometry`, `physicsraycast`, `spriterenderer`, `debugdraw`, `to_json`, `clone`) and mutation write-throughs (~3.31 MiB/step, modeled −2.70 to −3.05 ms on 65k lanes, pushing ordinary 65k lanes toward ~0.55–0.90 ms).
- **Option C — Breaking Value-Returning / Handle-Backed Physics API (`P6-CleanSoA`):** Use the experimental branch's explicit permission in `AGENTS.md` to change `GameObject::getPosition()`/`getLocalPosition()`, `Rigidbody::getVelocity()`, `BoxCollider::getVertices()`, and `Collider::getTight*()` to return **by value** (reading straight from `IsolatedBodySoA` when active, zero `mutable aosStale` sync machinery, zero stale-cache bugs, single source of truth per field!).
- **Option D — Stop at `P6-MG1` and Pivot to Solver (`P10`) or Gameplay ECS (`P9`):** Accept `P6-MG1`'s zero-ABI-break ~1.2–1.5 ms win on broad-phase/movement and shift effort to `many_pyramids` solver optimization (`resolve_collisions` = 77.7% of `many_pyramids`) or a broader ECS evaluation.

Inspect the actual public headers (`engine/include/platformator/{gameobject,rigidbody,collider,boxcollider,circlecollider}.h`), `examples/`, `editor/`, and `engine/tests/` to ground every perspective in real callers and real code.

## Perspectives Required (`get-more-perspectives`)

Apply the full `get-more-perspectives` lens across all five perspectives:
1. **Operator** (day-to-day maintainability, debugging, bug surface, test burden, incremental delivery)
2. **Skeptic** (hidden costs of `aosStale` sync bugs, rendered-scene vs. headless-benchmark divergence, contact-heavy `many_pyramids` relevance, floating-point/determinism traps, maintenance debt)
3. **Visionary** (long-term Platformator engine architecture, Box2D v3 parity/surpassing, clean SoA simulation core, future GPU/SIMD/ECS trajectory)
4. **Customer** (game developers using the Platformator C++ SDK, `examples/`, and `editor/` — ergonomics of by-value vs. by-reference getters, ABI churn, surprise performance cliffs when a body gets parented or rotated)
5. **Financial / Resource Budget** (engineering & token/benchmark ROI — where each hour of Helium + Web Neon effort buys the biggest real-world engine improvement)

## Delivery

Return `report.md` to `Platformator-Sync/from_gemini/p6-mg2-perspectives/`. Explicitly highlight:
- **Key disagreements** between perspectives.
- **Concrete conditions / evidence** that would flip the recommendation (e.g., what local `P6-MG1` or `P5d-*` timing result would trigger Option C vs. Option D).
- **The single most relevant perspective** for Platformator's current stage and a clear **planning recommendation**. No commits or pushes.
