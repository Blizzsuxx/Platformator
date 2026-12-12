#include "platformator/gameobject.h"

#include <cmath>
#include <limits>
#include <numbers>
#include <stdexcept>
#include <utility>

#include "benchmark/workprobe.h"
#include "core/gamemanager.h"
#include "core/inputvalidation.h"
#include "core/membership.h"
#include "core/runtimeaccess.h"
#include "platformator/animator.h"
#include "platformator/collider.h"
#include "platformator/rigidbody.h"

Component::Component(GameObject* gameObject, ComponentType type)
    : gameObject(gameObject), type(type) {}

Component::Component(ComponentType type) : gameObject(nullptr), type(type) {}

void Component::setGameObject(GameObject* gameObject) {
    this->gameObject = gameObject;
}

GameObject::GameObject()
    : rotation(0.0f),
      sinRotation(0.0f),
      cosRotation(1.0f),
      parent(nullptr),
      position(Eigen::Vector2f::Zero()),
      scale(Eigen::Vector2f::Ones()),
      name(),
      tag(),
      components(),
      children(),
      gameManagerIteratorIndex(SIZE_MAX),
      active(true) {}

GameObject::~GameObject() {
    for (auto* component : components) {
        delete component;
    }
}

// Getters
float GameObject::getRotation() const {
    return rotation;
}

float GameObject::getRotationInDegrees() const {
    return rotation * 180.0f / std::numbers::pi_v<float>;
}

Eigen::Vector2f GameObject::getPosition() const {
    PLATFORMATOR_WORK_ADD(positionReadVisits, 1);
    return resolveWorldPosition();
}

const Eigen::Vector2f& GameObject::resolveWorldPosition() const noexcept {
    if (worldDirty) {
        worldPosition = parent ? (parent->resolveWorldPosition() + position).eval() : position;
        worldDirty = false;
    }
    return worldPosition;
}

float GameObject::getX() const {
    return getPosition().x();
}

float GameObject::getY() const {
    return getPosition().y();
}

// Setters
GameObject* GameObject::setRotation(const float rotation) {
    validateMutation();
    platformator_detail::finite(rotation, "rotation");
    const float wrapped = std::fmod(rotation, 2.0f * std::numbers::pi_v<float>);
    if (this->rotation == wrapped) {
        return this;
    }
    this->rotation = wrapped;
    this->sinRotation = std::sin(this->rotation);
    this->cosRotation = std::cos(this->rotation);
    if (getIsRegisteredInGameManager()) {
        platformator_detail::RuntimeAccess::gameManager().invalidateSpriteVisibility(*this);
    }
    if (auto* body = getComponent<Rigidbody>()) {
        body->wakeUp();
    }

    updateColliderForRotation();
    return this;
}

GameObject* GameObject::setActive(const bool active) {
    validateMutation();
    if (this->active == active) {
        return this;
    }
    auto* manager = getIsRegisteredInGameManager()
                        ? &platformator_detail::RuntimeAccess::gameManager()
                        : nullptr;
    this->active = active;
    if (manager) {
        for (auto* component : components) {
            if (component) {
                manager->queueReconciliation(component);
            }
        }
        manager->flushIfIdle();
    }
    return this;
}

GameObject* GameObject::setPosition(const Eigen::Vector2f& position) {
    validateMutation();
    platformator_detail::finite(position, "position");
    if (parent != nullptr) {
        const Eigen::Vector2f local = position - parent->getPosition();
        platformator_detail::finite(local, "position");
        return applyLocalPosition(local);
    }
    return applyLocalPosition(position);
}

GameObject* GameObject::setLocalPosition(const Eigen::Vector2f& localPosition) {
    validateMutation();
    platformator_detail::finite(localPosition, "position");
    return applyLocalPosition(localPosition);
}

void GameObject::markWorldPositionDirty() noexcept {
    PLATFORMATOR_WORK_ADD(worldPositionDirtyVisits, 1);
    if (worldDirty) {
        return;
    }
    worldDirty = true;
    for (auto* child : children) {
        child->markWorldPositionDirty();
    }
}

void GameObject::noteLargeLocalPosition() noexcept {
    // Under round-to-nearest, an offset below half an ULP at float max cannot overflow
    // when added to a finite parent position. Keep the ancestor flags set after removals
    // so removals need no rescans.
    constexpr float largeOffset =
        std::numeric_limits<float>::max() * (std::numeric_limits<float>::epsilon() / 4.0f);
    if (parent == nullptr ||
        (!hasLargeDescendantPosition && position.cwiseAbs().maxCoeff() < largeOffset)) {
        return;
    }
    for (auto* ancestor = parent; ancestor && !ancestor->hasLargeDescendantPosition;
         ancestor = ancestor->parent) {
        ancestor->hasLargeDescendantPosition = true;
    }
}

