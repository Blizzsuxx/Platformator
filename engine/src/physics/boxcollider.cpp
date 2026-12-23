#include "platformator/boxcollider.h"

#include "core/inputvalidation.h"

BoxCollider::BoxCollider(GameObject* gameObject, const float width, const float height)
    : Collider(gameObject, ColliderType::BoxCollider),
      width(width),
      height(height),
      publishedHalfWidth(width * 0.5f),
      publishedHalfHeight(height * 0.5f),
      vertices(),
      xAxis(Eigen::Vector2f::UnitX()) {
    platformator_detail::positive(width, "box.width");
    platformator_detail::positive(height, "box.height");
}

BoxCollider::BoxCollider() : BoxCollider(nullptr, 1.0f, 1.0f) {}

BoxCollider::~BoxCollider() = default;

Component* BoxCollider::clone() const {
    auto cloned = std::make_unique<BoxCollider>();
    cloned->setWidth(width);
    cloned->setHeight(height);
    copyColliderSettingsTo(*cloned);
    return cloned.release();
}

const std::array<Eigen::Vector2f, 4>& BoxCollider::getVertices() const {
    return vertices;
}

float BoxCollider::getWidth() const {
    const GameObject* object = getGameObject();
    return object ? width * object->getScale().x() : width;
}

float BoxCollider::getWidthWithoutScale() const {
    return width;
}

float BoxCollider::getHeight() const {
    const GameObject* object = getGameObject();
    return object ? height * object->getScale().y() : height;
}

float BoxCollider::getHeightWithoutScale() const {
    return height;
}

void BoxCollider::setWidth(const float width) {
    platformator_detail::positive(width, "box.width");
    if (this->width == width) {
        return;
    }
    this->width = width;
    notifyShapeChanged(true);
}

void BoxCollider::setHeight(const float height) {
    platformator_detail::positive(height, "box.height");
    if (this->height == height) {
        return;
    }
    this->height = height;
    notifyShapeChanged(true);
}

float BoxCollider::computeTightExtent() const noexcept {
    const GameObject* object = getGameObject();
    if (!object) {
        return 0.0f;
    }
    PreparedShape shape;
    const auto extent = prepareShape(*object, shape);
    return 2.0f * std::max(extent.x(), extent.y());
}
