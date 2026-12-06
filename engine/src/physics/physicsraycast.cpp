#include "physics/physicsmanager.h"

#include "benchmark/workprobe.h"
#include "core/flatset.h"
#include "platformator/boxcollider.h"
#include "platformator/circlecollider.h"

#include <algorithm>
#include <array>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <limits>
#include <stdexcept>

namespace
{
// ============================================================================
// Ray Validation & Slab / Primitive Intersection Helpers (Zero-Allocation)
// ============================================================================

Eigen::Vector2d validateAndNormalizeRay(const Eigen::Vector2f &origin, const Eigen::Vector2f &direction,
                                        float maxDistance)
{
    if (!origin.allFinite() || !direction.allFinite() || !std::isfinite(maxDistance) || maxDistance < 0.0f)
    {
        throw std::invalid_argument("Raycast origin, direction, and non-negative maxDistance must be finite");
    }
    const float maxAbs = direction.cwiseAbs().maxCoeff();
    if (maxAbs == 0.0f || (maxAbs <= 1e-6f && direction.squaredNorm() <= 1e-12f))
    {
        throw std::invalid_argument("Raycast direction must be non-zero");
    }
    const double scale = static_cast<double>(maxAbs);
    const Eigen::Vector2d scaled(static_cast<double>(direction.x()) / scale,
                                 static_cast<double>(direction.y()) / scale);
    return scaled / std::hypot(scaled.x(), scaled.y());
}

bool clipRayToSlab(double origin, double dir, double minBound, double maxBound, double &tMin, double &tMax,
                   int axis = -1, int *outHitAxis = nullptr, double *outHitSign = nullptr) noexcept
{
    if (dir == 0.0)
    {
        return origin >= minBound && origin <= maxBound;
    }
    double t1 = (minBound - origin) / dir;
    double t2 = (maxBound - origin) / dir;
    double sign = -1.0;
    if (t1 > t2)
    {
        std::swap(t1, t2);
        sign = 1.0;
    }
    if (t1 > tMin)
    {
        tMin = t1;
        if (outHitAxis != nullptr)
        {
            *outHitAxis = axis;
        }
        if (outHitSign != nullptr)
        {
            *outHitSign = sign;
        }
    }
    if (t2 < tMax)
    {
        tMax = t2;
    }
    return tMin <= tMax;
}

bool rayIntersectsAABBInterval(const Eigen::Vector2f &origin, const Eigen::Vector2d &dir, double dLimit,
                               double minX, double maxX, double minY, double maxY, double tol,
                               double &outTMin, double &outTMax) noexcept
{
    double tMin = 0.0;
    double tMax = dLimit;
    if (!clipRayToSlab(static_cast<double>(origin.x()), dir.x(), minX - tol, maxX + tol, tMin, tMax) ||
        !clipRayToSlab(static_cast<double>(origin.y()), dir.y(), minY - tol, maxY + tol, tMin, tMax))
    {
        return false;
    }
    outTMin = tMin;
    outTMax = tMax;
    return true;
}

bool intersectCircleRay(const CircleCollider *circle, const Eigen::Vector2f &center, const Eigen::Vector2f &origin,
                        const Eigen::Vector2d &dir, double maxDist, double maxTol, double pruneLimit,
                        float &hitDistance, Eigen::Vector2f &hitPoint, Eigen::Vector2f &hitNormal) noexcept
{
    const float radius = circle->getPublishedRadius();
    if (!std::isfinite(radius) || radius <= 0.0f)
    {
        return false;
    }

    const double dirX = dir.x();
    const double dirY = dir.y();
    const double toCenterX = static_cast<double>(center.x()) - static_cast<double>(origin.x());
    const double toCenterY = static_cast<double>(center.y()) - static_cast<double>(origin.y());
    const double originDistSq = toCenterX * toCenterX + toCenterY * toCenterY;
    const double r = static_cast<double>(radius);
    const double rSq = r * r;
    if (originDistSq <= rSq)
    {
        // Origin starts inside or on the boundary of the circle: immediate hit at t = 0.
        hitDistance = 0.0f;
        hitPoint = origin;
        hitNormal = Eigen::Vector2f(static_cast<float>(-dirX), static_cast<float>(-dirY));
        return true;
    }

    const double proj = toCenterX * dirX + toCenterY * dirY;
    if (proj < 0.0)
    {
        return false;
    }
    const double perpX = toCenterX - proj * dirX;
    const double perpY = toCenterY - proj * dirY;
    const double perpSq = perpX * perpX + perpY * perpY;
    const double tangencyTol = 1e-11 * std::max({1.0, r, std::abs(toCenterX), std::abs(toCenterY)});
    const double maxPerp = r + tangencyTol;
    if (perpSq > maxPerp * maxPerp)
    {
        return false;
    }
    const double disc = std::max(0.0, rSq - perpSq);
    double tHit = std::max(0.0, proj - std::sqrt(disc));
    if (tHit > maxDist + maxTol)
    {
        return false;
    }
    tHit = std::min(tHit, maxDist);
    if (tHit > pruneLimit)
    {
        return false;
    }
    const double exactHitX = static_cast<double>(origin.x()) + tHit * dirX;
    const double exactHitY = static_cast<double>(origin.y()) + tHit * dirY;
    hitDistance = static_cast<float>(tHit);
    hitPoint = Eigen::Vector2f(static_cast<float>(exactHitX), static_cast<float>(exactHitY));
    const double nx = exactHitX - static_cast<double>(center.x());
    const double ny = exactHitY - static_cast<double>(center.y());
    const double nLen = std::hypot(nx, ny);
    hitNormal = nLen > 0.0 ? Eigen::Vector2f(static_cast<float>(nx / nLen), static_cast<float>(ny / nLen))
                           : Eigen::Vector2f(static_cast<float>(-dirX), static_cast<float>(-dirY));
    return true;
}

bool intersectBoxRay(const BoxCollider *box, const Eigen::Vector2f &center, const Eigen::Vector2f &origin,
                     const Eigen::Vector2d &dir, double maxDist, double maxTol, double pruneLimit,
                     float &hitDistance, Eigen::Vector2f &hitPoint, Eigen::Vector2f &hitNormal) noexcept
{
    const float halfW = box->getPublishedHalfWidth();
    const float halfH = box->getPublishedHalfHeight();
    if (!std::isfinite(halfW) || !std::isfinite(halfH) || halfW <= 0.0f || halfH <= 0.0f)
    {
        return false;
    }

    const Eigen::Vector2f &xAxis = box->getPublishedXAxis();
    const double cosR = static_cast<double>(xAxis.x());
    const double sinR = static_cast<double>(xAxis.y());
    const double dirX = dir.x();
    const double dirY = dir.y();
    const double relX = static_cast<double>(origin.x()) - static_cast<double>(center.x());
    const double relY = static_cast<double>(origin.y()) - static_cast<double>(center.y());
    const double ox = relX * cosR + relY * sinR;
    const double oy = -relX * sinR + relY * cosR;
    const double dHalfW = static_cast<double>(halfW);
    const double dHalfH = static_cast<double>(halfH);

    if (std::abs(ox) <= dHalfW && std::abs(oy) <= dHalfH)
    {
        // Origin starts inside or on the boundary of the OBB: immediate hit at t = 0.
        hitDistance = 0.0f;
        hitPoint = origin;
        hitNormal = Eigen::Vector2f(static_cast<float>(-dirX), static_cast<float>(-dirY));
        return true;
    }

    const double dx = dirX * cosR + dirY * sinR;
    const double dy = -dirX * sinR + dirY * cosR;
    double tMin = 0.0;
    double tMax = maxDist + maxTol;
    int hitAxis = -1;
    double hitSign = 0.0;

    if (!clipRayToSlab(ox, dx, -dHalfW, dHalfW, tMin, tMax, 0, &hitAxis, &hitSign) ||
        !clipRayToSlab(oy, dy, -dHalfH, dHalfH, tMin, tMax, 1, &hitAxis, &hitSign) || hitAxis < 0)
    {
        return false;
    }

    tMin = std::min(tMin, maxDist);
    if (tMin > pruneLimit)
    {
        return false;
    }
    hitDistance = static_cast<float>(tMin);
    hitPoint = Eigen::Vector2f(static_cast<float>(static_cast<double>(origin.x()) + tMin * dirX),
                               static_cast<float>(static_cast<double>(origin.y()) + tMin * dirY));
    const double lnx = (hitAxis == 0) ? hitSign : 0.0;
    const double lny = (hitAxis == 1) ? hitSign : 0.0;
    const double wnx = lnx * cosR - lny * sinR;
    const double wny = lnx * sinR + lny * cosR;
    const double nLen = std::hypot(wnx, wny);
    hitNormal = nLen > 0.0 ? Eigen::Vector2f(static_cast<float>(wnx / nLen), static_cast<float>(wny / nLen))
                           : Eigen::Vector2f(static_cast<float>(-dirX), static_cast<float>(-dirY));
    return true;
}

bool intersectColliderRay(Collider *collider, const Eigen::Vector2f &origin, const Eigen::Vector2d &dir,
                          float maxDistance, double limit, uint64_t collisionMask, bool includeTriggers, float cMinX,
                          float cMaxX, float cMinY, float cMaxY, platformator::RaycastHit &outHit)
{
    if (collider == nullptr || collider->isRetired())
    {
        return false;
    }
    GameObject *obj = collider->getGameObject();
    if (obj == nullptr || !obj->getActive() || obj->isRetired())
    {
        return false;
    }
    if ((collider->getCollisionGroup() & collisionMask) == 0ULL)
    {
        return false;
    }
    if (collider->getIsTrigger() && !includeTriggers)
    {
        return false;
    }

    const double aabbMinX = static_cast<double>(cMinX);
    const double aabbMaxX = static_cast<double>(cMaxX);
    const double aabbMinY = static_cast<double>(cMinY);
    const double aabbMaxY = static_cast<double>(cMaxY);

    PLATFORMATOR_WORK_ADD(raycastCandidateVisits, 1);

    const double maxCoord =
        std::max({1.0, std::abs(aabbMinX), std::abs(aabbMaxX), std::abs(aabbMinY), std::abs(aabbMaxY)});
    const double aabbTol = std::max(1e-4, 1e-6 * maxCoord);
    const double maxDist = static_cast<double>(maxDistance);
    const double dLimit = std::min(maxDist, limit);
    double unusedTMin = 0.0;
    double unusedTMax = 0.0;
    if (!rayIntersectsAABBInterval(origin, dir, dLimit, aabbMinX, aabbMaxX, aabbMinY, aabbMaxY, aabbTol, unusedTMin,
                                   unusedTMax))
    {
        return false;
    }

    const Eigen::Vector2f &center = collider->getCachedWorldPosition();
    if (!center.allFinite())
    {
        return false;
    }

    const double maxTol = maxDist > 0.0 ? 1e-8 * std::max(1.0, maxDist) : 0.0;
    float hitDistance = 0.0f;
    Eigen::Vector2f hitPoint{};
    Eigen::Vector2f hitNormal{};

    const ColliderType shape = collider->getColliderType();
    bool hit = false;
    if (shape == ColliderType::CircleCollider)
    {
        hit = intersectCircleRay(static_cast<const CircleCollider *>(collider), center, origin, dir, maxDist, maxTol,
                                 dLimit, hitDistance, hitPoint, hitNormal);
    }
    else if (shape == ColliderType::BoxCollider)
    {
        hit = intersectBoxRay(static_cast<const BoxCollider *>(collider), center, origin, dir, maxDist, maxTol,
                              dLimit, hitDistance, hitPoint, hitNormal);
    }
    if (!hit)
    {
        return false;
    }

    outHit.collider = collider;
    outHit.gameObject = obj;
    outHit.point = hitPoint;
    outHit.normal = hitNormal;
    outHit.distance = hitDistance;
    outHit.fraction = maxDistance > 0.0f ? (hitDistance / maxDistance) : 0.0f;
    return true;
}

// The endpoint tolerance can extend past the grid key limits. Keep even the
// clamped indices wide so stepping and inclusive endpoint loops cannot overflow.
inline std::int64_t clampRayCellIndex(double position, double cellSize) noexcept
{
    constexpr double minKey = std::numeric_limits<int>::min();
    constexpr double maxKey = std::numeric_limits<int>::max();
    return static_cast<std::int64_t>(std::clamp(std::floor(position / cellSize), minKey, maxKey));
}

struct RayGridSegment
{
    double ox;
    double oy;
    double dx;
    double dy;
    double tStart;
    double tEnd;
    double startX;
    double startY;
    double endX;
    double endY;
    std::int64_t startCx;
    std::int64_t startCy;
    std::int64_t endCx;
    std::int64_t endCy;
    std::int64_t maxSteps;

