#include "physics/broadphase/gridcell.h"

GridCell::GridCell(GridCellKey key, Grid *owner)
    : aabb(owner), key(key), queuedForEmpty(false), queuedForOperations(false), collidersToAdd(), collidersToRemove(), collidersToSync()
{
}

GridCell::~GridCell() = default;

namespace
{
inline bool isColliderInactiveForCell(const Collider *collider) noexcept
{
    return collider == nullptr || collider->getIsQueuedForRemove() || collider->isRetired() ||
           !collider->getIsOwnerActive();
}
} // namespace

void GridCell::flushPendingOperations()
{
    aabb.beginDeltaBatch();
    struct EndDeltaBatch
    {
        AABB &aabb;
        ~EndDeltaBatch() { aabb.endDeltaBatch(); }
    } endDeltaBatch{aabb};
    if (!collidersToRemove.empty())
    {
        aabb.removeBatch(collidersToRemove);
        collidersToRemove.clear();
    }

    if (!collidersToSync.empty())
    {
        for (Collider *collider : collidersToSync)
        {
            if (isColliderInactiveForCell(collider))
            {
                continue;
            }

            aabb.repair(collider);
        }
        collidersToSync.clear();
    }

    if (!collidersToAdd.empty())
    {
        std::erase_if(collidersToAdd, [this](const Collider *collider) {
            if (isColliderInactiveForCell(collider) || !collider->getIsRegisteredInGrid())
                return true;
            const auto &range = collider->getGridCellRange();
            return key.x < range.minX || key.x > range.maxX || key.y < range.minY || key.y > range.maxY;
        });
        aabb.addBatch(collidersToAdd);
        collidersToAdd.clear();
    }

    clearQueuedForOperations();
}
