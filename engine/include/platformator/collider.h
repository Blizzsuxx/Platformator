#pragma once

#include <cstdint>
#include <vector>

#include "platformator/collisiontypes.h"
#include "platformator/gameobject.h"
#include "platformator/gridtypes.h"

class Rigidbody;
class GridCell;
class ColliderPair;
class Grid;

enum class ColliderType : uint8_t {
    // Serialized shape IDs.
    CircleCollider = 0,
    BoxCollider = 1
};

enum ColliderFlags : uint8_t {
    IS_TRIGGER = 1 << 0,
    IS_REGISTERED_IN_GRID = 1 << 1,
    HAS_NONSTATIC_RIGIDBODY = 1 << 2,
    FAT_BOUNDS_VALID = 1 << 3,
    BROADPHASE_SYNC_NEEDED = 1 << 4,
    RESPONSE_QUEUED = 1 << 5
};

class Collider : public Component {
    friend class GameObject;
    friend class PhysicsManager;
    friend class Rigidbody;
    friend class Grid;
    friend class BoxCollider;
    friend class CircleCollider;

   public:
    ~Collider() override;

    ColliderType getColliderType() const {
        return colliderType;
    }

    Rigidbody* getAttachedRigidbody() const noexcept {
        return attachedRigidbody;
    }

    float getFatMinX() const noexcept {
        return fatMinX;
    }

    float getFatMaxX() const noexcept {
        return fatMaxX;
    }

    float getFatMinY() const noexcept {
        return fatMinY;
    }

    float getFatMaxY() const noexcept {
        return fatMaxY;
    }

    float getTightMinX() const noexcept {
        return tightMinX;
    }

    float getTightMaxX() const noexcept {
        return tightMaxX;
    }

    float getTightMinY() const noexcept {
        return tightMinY;
    }

    float getTightMaxY() const noexcept {
        return tightMaxY;
    }

    bool overlapsTightBounds(float minX, float maxX, float minY, float maxY) const noexcept {
        return tightMaxX >= minX && tightMinX <= maxX && tightMaxY >= minY && tightMinY <= maxY;
    }

    bool overlapsTightBounds(const Collider& other) const noexcept {
        return overlapsTightBounds(other.tightMinX, other.tightMaxX, other.tightMinY,
                                   other.tightMaxY);
    }

    bool overlapsFatBounds(const Collider& other) const noexcept {
        return fatMaxX >= other.fatMinX && fatMinX <= other.fatMaxX && fatMaxY >= other.fatMinY &&
               fatMinY <= other.fatMaxY;
    }

    uint64_t getCollisionGroup() const {
        return collisionGroup;
    }

    void setCollisionGroup(uint64_t collisionGroup);

    uint64_t getCollisionMask() const {
        return collisionMask;
    }

    void setCollisionMask(uint64_t collisionMask);

    bool getIsTrigger() const {
        return (flags & IS_TRIGGER) != 0;
    }

    void setIsTrigger(bool isTrigger);

    const Eigen::Vector2f& getOffset() const;
    void setOffset(const Eigen::Vector2f& offset);
    Eigen::Vector2f getWorldPosition() const;

    const Eigen::Vector2f& getCachedWorldPosition() const {
        return cachedWorldPosition;
    }

    bool getIsQueuedForSync() const {
        return getIsRegisteredInPhysicsManager() &&
               (isResponseQueued() || (gridQueueIndex != INVALID_INDEX && dirty));
    }

    const GridCellRange& getGridCellRange() const {
        return gridCellRange;
    }

    bool getIsRegisteredInGrid() const {
        return (flags & IS_REGISTERED_IN_GRID) != 0;
    }

    bool getIsRegisteredInPhysicsManager() const {
        return physicsManagerIndex != INVALID_INDEX;
    }

    bool hasNonStaticRigidbody() const noexcept {
        return (flags & HAS_NONSTATIC_RIGIDBODY) != 0;
    }

   protected:
    static constexpr uint32_t INVALID_INDEX = UINT32_MAX;

    // Fills bytes 60..63 after Component so CL 1 starts aligned on cachedWorldPosition.
    uint32_t physicsManagerIndex = INVALID_INDEX;

    // Cache Line 1 (bytes 64..127): all hot broadphase & narrow-phase bounds/state.
    Eigen::Vector2f cachedWorldPosition = Eigen::Vector2f::Zero();
    float tightMinX = 0.0f;
    float tightMaxX = 0.0f;
    float tightMinY = 0.0f;
    float tightMaxY = 0.0f;
    float fatMinX = 0.0f;
    float fatMaxX = 0.0f;
    float fatMinY = 0.0f;
    float fatMaxY = 0.0f;
    Rigidbody* attachedRigidbody = nullptr;
    uint32_t gridQueueIndex = INVALID_INDEX;
    const ColliderType colliderType;
    ColliderFlags flags;
    uint8_t dirty = Geometry | ShapeOrRotation;
    uint8_t cachedCellCount = 0;
    Eigen::Vector2f offset;

