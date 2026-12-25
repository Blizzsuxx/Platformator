#pragma once

#include <array>
#include <cmath>
#include <json.hpp>

#include "platformator/collider.h"

class BoxCollider : public Collider {
   public:
    BoxCollider(GameObject* gameObject, float width, float height);
    BoxCollider();
    ~BoxCollider() override;
    Component* clone() const override;

    float getWidth() const;
    float getHeight() const;
    float getWidthWithoutScale() const;
    float getHeightWithoutScale() const;

    void setWidth(float width);
    void setHeight(float height);

    const std::array<Eigen::Vector2f, 4>& getVertices() const;

    std::array<Eigen::Vector2f, 2> getAxes() const noexcept {
        return {xAxis, getPublishedYAxis()};
    }

    float getPublishedHalfWidth() const noexcept {
        return publishedHalfWidth;
    }

    float getPublishedHalfHeight() const noexcept {
        return publishedHalfHeight;
    }

    const Eigen::Vector2f& getPublishedXAxis() const noexcept {
        return xAxis;
    }

    Eigen::Vector2f getPublishedYAxis() const noexcept {
        return Eigen::Vector2f(-xAxis.y(), xAxis.x());
    }

    Edge getFaceEdge(int axis, bool positive,
                     Eigen::Vector2f* outUnitTangent = nullptr) const noexcept {
        if (axis == 0) {
            if (positive) {
                if (outUnitTangent != nullptr) {
                    *outUnitTangent = getPublishedYAxis();
                }
                return Edge(vertices[1], vertices[2], EDGE4);
            }
            if (outUnitTangent != nullptr) {
                *outUnitTangent = -getPublishedYAxis();
            }
            return Edge(vertices[3], vertices[0], EDGE2);
        }

        if (positive) {
            if (outUnitTangent != nullptr) {
                *outUnitTangent = -xAxis;
            }
            return Edge(vertices[2], vertices[3], EDGE3);
        }
        if (outUnitTangent != nullptr) {
            *outUnitTangent = xAxis;
        }
        return Edge(vertices[0], vertices[1], EDGE1);
    }

   private:
    friend class Collider;

    float width;
    float height;
    float publishedHalfWidth;
    float publishedHalfHeight;
    std::array<Eigen::Vector2f, 4> vertices;
    Eigen::Vector2f xAxis;

    Eigen::Vector2f prepareShape(const GameObject& object, PreparedShape& shape) const noexcept {
        const Eigen::Vector2f& scale = object.getScale();
        const float halfWidth = width * scale.x() * 0.5f;
        const float halfHeight = height * scale.y() * 0.5f;
        const float c = object.getCosRotation();
        const float s = object.getSinRotation();
        const float hxX = c * halfWidth;
        const float hxY = s * halfWidth;
        const float hyX = -s * halfHeight;
        const float hyY = c * halfHeight;
        shape.box = {halfWidth, halfHeight, c, s, hxX, hxY, hyX, hyY};
        return {std::abs(hxX) + std::abs(hyX), std::abs(hxY) + std::abs(hyY)};
    }

    void publishShape(const PreparedShape& shape) noexcept {
        const auto& center = cachedWorldPosition;
        const auto& f = shape.box;
        publishedHalfWidth = f.halfWidth;
        publishedHalfHeight = f.halfHeight;
        xAxis = Eigen::Vector2f(f.c, f.s);
        // top left, top right, bottom right, bottom left
        vertices[0] = Eigen::Vector2f(center.x() - f.hxX - f.hyX, center.y() - f.hxY - f.hyY);
        vertices[1] = Eigen::Vector2f(center.x() + f.hxX - f.hyX, center.y() + f.hxY - f.hyY);
        vertices[2] = Eigen::Vector2f(center.x() + f.hxX + f.hyX, center.y() + f.hxY + f.hyY);
        vertices[3] = Eigen::Vector2f(center.x() - f.hxX + f.hyX, center.y() - f.hxY + f.hyY);
    }

    Eigen::Vector2f prepareTranslationOnly(PreparedShape& shape) const noexcept {
        const float hxX = xAxis.x() * publishedHalfWidth;
        const float hxY = xAxis.y() * publishedHalfWidth;
        const float hyX = -xAxis.y() * publishedHalfHeight;
        const float hyY = xAxis.x() * publishedHalfHeight;
        shape.box.hxX = hxX;
        shape.box.hxY = hxY;
        shape.box.hyX = hyX;
        shape.box.hyY = hyY;
        return {std::abs(hxX) + std::abs(hyX), std::abs(hxY) + std::abs(hyY)};
    }

    void publishTranslationOnly(const PreparedShape& shape) noexcept {
        const auto& center = cachedWorldPosition;
        const auto& f = shape.box;
        // top left, top right, bottom right, bottom left
        vertices[0] = Eigen::Vector2f(center.x() - f.hxX - f.hyX, center.y() - f.hxY - f.hyY);
        vertices[1] = Eigen::Vector2f(center.x() + f.hxX - f.hyX, center.y() + f.hxY - f.hyY);
        vertices[2] = Eigen::Vector2f(center.x() + f.hxX + f.hyX, center.y() + f.hxY + f.hyY);
        vertices[3] = Eigen::Vector2f(center.x() - f.hxX + f.hyX, center.y() - f.hxY + f.hyY);
    }

    float computeTightExtent() const noexcept final;
};

template <>
struct ComponentTypeFor<BoxCollider> {
    static constexpr ComponentType value = ComponentType::COLLIDER;
};

void to_json(nlohmann::json& j, const BoxCollider& boxCollider);
void from_json(const nlohmann::json& j, BoxCollider& boxCollider);
