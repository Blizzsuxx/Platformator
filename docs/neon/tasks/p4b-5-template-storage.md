# Pool template instantiation clones through ProceduralStorage

```yaml
task_id: p4b-5-template-storage
branch: branch-for-testing-new-approach
base_commit: 3ee3b126c5ccd6cbdf7485172d35ad71d87a9ef5
skills: [platformator-handoff, perf-prototype-protocol, mutation-test-pass]
deliverables: [report.md, implementation.patch, tests.patch]
```

Read the [project notes](../context/project.md), [current research](../context/current-research.md), [P4b-4e review](../../physics/README.md#p4b-4e-review) and [P4b-4e audit/integration record](../../physics/README.md#p4b-4e-audit-review-and-local-integration) at the latest revision on `branch-for-testing-new-approach`. Save these instructions outside the disposable clone before switching to `base_commit`. No prerequisite patches.

## Question

P4b-4e pooled live procedural `GameObject`, exact `Rigidbody`, exact `BoxCollider`, and exact `CircleCollider` allocations through `GameManager::proceduralStorage`, improving complete-step times by 10–35% across all four workloads. However, [TemplateResource::cloneSubtree](../../../engine/src/scene/template.cpp) still allocates instantiated clones via `new GameObject()` and `Component::clone()` (`StorageOrigin::Heap`). Real games heavily spawn entities from templates and currently miss the pooled storage locality benefit. Can `Template::instantiate()` allocate its runtime clones (exact `GameObject`, `Rigidbody`, `BoxCollider`, `CircleCollider`) from `ProceduralStorage` while keeping cached template prototypes Heap-owned and preserving all rollback, reference, subclass, and teardown contracts?

## Scope and Invariants

1. **Keep cached template prototypes Heap-owned.** `TemplateResource::objects` (built by `TemplateResource::BuildContext` and retained in `AssetStore` across scenes) MUST remain `StorageOrigin::Heap` (`GameObject::Owned`) so cached templates never pin `ProceduralStorage` blocks after `clearScene()` or outlive/block pool release.
2. **Pool instantiated runtime clones.** Inside `TemplateResource::instantiateImpl` / `cloneSubtree`:
   - Allocate cloned `GameObject`s from `manager.proceduralStorage.construct<GameObject>()` and store them in `CloneContext::clones` under `ProceduralStorage`'s RAII `unique_ptr<GameObject, Deleter>` (not `GameObject::Owned`, which calls raw `delete`).
   - For the three exact pooled component types (`Rigidbody`, `BoxCollider`, `CircleCollider` — checking `typeid(*comp) == typeid(ExactType)` or an internal virtual/helper clone-into-storage hook that guarantees **external subclasses still use `comp->clone()` with `StorageOrigin::Heap`!**), construct the clone into `manager.proceduralStorage` and copy all cloned state identically to `Rigidbody::clone()`, `BoxCollider::clone()`, and `CircleCollider::clone()` (verify every field!).
   - Keep `Animator`, `Audio`, `Camera`, `ScriptComponent`, `Sprite`, and any external subclass of `Rigidbody`/`BoxCollider`/`CircleCollider` on `comp->clone()` (`StorageOrigin::Heap`).
3. **Preserve all rollback and mutation boundaries.**
   - Update `GameManager::registerGameObjectSubtree` (internal only, sole caller is `template.cpp`) to accept the pooled `Owned` span, preserving its exact exception rollback suffix behavior.
   - **Pre-registration failure** (e.g., component clone throws, `resolveTemplateAssets` throws, or `registerGameObjectSubtree` throws): `CloneContext::clones` destroys all staged clones via `ProceduralStorage::destroy(...)` (which detaches components and destroys each by its own `StorageOrigin` — never triggering `~GameObject()`'s `isHeapOwned` assertion!). Also call `manager.proceduralStorage.releaseEmptyPools()` on rollback so a failed instantiation in an empty world does not leave pinned empty pool blocks.
   - **Post-registration failure** (`RollbackGuard` when `resolveBuildReferences` or `flushIfIdle` throws): already retires via `removeGameObject` + `flushIfIdle` -> `deleteRetiredEntities` -> `proceduralStorage.destroy(...)` + `releaseEmptyPools()`. Verify this path explicitly (including `destructionDelivered = true` and zero `onDestroy()` calls).
   - **Staged component replacement/removal during `resolveTemplateAssets`**: Check what happens if a script's `resolveTemplateAssets` replaces or removes a pooled component on a **staged** clone before registration! In `GameObject::attachComponent` (`!isLive()`) and `GameObject::removeComponent` (`!isLive()`), stock calls raw `delete old` / `delete component`. Ensure replacing or removing a pooled component on a staged clone routes through `ProceduralStorage::destroy` (when `!ProceduralStorage::isHeapOwned(*comp)`) instead of raw `delete`!
4. **No public API changes, no ABI break on `BaseObject`/`Component` sizes, no changes to `ChunkedSlotPool` or `grid.*`.** Keep all existing template serialization, reference remapping, cyclic template loading, parent attachment, and callback ordering identical.

## Verification

1. Extend [runtime_template_test.cpp](../../../engine/tests/runtime_template_test.cpp) (or [procedural_storage_design_test.cpp](../../../engine/tests/procedural_storage_design_test.cpp) — keep tests in `tests.patch`) to verify:
   - Cached `Template` prototype objects stay Heap-owned; `clearScene()` after destroying all instances releases all pooled blocks even while the `Template` handle remains loaded in `AssetStore`.
   - Instantiated clones of a multi-node template containing `Rigidbody`, `BoxCollider`, `CircleCollider`, `Sprite`, `ScriptComponent` (and an external `Rigidbody`/`BoxCollider` subclass if testable through template or mixed runtime attach) get pooled `GameObject` + pooled exact physics components and heap non-pooled/subclass components, with **exact cloned property parity** (mass, gravity, friction, restitution, bodyType, dimensions/radius, offset, trigger, collision group/mask, hierarchy transforms, internal reference remapping).
   - Pre-registration rollback (throw during `resolveTemplateAssets` and during `clone()`) leaves zero leaks, zero assertion failures, and releases empty pools.
   - Post-registration rollback (throw during `resolveBuildReferences` and out-of-range grid projection in `flushIfIdle`) suppresses `onDestroy()`, destroys all pooled clones cleanly, and releases empty pools.
   - Staged component replacement/removal on a pooled clone during `resolveTemplateAssets` destroys the replaced pooled component cleanly without UB/invalid free.
   - Multi-instance churn (instantiate 300+ clones crossing pool block boundaries, destroy 299, verify stable pointers/stale handles/LIFO reuse, destroy last survivor -> verify full block release).
2. Run Debug tests (`platformator_runtime_template_test`, `platformator_procedural_storage_design_test`, `platformator_destruction_contract_test`, `platformator_scene_io_contract_test`, `platformator_object_reference_contract_test`, `platformator_scene_transition_contract_test`) and ASan+UBSan (with LSan if available in container; otherwise note ptrace limit and prove block release directly).
3. **Negative mutation controls (disposable only)**:
   - Mutate `CloneContext` rollback to skip `releaseEmptyPools()` (or use raw `delete`) and confirm the new test catches it.
   - Mutate cloned `BoxCollider` or `Rigidbody` property copy (e.g., omit `restitution` or `isTrigger` / `offset`) and confirm the parity test catches it.
   - Revert all mutations and re-verify clean candidate.

## Delivery

Use `platformator-handoff` to return raw files to `Platformator-Sync/from_gemini/p4b-5-template-storage/`. Include tested base, toolchain, commands, diff summary, exact cloned fields audit for `Rigidbody`/`BoxCollider`/`CircleCollider`, test and sanitizer outcomes, mutation results, and limitations in `report.md`. Keep `implementation.patch` and `tests.patch` separate, verify both with `git apply --check --whitespace=error` in order on a fresh copy of `3ee3b126`, and confirm exact match with tested files. No builds, binaries, timing runs, commits or pushes.
