# Architecture and lifecycle

Paths are relative to the repository. Follow the named symbols at the assigned revision.

| Area | Start here | What to trace |
|---|---|---|
| Construction and attachment | engine/include/platformator/gameobject.h, engine/src/core/gameobject.cpp | Typed creation, raw attachment, transfer of ownership, failure and retirement |
| Identity | engine/src/core/objectregistry.h | Handle slots, 64-bit generations, publication, invalidation and reuse |
| Scene loading | engine/src/scene/scenebuilder.cpp, scenecomponentio.cpp in the same directory | Validate records, construct staged objects, deserialize components, resolve references and unwind failures |
| Replacement and teardown | engine/src/core/gamemanagerscene.cpp, gamemanagermutations.cpp | When the incoming scene becomes visible and the outgoing objects retire |
| Templates | engine/src/scene/template.cpp | Distinguish reading a template from cloning its hierarchy and components at instantiation |
| Physics | engine/src/physics/physicsmanager.cpp, collider.cpp, broadphase/grid.cpp | Step boundaries, geometry publication, candidate pairs, active contacts and event delivery |

Allocation, identity assignment, physics registration and callback dispatch are separate operations. Reordering one can change the others. A callback may deactivate another object before it receives an event. Compare identical load histories because the free list changes with retirement.

The broad phase tracks padded bounds and cell witnesses. Tight geometry can change inside those bounds, requiring narrow-phase work. Preserve the validation barrier, stable cached cell addresses, pair ownership and the lifetime of retired colliders until outstanding uses finish.

For new ownership designs, trace procedural creation, serialized scenes, template clones, failed attachments, deferred destruction and runtime shutdown separately. Include the ownership boundary for externally constructed components.
