#pragma once

#include <Eigen/Dense>
#include <array>
#include <cstddef>
#include <cstdint>
#include <json.hpp>
#include <memory>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

#include "platformator/baseobject.h"

class GameManager;
class GameObject;
class SceneBuildContext;
enum BodyType : uint8_t;
class BoxCollider;
class CircleCollider;
class Rigidbody;
namespace platformator_detail {
class ProceduralStorage;
class TemplateResource;
}

enum ComponentType {
    // Serialized scene and template component slots.
    ANIMATOR = 0,
    AUDIO = 1,
    CAMERA = 2,
    COLLIDER = 3,
    RIGID_BODY = 4,
    SCRIPT = 5,
    SPRITE = 6,
    COMPONENT_TYPE_COUNT = 7
};

class Component : public BaseObject {
    friend class GameManager;
    friend class GameObject;

   public:
    Component(GameObject* gameObject, ComponentType type);
    Component(ComponentType type);
    virtual ~Component() = default;
    virtual Component* clone() const = 0;

    GameObject* getGameObject() const {
        return gameObject;
    }

    ComponentType getType() const {
        return type;
    }

    bool getIsCallbackEligible() const {
        return systemsRegistered && !reconcileQueued;
    }

   protected:
    virtual void setGameObject(GameObject* gameObject);

    bool isRegisteredWithSystems() const noexcept {
        return systemsRegistered;
    }

   private:
    bool reconcileQueued = false;
    bool systemsRegistered = false;
    GameObject* gameObject;
    ComponentType type;
};

class GameObject : public BaseObject {
    friend class GameManager;
    friend class SceneBuildContext;
    friend class platformator_detail::ProceduralStorage;
    friend class platformator_detail::TemplateResource;
    friend class Rigidbody;
    friend class PhysicsManager;
    friend class Collider;
    friend class Camera;

   public:
    GameObject(const GameObject&) = delete;
    GameObject& operator=(const GameObject&) = delete;

    float getRotation() const;
    float getRotationInDegrees() const;

    float getCosRotation() const {
        return cosRotation;
    }

    float getSinRotation() const {
        return sinRotation;
    }

    bool getActive() const {
        return active;
    }

    Eigen::Vector2f getPosition() const;

    const Eigen::Vector2f& getLocalPosition() const {
        return position;
    }

    float getX() const;
    float getY() const;

    const Eigen::Vector2f& getScale() const {
        return scale;
    }

    const std::string& getName() const {
        return name;
    }

    const std::string& getTag() const {
        return tag;
    }

    GameObject* getParent() const {
        return parent;
    }

    Component* getComponent(ComponentType componentType) const {
        if (componentType < 0 || componentType >= COMPONENT_TYPE_COUNT) {
            return nullptr;
        }
        return components[componentType];
    }

    Component* const* getComponents() const {
        return components;
    }

    template <typename T>
    T* getComponent() const;

    template <typename T, typename... Args>
    GameObject* addComponent(Args&&... args);

    const std::vector<GameObject*>& getChildren() const {
        return children;
    }

    GameObject* setRotation(float rotation);
    GameObject* setActive(bool active);
    GameObject* setPosition(const Eigen::Vector2f& position);
    GameObject* setLocalPosition(const Eigen::Vector2f& localPosition);
    GameObject* setScale(const Eigen::Vector2f& scale);
    GameObject* setName(const std::string& name);
    GameObject* setTag(const std::string& tag);

    // The caller owns the component until attachment commits. Errors from subsequent idle
    // reconciliation propagate with the component already owned by this object.
    void addComponent(Component* component);
    bool removeComponent(ComponentType componentType);
    void addChild(GameObject* child);
    bool removeChild(GameObject* child);
    void destroy();

   private:
    GameObject();
    ~GameObject();

    struct Deleter {
        void operator()(GameObject* object) const {
            delete object;
        }
    };

    using Owned = std::unique_ptr<GameObject, Deleter>;

    mutable bool worldDirty = false;
    bool active;
    float rotation;
    float sinRotation;
    float cosRotation;
    mutable Eigen::Vector2f worldPosition = Eigen::Vector2f::Zero();
    Eigen::Vector2f scale;
    Eigen::Vector2f position;
    std::vector<GameObject*> children;
    GameObject* parent;
    size_t transformQueueIndex = SIZE_MAX;
    Component* components[COMPONENT_TYPE_COUNT];
    uint64_t transformStamp = 0;
    size_t parentIndex = SIZE_MAX;
    size_t gameManagerIndex;
    std::string tag;
    std::string name;

    void validateMutation() const;
    const Eigen::Vector2f& resolveWorldPosition() const noexcept;
    void markWorldPositionDirty() noexcept;
    bool applyLocalPosition(const Eigen::Vector2f& localPosition);
    void detachFromParent();
    void updateCollider();
    void updateColliderForRotation();
    void queueTransform();
    void attachComponent(Component* component);
    void finishAttachment(Component* component);
    void flushMutations();
    Component* getColliderByShape(bool box) const;
    std::array<Component*, COMPONENT_TYPE_COUNT> detachComponents() noexcept;
    template <typename T, typename... Args>
    void attachPooledComponent(Args&&... args);
    void addPooledRigidbody();
    void addPooledRigidbody(BodyType bodyType, bool gravity);
    void addPooledBoxCollider(float width, float height);
    void addPooledCircleCollider(float radius);

    bool isLive() const {
        return getLifecycle() == ObjectLifecycle::Live;
    }
};

template <typename T>
struct ComponentTypeFor;

template <typename T>
T* GameObject::getComponent() const {
    if constexpr (std::is_same_v<T, BoxCollider>) {
        return static_cast<T*>(getColliderByShape(true));
    } else if constexpr (std::is_same_v<T, CircleCollider>) {
        return static_cast<T*>(getColliderByShape(false));
    } else {
        Component* component = components[ComponentTypeFor<T>::value];
        return static_cast<T*>(component);
    }
}

template <typename T, typename... Args>
GameObject* GameObject::addComponent(Args&&... args) {
    static_assert(std::is_base_of_v<Component, T>,
                  "addComponent<T> requires T to derive from Component");
    static_assert(
        requires { ComponentTypeFor<T>::value; },
        "addComponent<T> requires a visible ComponentTypeFor<T>::value specialization");
    static_assert(
        std::is_constructible_v<T, GameObject*, Args...>,
        "addComponent<T>(args...) requires a matching constructor T(GameObject*, args...)");

    validateMutation();
    if constexpr (std::is_same_v<T, Rigidbody>) {
        if (isLive()) {
            addPooledRigidbody(std::forward<Args>(args)...);
            return this;
        }
    } else if constexpr (std::is_same_v<T, BoxCollider>) {
        if (isLive()) {
            addPooledBoxCollider(std::forward<Args>(args)...);
            return this;
        }
    } else if constexpr (std::is_same_v<T, CircleCollider>) {
        if (isLive()) {
            addPooledCircleCollider(std::forward<Args>(args)...);
            return this;
        }
    }

    std::unique_ptr<T> component = std::make_unique<T>(this, std::forward<Args>(args)...);
    attachComponent(component.get());
    finishAttachment(component.release());

    return this;
}

void to_json(nlohmann::json& j, const GameObject& gameObject);
void from_json(const nlohmann::json& j, GameObject& gameObject) = delete;
