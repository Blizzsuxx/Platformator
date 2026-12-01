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

    for (Collider *collider : collidersToSync)
    {
        if (isColliderInactiveForCell(collider))
        {
            continue;
        }

        aabb.repair(collider);
    }
    collidersToSync.clear();

    if (!collidersToAdd.empty())
    {
        std::erase_if(collidersToAdd, [](const Collider *collider) { return isColliderInactiveForCell(collider); });
        aabb.addBatch(collidersToAdd);
        collidersToAdd.clear();
    }

    clearQueuedForOperations();
}