void GameObject::validateDescendantWorldPositions(const Eigen::Vector2f& nextWorld) const {
    if (!hasLargeDescendantPosition) {
        return;
    }
    for (const auto* child : children) {
        const Eigen::Vector2f nextChild = nextWorld + child->position;
        platformator_detail::finite(nextChild, "position");
        child->validateDescendantWorldPositions(nextChild);
    }
}

GameObject* GameObject::applyLocalPosition(const Eigen::Vector2f& localPosition) {
    if (this->position == localPosition) {
        return this;
    }
    const Eigen::Vector2f nextWorld =
        parent ? (parent->resolveWorldPosition() + localPosition).eval() : localPosition;
    platformator_detail::finite(nextWorld, "position");
    validateDescendantWorldPositions(nextWorld);

    queueTransform();
    position = localPosition;
    noteLargeLocalPosition();
    markWorldPositionDirty();
    if (auto* body = getComponent<Rigidbody>()) {
        body->wakeUp();
    }

    return this;
}

void GameObject::queueTransform() {
    if (getIsRegisteredInGameManager()) {
        platformator_detail::RuntimeAccess::gameManager().queueTransform(this);
    }
}

void GameObject::updateCollider() {
    Component* colliderComponent = components[ComponentType::COLLIDER];
    if (colliderComponent != nullptr) {
        static_cast<Collider*>(colliderComponent)->scheduleSync();
    }
}

void GameObject::updateColliderForRotation() {
    if (auto* collider = getComponent<Collider>(); collider && collider->rotationAffectsGeometry()) {
        collider->scheduleSync();
    }
}

GameObject* GameObject::setScale(const Eigen::Vector2f& scale) {
    validateMutation();
    platformator_detail::positive(scale.x(), "scale.x");
    platformator_detail::positive(scale.y(), "scale.y");
    if (this->scale == scale) {
        return this;
    }
    const bool shrunk = scale.x() < this->scale.x() || scale.y() < this->scale.y();
    this->scale = scale;
    if (getIsRegisteredInGameManager()) {
        platformator_detail::RuntimeAccess::gameManager().invalidateSpriteVisibility(*this);
    }

    Rigidbody* rigidbodyComponent = getComponent<Rigidbody>();
    if (rigidbodyComponent != nullptr) {
        rigidbodyComponent->refreshMomentOfInertiaCache();
        rigidbodyComponent->wakeUp();
    }

    if (shrunk) {
        if (auto* colliderComponent = static_cast<Collider*>(components[ComponentType::COLLIDER])) {
            colliderComponent->invalidateFatBounds();
        }
    }
    updateCollider();
    return this;
}

GameObject* GameObject::setName(const std::string& name) {
    validateMutation();
    this->name = name;
    return this;
}

GameObject* GameObject::setTag(const std::string& tag) {
    validateMutation();
    this->tag = tag;
    return this;
}

void GameObject::addComponent(Component* component) {
    attachComponent(component);
    flushMutations();
}

void GameObject::attachComponent(Component* component) {
    validateMutation();
    if (!component) {
        throw std::invalid_argument("Component cannot be null");
    }
    if (component->getHandle()) {
        throw std::invalid_argument("Component already belongs to a runtime/build");
    }
    const ComponentType type = component->getType();
    if (type < 0 || type >= COMPONENT_TYPE_COUNT) {
        throw std::invalid_argument("Unknown component type");
    }
    auto* old = components[type];
    if (auto* owner = component->getGameObject(); owner && owner->components[type] == component) {
        throw std::invalid_argument("Component is already attached");
    }
    auto* manager = getIsRegisteredInGameManager()
                        ? &platformator_detail::RuntimeAccess::gameManager()
                        : nullptr;
    if (manager) {
        manager->prepareComponentAttachment(*this, *component);
    } else {
        component->setGameObject(this);
    }

    if (old) {
        if (manager) {
            manager->retireComponent(old);
        } else {
            delete old;
        }
    }

    components[type] = component;

    if (type == ComponentType::COLLIDER) {
        Rigidbody* rigidbodyComponent = getComponent<Rigidbody>();
        auto* collider = static_cast<Collider*>(component);
        collider->attachedRigidbody = rigidbodyComponent;
        collider->setHasNonStaticRigidbody(rigidbodyComponent != nullptr &&
                                           rigidbodyComponent->getBodyType() != BodyType::STATIC);
        if (rigidbodyComponent != nullptr) {
            rigidbodyComponent->refreshMomentOfInertiaCache();
        }
        collider->scheduleSync();
    } else if (type == ComponentType::RIGID_BODY) {
        auto* rigidbodyComponent = static_cast<Rigidbody*>(component);
        if (auto* collider = getComponent<Collider>()) {
            collider->updateAttachedRigidbody(rigidbodyComponent);
        }
        rigidbodyComponent->refreshMomentOfInertiaCache();
    } else if (type == ComponentType::SPRITE) {
        if (const auto* animator = getComponent<Animator>()) {
            animator->applyCurrentFrame();
        }
    }
    if (manager) {
        manager->queueReconciliation(component);
    }
}

