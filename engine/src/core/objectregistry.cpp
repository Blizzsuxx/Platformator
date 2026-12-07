#include "core/objectregistry.h"

#include <atomic>
#include <limits>
#include <stdexcept>

#include "platformator/collider.h"

namespace platformator_detail {
ObjectKind componentObjectKind(const Component& component) noexcept {
    switch (component.getType()) {
        case ANIMATOR:
            return ObjectKind::Animator;
        case AUDIO:
            return ObjectKind::Audio;
        case CAMERA:
            return ObjectKind::Camera;
        case COLLIDER:
            switch (static_cast<const Collider&>(component).getColliderType()) {
                case ColliderType::BoxCollider:
                    return ObjectKind::BoxCollider;
                case ColliderType::CircleCollider:
                    return ObjectKind::CircleCollider;
            }
            break;
        case RIGID_BODY:
            return ObjectKind::Rigidbody;
        case SCRIPT:
            return ObjectKind::ScriptComponent;
        case SPRITE:
            return ObjectKind::Sprite;
        case COMPONENT_TYPE_COUNT:
            break;
    }
    return ObjectKind::Component;
}

ObjectRegistry::ObjectRegistry() {
    static std::atomic<uint64_t> nextSerial{1};
    runtimeSerial = nextSerial.load(std::memory_order_relaxed);
    do {
        if (runtimeSerial == std::numeric_limits<uint64_t>::max()) {
            throw std::overflow_error("Runtime identity exhausted");
        }
    } while (!nextSerial.compare_exchange_weak(runtimeSerial, runtimeSerial + 1,
                                               std::memory_order_relaxed));
}
}  // namespace platformator_detail
