#pragma once

#include <algorithm>
#include <cmath>

namespace platformator_detail
{
struct ContactMaterial
{
    float friction;
    float restitution;
};

inline ContactMaterial mixContactMaterial(float frictionA, float frictionB, float restitutionA,
                                          float restitutionB) noexcept
{
    return {frictionA == frictionB ? frictionA : std::sqrt(frictionA * frictionB),
            std::max(restitutionA, restitutionB)};
}

struct ContactLeverArm
{
    float normal;
    float tangent;
};

inline ContactLeverArm projectContactOffset(float x, float y, float normalX, float normalY) noexcept
{
    return {x * normalY - y * normalX, x * normalX + y * normalY};
}

inline float relativeLinearNormalVelocity(float vxA, float vyA, float vxB, float vyB,
                                          float normalX, float normalY) noexcept
{
    return (vxB - vxA) * normalX + (vyB - vyA) * normalY;
}

inline float contactPointNormalVelocity(float linear, float angularA, float angularB,
                                        float normalArmA, float normalArmB) noexcept
{
    return linear + angularB * normalArmB - angularA * normalArmA;
}
} // namespace platformator_detail
