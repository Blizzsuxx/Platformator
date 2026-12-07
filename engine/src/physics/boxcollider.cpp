#include "platformator/boxcollider.h"

#include "core/inputvalidation.h"


BoxCollider::BoxCollider(GameObject *gameObject, const float width, const float height)
    : Collider(gameObject, ComponentType::COLLIDER, ColliderType::BoxCollider), width(width), height(height),
      publishedHalfWidth(width * 0.5f), publishedHalfHeight(height * 0.5f), vertices(),
      xAxis(Eigen::Vector2f::UnitX())
{
    platformator_detail::positive(width, "box.width");
    platformator_detail::positive(height, "box.height");
}

BoxCollider::BoxCollider()
    : Collider(ComponentType::COLLIDER, ColliderType::BoxCollider), width(1.0f), height(1.0f),
      publishedHalfWidth(0.5f), publishedHalfHeight(0.5f), vertices(),
      xAxis(Eigen::Vector2f::UnitX())
{
}

BoxCollider::~BoxCollider() = default;

Component *BoxCollider::clone() const
{
    auto cloned = std::make_unique<BoxCollider>();
    cloned->setWidth(width);
    cloned->setHeight(height);
    copyColliderSettingsTo(*cloned);
    return cloned.release();
}

const std::array<Eigen::Vector2f, 4> &BoxCollider::getVertices() const
{
    return vertices;
}

float BoxCollider::getWidth() const
{
    const GameObject *object = getGameObject();
    return object ? width * object->getScale().x() : width;
}

float BoxCollider::getWidthWithoutScale() const
{
    return width;
}

float BoxCollider::getHeight() const
{
    const GameObject *object = getGameObject();
    return object ? height * object->getScale().y() : height;
}

float BoxCollider::getHeightWithoutScale() const
{
    return height;
}

void BoxCollider::setWidth(const float width)
{
    platformator_detail::positive(width, "box.width");
    if (this->width == width)
        return;
    this->width = width;
    notifyShapeChanged();
}

void BoxCollider::setHeight(const float height)
{
    platformator_detail::positive(height, "box.height");
    if (this->height == height)
        return;
    this->height = height;
    notifyShapeChanged();
}

namespace
{
struct RotatedBoxFrame
{
    float halfWidth;
    float halfHeight;
    float c;
    float s;
    float hxX;
    float hxY;
    float hyX;
    float hyY;
    float extentX;
    float extentY;
};

RotatedBoxFrame computeRotatedBoxFrame(const GameObject &object, float width, float height) noexcept
{
    const Eigen::Vector2f &scale = object.getScale();
    const float halfWidth = width * scale.x() * 0.5f;
    const float halfHeight = height * scale.y() * 0.5f;
    const float c = object.getCosRotation();
    const float s = object.getSinRotation();
    const float hxX = c * halfWidth;
    const float hxY = s * halfWidth;
    const float hyX = -s * halfHeight;
    const float hyY = c * halfHeight;
    return {halfWidth, halfHeight, c, s, hxX, hxY, hyX, hyY, std::abs(hxX) + std::abs(hyX),
            std::abs(hxY) + std::abs(hyY)};
}
} // namespace

GridCellRange BoxCollider::updateColliderGeometry(const Eigen::Vector2f &center, float cellSize)
{
    const RotatedBoxFrame f = computeRotatedBoxFrame(*getGameObject(), width, height);
    const GridCellRange nextRange = publishTightBounds(center.x() - f.extentX, center.x() + f.extentX,
                                                       center.y() - f.extentY, center.y() + f.extentY, cellSize);

    publishedHalfWidth = f.halfWidth;
    publishedHalfHeight = f.halfHeight;
    xAxis = Eigen::Vector2f(f.c, f.s);
    // top left, top right, bottom right, bottom left
    vertices[0] = Eigen::Vector2f(center.x() - f.hxX - f.hyX, center.y() - f.hxY - f.hyY);
    vertices[1] = Eigen::Vector2f(center.x() + f.hxX - f.hyX, center.y() + f.hxY - f.hyY);
    vertices[2] = Eigen::Vector2f(center.x() + f.hxX + f.hyX, center.y() + f.hxY + f.hyY);
    vertices[3] = Eigen::Vector2f(center.x() - f.hxX + f.hyX, center.y() - f.hxY + f.hyY);
    return nextRange;
}

float BoxCollider::computeTightExtent() const noexcept
{
    const GameObject *object = getGameObject();
    if (object == nullptr)
    {
        return 0.0f;
    }
    const RotatedBoxFrame f = computeRotatedBoxFrame(*object, width, height);
    return 2.0f * std::max(f.extentX, f.extentY);
}
