#pragma once

#include <Eigen/Dense>
#include <cstdint>
#include <vector>

#include "platformator/collisiontypes.h"

class Grid;

namespace physics_raycast {
bool raycastClosest(const Grid& grid, const Eigen::Vector2f& origin,
                    const Eigen::Vector2f& direction, float maxDistance,
                    platformator::RaycastHit& outHit, uint64_t collisionMask, bool includeTriggers);

std::vector<platformator::RaycastHit> raycastAll(const Grid& grid, const Eigen::Vector2f& origin,
                                                 const Eigen::Vector2f& direction,
                                                 float maxDistance, uint64_t collisionMask,
                                                 bool includeTriggers);
}  // namespace physics_raycast
