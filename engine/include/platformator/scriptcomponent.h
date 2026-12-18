#pragma once

#include <cstddef>
#include <exception>
#include <json.hpp>
#include <type_traits>
#include <typeinfo>
#include <vector>

#include "platformator/behavior.h"

class Collision;
class Collider;

class ScriptComponent : public Component {
    friend class PhysicsManager;
    friend class GameManager;
    friend class SceneBuildContext;
    friend class platformator_detail::TemplateResource;

   public:
    ScriptComponent();
    ScriptComponent(GameObject* gameObject);
    ~ScriptComponent() override;
    Component* clone() const override;

    Behavior* addBehavior(Behavior* behavior);

    template <
        typename T,
        std::enable_if_t<std::is_base_of_v<Behavior, T> && !std::is_same_v<T, Behavior>, int> = 0>
    T* addBehavior(T* behavior) {
        auto* added = static_cast<T*>(addBehavior(static_cast<Behavior*>(behavior)));
        if (typeid(*added) == typeid(T)) {
            added->detectedUpdateMask = platformator_detail::detectBehaviorUpdateMask<T>();
        }
        return added;
    }

    const std::vector<Behavior*>& getBehaviors() const;

    const std::vector<Behavior*>& getPendingBehaviors() const {
        return pendingBehaviors;
    }

    template <typename T>
    T* getBehavior() const;

   protected:
    void setGameObject(GameObject* gameObject) override;

   private:
    static constexpr uint32_t INVALID_LIST_INDEX = UINT32_MAX;

    bool canDispatch() const;

    void resolveBuildReferences(platformator::ReferenceResolver& resolver);
    void resolveStartupReferences(platformator::ReferenceResolver& resolver);
    void resolveNextBehavior(platformator::ReferenceResolver& resolver);
    void startPendingBehaviors(platformator::ReferenceResolver& resolver);
    void publishStartedBehaviors();
    void dispatchDestroy(std::exception_ptr& error);

    template <typename Fn>
    void forEachOwnedBehavior(Fn&& invoke) const;
    template <typename Fn>
    void forEachDispatchableBehavior(Fn&& invoke);
    template <typename PhaseFn>
    void dispatchBehaviorPhase(uint8_t phaseMask, PhaseFn&& invoke);
    std::vector<Behavior*> behaviors;
    std::vector<Behavior*> pendingBehaviors;
    size_t resolvedPendingCount = 0;
    size_t startedPendingCount = 0;
    uint32_t pendingStartIndex = INVALID_LIST_INDEX;  // Global script startup queue.
    uint32_t fixedUpdateListIndex = INVALID_LIST_INDEX;
    uint32_t updateListIndex = INVALID_LIST_INDEX;
    uint32_t lateUpdateListIndex = INVALID_LIST_INDEX;
    uint8_t activeUpdateMask = BEHAVIOR_UPDATE_NONE;
    bool destructionDelivered = false;

    void fixedUpdate(double timeDelta);
    void update(double timeDelta);
    void lateUpdate(double timeDelta);
    void dispatchCollisionEnter(const Collision* collision, Collider* other, double timeDelta);
    void dispatchCollisionExit(Collider* other, double timeDelta);
};

template <>
struct ComponentTypeFor<ScriptComponent> {
    static constexpr ComponentType value = ComponentType::SCRIPT;
};

void to_json(nlohmann::json& j, const ScriptComponent& scriptComponent);
void from_json(const nlohmann::json& j, ScriptComponent& scriptComponent);

template <typename T>
T* ScriptComponent::getBehavior() const {
    static_assert(std::is_base_of_v<Behavior, T>,
                  "getBehavior<T>() requires T to derive from Behavior");

    for (Behavior* behavior : behaviors) {
        if (auto* castedBehavior = dynamic_cast<T*>(behavior)) {
            return castedBehavior;
        }
    }
    for (Behavior* behavior : pendingBehaviors) {
        if (auto* castedBehavior = dynamic_cast<T*>(behavior)) {
            return castedBehavior;
        }
    }

    return nullptr;
}
