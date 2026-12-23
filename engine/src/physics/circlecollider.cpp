#include "platformator/circlecollider.h"

#include "core/inputvalidation.h"

CircleCollider::CircleCollider() : CircleCollider(nullptr, 1.0f) {}

CircleCollider::CircleCollider(GameObject* gameObject, const float radius)
    : Collider(gameObject, ColliderType::CircleCollider),
      radius(radius),
      publishedRadius(radius) {
    platformator_detail::positive(radius, "circle.radius");
}

CircleCollider::~CircleCollider() = default;

Component* CircleCollider::clone() const {
    auto cloned = std::make_unique<CircleCollider>();
    cloned->setRadius(radius);
    copyColliderSettingsTo(*cloned);
    return cloned.release();
}

float CircleCollider::getRadius() const {
    const GameObject* object = getGameObject();
    return object ? scaledRadius(*object) : radius;
}

void CircleCollider::setRadius(const float radius) {
    platformator_detail::positive(radius, "circle.radius");
    if (this->radius == radius) {
        return;
    }
    this->radius = radius;
    notifyShapeChanged(true);
}

float CircleCollider::getRadiusWithoutScale() const {
    return radius;
}

float CircleCollider::computeTightExtent() const noexcept {
    const GameObject* object = getGameObject();
    return object ? 2.0f * scaledRadius(*object) : 0.0f;
}