    double clampedEnd(double limit) const noexcept
    {
        return std::max(tStart, std::min(limit, tEnd));
    }
};

template <typename CellVisitor>
void visitRayCellsDDA(const FlatCellMap &cells, const GridCellRange &activeBounds, double cellSize,
                      const RayGridSegment &seg, const double &limit, const CellVisitor &visitCell)
{
    const int stepX = (seg.dx > 0.0) ? 1 : (seg.dx < 0.0 ? -1 : 0);
    const int stepY = (seg.dy > 0.0) ? 1 : (seg.dy < 0.0 ? -1 : 0);
    const double inf = std::numeric_limits<double>::infinity();
    double tDeltaX = inf;
    double tMaxX = inf;
    if (stepX != 0)
    {
        tDeltaX = cellSize / std::abs(seg.dx);
        const double nextX = static_cast<double>(stepX > 0 ? (seg.startCx + 1) : seg.startCx) * cellSize;
        tMaxX = std::max(seg.tStart, (nextX - seg.ox) / seg.dx);
    }
    double tDeltaY = inf;
    double tMaxY = inf;
    if (stepY != 0)
    {
        tDeltaY = cellSize / std::abs(seg.dy);
        const double nextY = static_cast<double>(stepY > 0 ? (seg.startCy + 1) : seg.startCy) * cellSize;
        tMaxY = std::max(seg.tStart, (nextY - seg.oy) / seg.dy);
    }

    const double maxAbsCoord =
        std::max({1.0, std::abs(seg.startX), std::abs(seg.startY), std::abs(seg.endX), std::abs(seg.endY)});
    const double boundaryCoordEps = std::min(std::max(1e-4, 1e-6 * maxAbsCoord), 0.25 * cellSize);
    const double tCornerEps = 1e-7 * std::max(1.0, seg.tEnd) + 1e-12;

    std::array<GridCellKey, 16> recentCells{};
    size_t recentCount = 0;
    size_t recentWrite = 0;
    const auto visitOnce = [&](std::int64_t vx, std::int64_t vy, double t0, double t1) {
        if (vx < activeBounds.minX || vx > activeBounds.maxX || vy < activeBounds.minY || vy > activeBounds.maxY)
        {
            return;
        }
        const GridCellKey key(static_cast<int>(vx), static_cast<int>(vy));
        for (size_t i = 0; i < recentCount; ++i)
        {
            if (recentCells[i] == key)
            {
                return;
            }
        }
        recentCells[recentWrite] = key;
        recentWrite = (recentWrite + 1) % recentCells.size();
        if (recentCount < recentCells.size())
        {
            ++recentCount;
        }
        if (const GridCell *cell = cells.find(key))
        {
            visitCell(*cell, t0, t1);
        }
    };

    const auto sMinCx = clampRayCellIndex(seg.startX - boundaryCoordEps, cellSize);
    const auto sMaxCx = clampRayCellIndex(seg.startX + boundaryCoordEps, cellSize);
    const auto sMinCy = clampRayCellIndex(seg.startY - boundaryCoordEps, cellSize);
    const auto sMaxCy = clampRayCellIndex(seg.startY + boundaryCoordEps, cellSize);
    for (auto bx = std::max(sMinCx, std::int64_t{activeBounds.minX}); bx <= sMaxCx && bx <= activeBounds.maxX; ++bx)
    {
        for (auto by = std::max(sMinCy, std::int64_t{activeBounds.minY}); by <= sMaxCy && by <= activeBounds.maxY; ++by)
        {
            const bool behindX = stepX != 0 && (bx - seg.startCx) * stepX < 0;
            const bool behindY = stepY != 0 && (by - seg.startCy) * stepY < 0;
            if (behindX || behindY)
            {
                visitOnce(bx, by, seg.tStart, seg.tStart);
            }
        }
    }
    const auto parallelAltCx = sMinCx == seg.startCx ? sMaxCx : sMinCx;
    const bool hasParallelAltX = (stepX == 0 && sMinCx != sMaxCx);
    const auto parallelAltCy = sMinCy == seg.startCy ? sMaxCy : sMinCy;
    const bool hasParallelAltY = (stepY == 0 && sMinCy != sMaxCy);

    auto cx = seg.startCx;
    auto cy = seg.startCy;
    double tCellEnter = seg.tStart;
    const std::int64_t stepBudget = seg.maxSteps + 4;
    for (std::int64_t step = 0; step <= stepBudget; ++step)
    {
        const double activeEnd = seg.clampedEnd(limit);
        const double tLimitEnd = activeEnd + tCornerEps;
        if (tCellEnter > tLimitEnd)
        {
            break;
        }

        const double t0 = std::clamp(tCellEnter, seg.tStart, activeEnd);
        const double t1 = std::clamp(std::min({activeEnd, tMaxX, tMaxY}), t0, activeEnd);
        visitOnce(cx, cy, t0, t1);
        if (hasParallelAltX)
        {
            visitOnce(parallelAltCx, cy, t0, t1);
        }
        if (hasParallelAltY)
        {
            visitOnce(cx, parallelAltCy, t0, t1);
        }

        const double postHitEnd = seg.clampedEnd(limit);
        const double postHitLimit = postHitEnd + tCornerEps;
        if (cx == seg.endCx && cy == seg.endCy && tMaxX > postHitLimit && tMaxY > postHitLimit)
        {
            break;
        }

        if (std::isfinite(tMaxX) && std::isfinite(tMaxY) && std::abs(tMaxX - tMaxY) <= tCornerEps)
        {
            if (std::min(tMaxX, tMaxY) > postHitLimit)
            {
                break;
            }
            const double tC0 = std::clamp(std::min(tMaxX, tMaxY), seg.tStart, postHitEnd);
            const double tC1 = std::clamp(std::max(tMaxX, tMaxY), tC0, postHitEnd);
            visitOnce(cx + stepX, cy, tC0, tC1);
            visitOnce(cx, cy + stepY, tC0, tC1);
            tCellEnter = std::max(tMaxX, tMaxY);
            tMaxX += tDeltaX;
            tMaxY += tDeltaY;
            cx += stepX;
            cy += stepY;
        }
        else if (tMaxX < tMaxY)
        {
            if (!std::isfinite(tMaxX) || tMaxX > postHitLimit)
            {
                break;
            }
            tCellEnter = tMaxX;
            tMaxX += tDeltaX;
            cx += stepX;
        }
        else
        {
            if (!std::isfinite(tMaxY) || tMaxY > postHitLimit)
            {
                break;
            }
            tCellEnter = tMaxY;
            tMaxY += tDeltaY;
            cy += stepY;
        }
    }

    const double finalEnd = seg.clampedEnd(limit);
    const double finalX = seg.ox + finalEnd * seg.dx;
    const double finalY = seg.oy + finalEnd * seg.dy;
    const auto eMinCx = std::max(clampRayCellIndex(finalX - boundaryCoordEps, cellSize), std::int64_t{activeBounds.minX});
    const auto eMaxCx = std::min(clampRayCellIndex(finalX + boundaryCoordEps, cellSize), std::int64_t{activeBounds.maxX});
    const auto eMinCy = std::max(clampRayCellIndex(finalY - boundaryCoordEps, cellSize), std::int64_t{activeBounds.minY});
    const auto eMaxCy = std::min(clampRayCellIndex(finalY + boundaryCoordEps, cellSize), std::int64_t{activeBounds.maxY});
    for (auto ex = eMinCx; ex <= eMaxCx; ++ex)
    {
        for (auto ey = eMinCy; ey <= eMaxCy; ++ey)
        {
            visitOnce(ex, ey, finalEnd, finalEnd);
        }
    }
}

template <typename CellVisitor>
void visitRayCellsFallback(const FlatCellMap &cells, double cellSize, const Eigen::Vector2f &origin,
                           const Eigen::Vector2d &dir, const double &limit, const CellVisitor &visitCell)
{
    cells.forEach([&](const GridCellKey &key, const GridCell &cell) {
        const double cMinX = static_cast<double>(key.x) * cellSize;
        const double cMaxX = static_cast<double>(key.x + 1) * cellSize;
        const double cMinY = static_cast<double>(key.y) * cellSize;
        const double cMaxY = static_cast<double>(key.y + 1) * cellSize;
        double cTEnter = 0.0;
        double cTExit = 0.0;
        if (rayIntersectsAABBInterval(origin, dir, limit, cMinX, cMaxX, cMinY, cMaxY, 1e-2, cTEnter, cTExit))
        {
            visitCell(cell, cTEnter, cTExit);
        }
    });
}

// The visitor can shorten the limit. Read it again after visiting cells so the
// nearest-hit query can prune the rest of the walk.
template <typename CellVisitor>
void visitRayCells(const Grid &grid, const Eigen::Vector2f &origin, const Eigen::Vector2d &dir,
                   const double &limit, const CellVisitor &visitCell)
{
    const GridCellRange &activeBounds = grid.getActiveCellBounds();
    const auto &cells = grid.getCells();
    if (!activeBounds.getIsValid() || cells.empty())
    {
        return;
    }

    const double cellSize = static_cast<double>(grid.getCellSize());
    const double gridMinX = static_cast<double>(activeBounds.minX) * cellSize;
    const double gridMaxX = static_cast<double>(activeBounds.maxX + 1) * cellSize;
    const double gridMinY = static_cast<double>(activeBounds.minY) * cellSize;
    const double gridMaxY = static_cast<double>(activeBounds.maxY + 1) * cellSize;

    double tStart = 0.0;
    double tEnd = 0.0;
    if (!rayIntersectsAABBInterval(origin, dir, limit, gridMinX, gridMaxX, gridMinY, gridMaxY, 1.0, tStart, tEnd))
    {
        return;
    }

    const double ox = static_cast<double>(origin.x());
    const double oy = static_cast<double>(origin.y());
    const double dx = dir.x();
    const double dy = dir.y();
    const double startX = ox + tStart * dx;
    const double startY = oy + tStart * dy;
    const double endX = ox + tEnd * dx;
    const double endY = oy + tEnd * dy;
    const auto startCx = clampRayCellIndex(startX, cellSize);
    const auto startCy = clampRayCellIndex(startY, cellSize);
    const auto endCx = clampRayCellIndex(endX, cellSize);
    const auto endCy = clampRayCellIndex(endY, cellSize);
    const std::int64_t maxSteps = std::abs(endCx - startCx) + std::abs(endCy - startCy) + 1;

    constexpr std::int64_t kMaxGridDdaSteps = 65536;
    const std::int64_t sparseStepLimit =
        std::min<std::int64_t>(kMaxGridDdaSteps, static_cast<std::int64_t>(cells.size()) * 2 + 16);
    if (maxSteps <= sparseStepLimit)
    {
        const RayGridSegment seg{ox,     oy,     dx,      dy,      tStart, tEnd,   startX,  startY,
                                 endX,   endY,   startCx, startCy, endCx,  endCy,  maxSteps};
        visitRayCellsDDA(cells, activeBounds, cellSize, seg, limit, visitCell);
        return;
    }

    visitRayCellsFallback(cells, cellSize, origin, dir, limit, visitCell);
}

struct SeenMultiCellSet
{
    std::array<const Collider *, 32> inlineEntries{};
    size_t inlineCount = 0;
    FlatPointerSet<const Collider> overflow;

