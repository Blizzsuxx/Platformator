#pragma once

#include <algorithm>
#include <cmath>

namespace platformator_detail {
struct ContactMaterial {
    float friction;
    float restitution;
};

inline ContactMaterial mixContactMaterial(float frictionA, float frictionB, float restitutionA,
                                          float restitutionB) noexcept {
    return {frictionA == frictionB ? frictionA : std::sqrt(frictionA) * std::sqrt(frictionB),
            std::max(restitutionA, restitutionB)};
}

struct ContactLeverArm {
    float normal;
    float tangent;
};

inline ContactLeverArm projectContactOffset(float x, float y, float normalX,
                                            float normalY) noexcept {
    return {x * normalY - y * normalX, x * normalX + y * normalY};
}

inline float relativeLinearNormalVelocity(float vxA, float vyA, float vxB, float vyB, float normalX,
                                          float normalY) noexcept {
    return (vxB - vxA) * normalX + (vyB - vyA) * normalY;
}

inline float contactPointNormalVelocity(float linear, float angularA, float angularB,
                                        float normalArmA, float normalArmB) noexcept {
    return linear + angularB * normalArmB - angularA * normalArmA;
}

struct PredictedContactVelocity {
    float dvN;
    float wA;
    float wB;
};

template <typename BodyStateT, typename BodyForceT>
inline PredictedContactVelocity predictContactVelocity(const BodyStateT& bA, const BodyForceT& fA,
                                                       const BodyStateT& bB, const BodyForceT& fB,
                                                       float normalX, float normalY,
                                                       float h) noexcept {
    float vAx = bA.vx;
    float vAy = bA.vy;
    float wA = bA.w;
    float vBx = bB.vx;
    float vBy = bB.vy;
    float wB = bB.w;
    if (h > 0.0f) {
        vAx += fA.accelX * h;
        vAy += fA.accelY * h;
        wA += fA.angAccel * h;
        vBx += fB.accelX * h;
        vBy += fB.accelY * h;
        wB += fB.angAccel * h;
    }
    return {relativeLinearNormalVelocity(vAx, vAy, vBx, vBy, normalX, normalY), wA, wB};
}
}  // namespace platformator_detail
