#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>

#include "core/flathash.h"
#include "platformator/collider.h"

class LocalSortArray;

namespace platformator_detail {
struct CanonicalColliderPairKey {
    Collider* a = nullptr;
    Collider* b = nullptr;

    constexpr CanonicalColliderPairKey() noexcept = default;

    constexpr CanonicalColliderPairKey(Collider* first, Collider* second) noexcept
        : a(first), b(second) {
        if (std::less<const Collider*>{}(second, first)) {
            a = second;
            b = first;
        }
    }

    bool operator==(const CanonicalColliderPairKey&) const noexcept = default;

    struct IsEmpty {
        bool operator()(const CanonicalColliderPairKey& pair) const noexcept {
            return pair.a == nullptr;
        }
    };

    struct Hash {
        size_t operator()(const CanonicalColliderPairKey& pair) const noexcept {
            return hashPointerPair(pair.a, pair.b);
        }
    };
};

class ProjectionProxy {
   public:
    static constexpr uint8_t INVALID_CHUNK_INDEX = 0xFFu;

    constexpr explicit ProjectionProxy(uint8_t byteOffsetToCollider) noexcept
        : chunk(nullptr),
          chunkIndex(INVALID_CHUNK_INDEX),
          byteOffsetToCollider(byteOffsetToCollider) {}

    ProjectionProxy(const ProjectionProxy&) = delete;
    ProjectionProxy& operator=(const ProjectionProxy&) = delete;
    ProjectionProxy(ProjectionProxy&&) = delete;
    ProjectionProxy& operator=(ProjectionProxy&&) = delete;

    LocalSortArray* getChunk() const noexcept {
        return chunk;
    }

    size_t getChunkIndex() const noexcept {
        return chunkIndex == INVALID_CHUNK_INDEX ? SIZE_MAX : static_cast<size_t>(chunkIndex);
    }

    Collider* getCollider() const noexcept {
        Collider* collider = nullptr;
        std::memcpy(&collider, reinterpret_cast<const std::byte*>(this) - byteOffsetToCollider,
                    sizeof(collider));
        return collider;
    }

   private:
    friend class ::LocalSortArray;

    void setChunkLocation(LocalSortArray* newChunk, size_t index) noexcept {
        chunk = newChunk;
        chunkIndex = newChunk ? static_cast<uint8_t>(index) : INVALID_CHUNK_INDEX;
    }

    void setChunkIndex(size_t index) noexcept {
        chunkIndex = static_cast<uint8_t>(index);
    }

    LocalSortArray* chunk = nullptr;
    uint8_t chunkIndex = INVALID_CHUNK_INDEX;
    uint8_t byteOffsetToCollider = 0;
};

struct ProjectionEndpoint {
    ProjectionProxy* proxy;
    float position;
    bool maximum;

    bool operator<(const ProjectionEndpoint& other) const noexcept {
        if (position != other.position) {
            return position < other.position;
        }
        if (maximum != other.maximum) {
            return !maximum;
        }

        const Collider* collider = proxy->getCollider();
        const Collider* otherCollider = other.proxy->getCollider();
        const uint32_t slot = collider->getHandle().slot;
        const uint32_t otherSlot = otherCollider->getHandle().slot;
        if (slot != otherSlot) {
            return slot < otherSlot;
        }
        return std::less<const Collider*>{}(collider, otherCollider);
    }
};

struct ProjectionAxisBinding {
    ProjectionProxy minProxy;
    ProjectionProxy maxProxy;

    constexpr ProjectionAxisBinding(uint8_t minOffset, uint8_t maxOffset) noexcept
        : minProxy(minOffset), maxProxy(maxOffset) {}

    ProjectionAxisBinding(const ProjectionAxisBinding&) = delete;
    ProjectionAxisBinding& operator=(const ProjectionAxisBinding&) = delete;
    ProjectionAxisBinding(ProjectionAxisBinding&&) = delete;
    ProjectionAxisBinding& operator=(ProjectionAxisBinding&&) = delete;
};

static_assert(sizeof(ProjectionProxy) == 16, "ProjectionProxy must stay 16 bytes");
static_assert(sizeof(ProjectionAxisBinding) == 32, "ProjectionAxisBinding must stay 32 bytes");
}  // namespace platformator_detail