void GameObject::flushMutations() {
    if (getIsRegisteredInGameManager()) {
        platformator_detail::RuntimeAccess::gameManager().flushIfIdle();
    }
}

Component* GameObject::getColliderByShape(bool box) const {
    auto* collider = static_cast<Collider*>(components[COLLIDER]);
    return collider && (collider->getColliderType() == ColliderType::BoxCollider) == box ? collider
                                                                                         : nullptr;
}

bool GameObject::removeComponent(ComponentType componentType) {
    validateMutation();
    if (componentType < 0 || componentType >= COMPONENT_TYPE_COUNT) {
        return false;
    }
    auto* component = components[componentType];
    if (!component) {
        return false;
    }
    components[componentType] = nullptr;
    if (getIsRegisteredInGameManager()) {
        platformator_detail::RuntimeAccess::gameManager().retireComponent(component);
    } else {
        delete component;
    }
    if (componentType == ComponentType::COLLIDER) {
        if (auto* body = getComponent<Rigidbody>()) {
            body->refreshMomentOfInertiaCache();
        }
    }
    if (componentType == ComponentType::RIGID_BODY) {
        if (auto* collider = getComponent<Collider>()) {
            collider->updateAttachedRigidbody(nullptr);
        }
    }
    flushMutations();
    return true;
}

void GameObject::addChild(GameObject* child) {
    validateMutation();
    if (!child) {
        throw std::invalid_argument("Child cannot be null");
    }
    child->validateMutation();
    for (auto* ancestor = this; ancestor; ancestor = ancestor->parent) {
        if (ancestor == child) {
            throw std::invalid_argument("Parenting would create a cycle");
        }
    }
    if (getIsRegisteredInGameManager() != child->getIsRegisteredInGameManager() ||
        getHandle().runtimeSerial != child->getHandle().runtimeSerial) {
        throw std::invalid_argument("Parent and child must belong to the same runtime/build");
    }
    if (child->parent == this) {
        return;
    }
    const auto world = child->getPosition();
    const auto parentWorld = getPosition();
    const auto newLocal = (world - parentWorld).eval();
    platformator_detail::finite(newLocal, "position");
    const auto nextWorld = (parentWorld + newLocal).eval();
    platformator_detail::finite(nextWorld, "position");
    child->validateDescendantWorldPositions(nextWorld);
    child->queueTransform();
    children.push_back(child);
    child->detachFromParent();
    child->parentIndex = children.size() - 1;
    child->parent = this;
    child->position = newLocal;
    child->noteLargeLocalPosition();
    child->markWorldPositionDirty();
}

bool GameObject::removeChild(GameObject* child) {
    validateMutation();
    if (!child) {
        throw std::invalid_argument("Child cannot be null");
    }
    child->validateMutation();
    if (child->parent != this) {
        return false;
    }
    child->queueTransform();
    child->detachFromParent();
    child->markWorldPositionDirty();
    return true;
}

void GameObject::destroy() {
    platformator_detail::RuntimeAccess::gameManager().destroyGameObject(this);
}

void GameObject::validateMutation() const {
    if (getLifecycle() != ObjectLifecycle::Staged) {
        platformator_detail::RuntimeAccess::gameManager().assertCanMutate();
    }
    if (isRetired()) {
        throw std::logic_error("Cannot structurally mutate a retired GameObject");
    }
}

void GameObject::detachFromParent() {
    if (!parent) {
        return;
    }
    const auto world = getPosition().eval();
    membership(parent->children, this, &GameObject::parentIndex, false);
    parent = nullptr;
    position = world;
}
