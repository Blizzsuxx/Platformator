#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>

#include "core/flathash.h"
#include "platformator/collider.h"

class LocalSortArray;

namespace platformator_detail
{
struct CanonicalColliderPairKey
{
    Collider *a = nullptr;
    Collider *b = nullptr;

    constexpr CanonicalColliderPairKey() noexcept = default;
    constexpr CanonicalColliderPairKey(Collider *first, Collider *second) noexcept
        : a(first <= second ? first : second), b(first <= second ? second : first)
    {
    }

    bool operator==(const CanonicalColliderPairKey &) const noexcept = default;

    struct IsEmpty
    {
        bool operator()(const CanonicalColliderPairKey &pair) const noexcept
        {
            return pair.a == nullptr;
        }
    };

    struct Hash
    {
        size_t operator()(const CanonicalColliderPairKey &pair) const noexcept
        {
            return hashPointerPair(pair.a, pair.b);
        }
    };
};

class ProjectionProxy
{
  public:
    static constexpr uint8_t INVALID_CHUNK_INDEX = 0xFFu;

    explicit ProjectionProxy(Collider *collider) noexcept : collider(collider)
    {
    }

    LocalSortArray *getChunk() const noexcept
    {
        return chunk;
    }
    size_t getChunkIndex() const noexcept
    {
        return chunkIndex == INVALID_CHUNK_INDEX ? SIZE_MAX : static_cast<size_t>(chunkIndex);
    }

    Collider *getCollider() const noexcept
    {
        return collider;
    }
  private:
    friend class ::LocalSortArray;

    void setChunkLocation(LocalSortArray *newChunk, size_t index) noexcept
    {
        chunk = newChunk;
        chunkIndex = newChunk ? static_cast<uint8_t>(index) : INVALID_CHUNK_INDEX;
    }
    void setChunkIndex(size_t index) noexcept
    {
        chunkIndex = static_cast<uint8_t>(index);
    }

    Collider *collider;
    LocalSortArray *chunk = nullptr;
    uint8_t chunkIndex = INVALID_CHUNK_INDEX;
};

struct ProjectionEndpoint
{
    ProjectionProxy *proxy;
    float position;
    bool maximum;

    bool operator<(const ProjectionEndpoint &other) const noexcept
    {
        if (position != other.position)
        {
            return position < other.position;
        }
        if (maximum != other.maximum)
        {
            return !maximum;
        }

        const Collider *collider = proxy->getCollider();
        const Collider *otherCollider = other.proxy->getCollider();
        const uint32_t slot = collider->getHandle().slot;
        const uint32_t otherSlot = otherCollider->getHandle().slot;
        if (slot != otherSlot)
        {
            return slot < otherSlot;
        }
        return std::less<const Collider *>{}(collider, otherCollider);
    }
};

struct ProjectionAxisBinding
{
    ProjectionProxy minProxy;
    ProjectionProxy maxProxy;

    explicit ProjectionAxisBinding(Collider *collider) noexcept : minProxy(collider), maxProxy(collider)
    {
    }
};
} // namespace platformator_detail