    bool insert(const Collider *collider)
    {
        if (!overflow.empty())
        {
            return overflow.insert(collider);
        }
        for (size_t i = 0; i < inlineCount; ++i)
        {
            if (inlineEntries[i] == collider)
            {
                return false;
            }
        }
        if (inlineCount < inlineEntries.size())
        {
            inlineEntries[inlineCount++] = collider;
            return true;
        }
        overflow.reserve(inlineEntries.size() * 2);
        for (const Collider *existing : inlineEntries)
        {
            overflow.insert(existing);
        }
        return overflow.insert(collider);
    }
};

template <typename HitVisitor>
void visitRayHits(const Grid &grid, const Eigen::Vector2f &origin, const Eigen::Vector2d &dir, float maxDistance,
                  const double &limit, uint64_t collisionMask, bool includeTriggers, const HitVisitor &onHit)
{
    platformator::RaycastHit candidate;
    SeenMultiCellSet seenMultiCell;

    const double ox = static_cast<double>(origin.x());
    const double oy = static_cast<double>(origin.y());
    const double dx = dir.x();
    const double dy = dir.y();

    visitRayCells(grid, origin, dir, limit, [&](const GridCell &cell, double tEnter, double tExit) {
        const double tClampedEnter = std::max(0.0, tEnter);
        const double tClampedExit = std::max(tClampedEnter, std::min(limit, tExit));
        const double p0x = ox + tClampedEnter * dx;
        const double p0y = oy + tClampedEnter * dy;
        const double p1x = ox + tClampedExit * dx;
        const double p1y = oy + tClampedExit * dy;
        const float maxAbsCoord = static_cast<float>(
            std::max({1.0, std::abs(p0x), std::abs(p1x), std::abs(p0y), std::abs(p1y)}));
        const float pad = 1e-2f + 1e-5f * maxAbsCoord;
        const float segMinX = static_cast<float>(std::min(p0x, p1x)) - pad;
        const float segMaxX = static_cast<float>(std::max(p0x, p1x)) + pad;
        const float segMinY = static_cast<float>(std::min(p0y, p1y)) - pad;
        const float segMaxY = static_cast<float>(std::max(p0y, p1y)) + pad;

        cell.getAABB()->forEachOverlappingAABB(
            segMinX, segMaxX, segMinY, segMaxY,
            [&](Collider *c, float cMinX, float cMaxX, float cMinY, float cMaxY) {
                const GridCellRange &range = c->getGridCellRange();
                if ((range.minX != range.maxX || range.minY != range.maxY) && !seenMultiCell.insert(c))
                {
                    return;
                }
                if (intersectColliderRay(c, origin, dir, maxDistance, limit, collisionMask, includeTriggers, cMinX,
                                         cMaxX, cMinY, cMaxY, candidate))
                {
                    onHit(candidate);
                }
            });
    });
}

constexpr auto rayHitLess = [](const platformator::RaycastHit &left, const platformator::RaycastHit &right)
{
    if (left.distance != right.distance)
    {
        return left.distance < right.distance;
    }
    const int leftId = left.collider->getId();
    const int rightId = right.collider->getId();
    if (leftId != rightId)
    {
        return leftId < rightId;
    }
    const auto leftHandle = left.collider->getHandle();
    const auto rightHandle = right.collider->getHandle();
    if (leftHandle != rightHandle)
    {
        return leftHandle < rightHandle;
    }
    return left.collider < right.collider;
};
} // namespace

