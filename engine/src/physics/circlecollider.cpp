#include "platformator/circlecollider.h"

#include "core/inputvalidation.h"

CircleCollider::CircleCollider() : CircleCollider(nullptr, 1.0f) {}

CircleCollider::CircleCollider(GameObject* gameObject, const float radius)
    : Collider(gameObject, ComponentType::COLLIDER, ColliderType::CircleCollider),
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
    return object ? radius * std::max(object->getScale().x(), object->getScale().y()) : radius;
}

void CircleCollider::setRadius(const float radius) {
    platformator_detail::positive(radius, "circle.radius");
    if (this->radius == radius) {
        return;
    }
    this->radius = radius;
    notifyShapeChanged(true);
}

Eigen::Vector2f CircleCollider::prepareShape(PreparedShape& shape) const noexcept {
    shape.radius = getRadius();
    return Eigen::Vector2f::Constant(shape.radius);
}

void CircleCollider::publishShape(const PreparedShape& shape) noexcept {
    publishedRadius = shape.radius;
}

float CircleCollider::getRadiusWithoutScale() const {
    return radius;
}

float CircleCollider::computeTightExtent() const noexcept {
    const GameObject* object = getGameObject();
    return object ? 2.0f * getRadius() : 0.0f;
}