    // Cache Line 2+ (bytes 128+): adjacency, cell cache, and cold filter/grid metadata.
    std::vector<ColliderPair*> adjacentPairs;
    static constexpr uint8_t MAX_CACHED_GRID_CELLS = 4;
    GridCell* cachedCells[MAX_CACHED_GRID_CELLS] = {};
    uint64_t collisionGroup;
    uint64_t collisionMask;
    GridCellRange gridCellRange;

    void setTightBounds(float minX, float maxX, float minY, float maxY) noexcept {
        tightMinX = minX;
        tightMaxX = maxX;
        tightMinY = minY;
        tightMaxY = maxY;
    }

    void invalidateFatBounds() noexcept {
        setFlag(FAT_BOUNDS_VALID, false);
        setFlag(BROADPHASE_SYNC_NEEDED, true);
    }

    void copyColliderSettingsTo(Collider& dst) const {
        dst.setOffset(offset);
        dst.setIsTrigger(getIsTrigger());
        dst.setCollisionGroup(collisionGroup);
        dst.setCollisionMask(collisionMask);
    }

    struct BoxFrame {
        float halfWidth, halfHeight;
        float c, s;
        float hxX, hxY, hyX, hyY;
    };

    // The same collider prepares and publishes a slot, so its type selects the active member.
    union PreparedShape {
        BoxFrame box;
        float radius;
    };

    void notifyShapeChanged(bool refreshInertia = true);
    virtual float computeTightExtent() const noexcept = 0;

   private:
    Collider(GameObject* gameObject, ColliderType colliderType);
    void scheduleSync();
    void scheduleShapeSync();

    bool rotationAffectsGeometry() const noexcept {
        return colliderType != ColliderType::CircleCollider || offset.x() != 0 || offset.y() != 0;
    }

    void invalidateResponse();
    GridCellRange computeCellRange(float cellSize) const;

    enum Dirty : uint8_t { Geometry = 1, Filter = 2, ShapeOrRotation = 4 };

    static int computeCellIndex(float projection, float cellSize);
    static GridCellRange computeGridCellRange(float minX, float maxX, float minY, float maxY,
                                              float cellSize);
    Eigen::Vector2f computeOffsetWorldPosition(const GameObject* object,
                                               const Eigen::Vector2f& basePosition) const noexcept;
    void markDirty(Dirty change);
    void updateAttachedRigidbody(Rigidbody* rb);

    void setFlag(ColliderFlags bit, bool enabled) noexcept {
        flags = static_cast<ColliderFlags>(enabled ? (flags | bit) : (flags & ~bit));
    }

    bool hasFlag(ColliderFlags bit) const noexcept {
        return (flags & bit) != 0;
    }

    bool isFatBoundsValid() const noexcept {
        return hasFlag(FAT_BOUNDS_VALID);
    }

    bool isBroadPhaseSyncNeeded() const noexcept {
        return hasFlag(BROADPHASE_SYNC_NEEDED);
    }

    bool isResponseQueued() const noexcept {
        return hasFlag(RESPONSE_QUEUED);
    }

    void setIsRegisteredInGrid(bool isRegisteredInGrid) noexcept {
        setFlag(IS_REGISTERED_IN_GRID, isRegisteredInGrid);
    }

    void setHasNonStaticRigidbody(bool hasNonStatic) noexcept {
        setFlag(HAS_NONSTATIC_RIGIDBODY, hasNonStatic);
    }

    struct Bounds {
        float minX, maxX, minY, maxY;
    };

    struct PreparedGeometry {
        Eigen::Vector2f center;
        PreparedShape shape;
        Bounds tight;
        bool replaceFatBounds;
        bool translationOnly;
    };

    struct PreparedStructuralGeometry {
        Bounds fat;
        GridCellRange range;
    };

    bool needsGeometryUpdate() const noexcept {
        return !getIsRegisteredInGrid() || (dirty & Geometry) || isBroadPhaseSyncNeeded();
    }

    void syncFromCache(float cellSize);
    bool tryPrepareTranslationInsideFat(PreparedGeometry& geometry) const noexcept;
    void prepareSyncFromCache(float cellSize, PreparedGeometry& geometry,
                              PreparedStructuralGeometry& structural) const;
    void publishGeometry(const PreparedGeometry& geometry,
                         const PreparedStructuralGeometry& structural) noexcept;
};

template <>
struct ComponentTypeFor<Collider> {
    static constexpr ComponentType value = ComponentType::COLLIDER;
};