std::optional<platformator::RaycastHit> PhysicsManager::raycast(const Eigen::Vector2f &origin,
                                                                const Eigen::Vector2f &direction, float maxDistance,
                                                                uint64_t collisionMask, bool includeTriggers) const
{
    platformator::RaycastHit hit;
    if (!raycast(origin, direction, maxDistance, hit, collisionMask, includeTriggers))
    {
        return std::nullopt;
    }
    return hit;
}

bool PhysicsManager::raycast(const Eigen::Vector2f &origin, const Eigen::Vector2f &direction, float maxDistance,
                             platformator::RaycastHit &outHit, uint64_t collisionMask, bool includeTriggers) const
{
    const Eigen::Vector2d dir = validateAndNormalizeRay(origin, direction, maxDistance);

    bool hasHit = false;
    double limit = static_cast<double>(maxDistance);
    platformator::RaycastHit best;

    const auto keepClosest = [&](const platformator::RaycastHit &candidate) {
        if (hasHit && !rayHitLess(candidate, best))
        {
            return;
        }
        best = candidate;
        hasHit = true;
        // Preserve candidates whose distances could round to the same float.
        const float nextDistance = std::nextafter(best.distance, std::numeric_limits<float>::infinity());
        const double roundingLimit = 0.5 * (static_cast<double>(best.distance) + static_cast<double>(nextDistance));
        limit = std::min(static_cast<double>(maxDistance), roundingLimit);
    };
    visitRayHits(grid, origin, dir, maxDistance, limit, collisionMask, includeTriggers, keepClosest);

    if (hasHit)
    {
        outHit = best;
    }
    return hasHit;
}

std::vector<platformator::RaycastHit> PhysicsManager::raycastAll(const Eigen::Vector2f &origin,
                                                                 const Eigen::Vector2f &direction, float maxDistance,
                                                                 uint64_t collisionMask, bool includeTriggers) const
{
    const Eigen::Vector2d dir = validateAndNormalizeRay(origin, direction, maxDistance);

    std::vector<platformator::RaycastHit> hits;
    const double limit = static_cast<double>(maxDistance);
    visitRayHits(grid, origin, dir, maxDistance, limit, collisionMask, includeTriggers,
                 [&](const platformator::RaycastHit &candidate) { hits.push_back(candidate); });

    std::sort(hits.begin(), hits.end(), rayHitLess);
    assert(std::adjacent_find(hits.begin(), hits.end(), [](const auto &a, const auto &b) {
               return a.collider == b.collider;
           }) == hits.end());
    return hits;
}
