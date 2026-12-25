#pragma once

#include <cassert>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <memory>
#include <type_traits>
#include <utility>

#include "core/slotpool.h"
#include "platformator/boxcollider.h"
#include "platformator/circlecollider.h"
#include "platformator/gameobject.h"
#include "platformator/rigidbody.h"

namespace platformator_detail {

// Runtime storage owns the four exact procedural types. Heap origins cover staged
// objects, raw attachments, and subclasses even when mixed on the same live owner.
class ProceduralStorage {
    template <typename T>
    class Pool {
        // Construction here has access to GameObject's private constructor and destructor.
        // The union and its active member are pointer-interconvertible even for virtual T.
        union Entry {
            T value;

            template <typename... Args>
            explicit Entry(Args&&... args) : value(std::forward<Args>(args)...) {}

            ~Entry() {
                value.~T();
            }
        };

        static_assert(sizeof(Entry) == sizeof(T) && alignof(Entry) == alignof(T));

        ChunkedSlotPool<Entry, 32, 256> slots;
        size_t live = 0;

       public:
        template <typename... Args>
        T* create(Args&&... args) {
            auto* entry = slots.create(std::forward<Args>(args)...);
            ++live;
            return &entry->value;
        }

        void destroy(T* object) noexcept {
            assert(live > 0);
            slots.destroy(reinterpret_cast<Entry*>(object));
            --live;
        }

        void releaseIfEmpty() noexcept {
            if (live == 0) {
                slots.clear();
            }
        }
    };

   public:
    struct Deleter {
        ProceduralStorage* storage;

        template <typename T>
        void operator()(T* ptr) const noexcept {
            storage->destroy(ptr);
        }
    };

    template <typename T>
    using Owned = std::unique_ptr<T, Deleter>;

    ProceduralStorage() = default;
    ProceduralStorage(const ProceduralStorage&) = delete;
    ProceduralStorage& operator=(const ProceduralStorage&) = delete;

    template <typename T, typename... Args>
    Owned<T> construct(Args&&... args) {
        auto* ptr = poolFor<T>().create(std::forward<Args>(args)...);
        ptr->storageOrigin = originFor<T>();
        return {ptr, Deleter{this}};
    }

    void destroy(Component* component) noexcept {
        if (!component) {
            return;
        }
        switch (component->storageOrigin) {
            case StorageOrigin::Heap:
                delete component;
                return;
            case StorageOrigin::RigidbodyPool:
                rigidbodyPool_.destroy(static_cast<Rigidbody*>(component));
                return;
            case StorageOrigin::BoxColliderPool:
                boxColliderPool_.destroy(static_cast<BoxCollider*>(component));
                return;
            case StorageOrigin::CircleColliderPool:
                circleColliderPool_.destroy(static_cast<CircleCollider*>(component));
                return;
            case StorageOrigin::GameObjectPool:
                break;
        }
        assert(false && "Invalid component storage origin");
        std::terminate();
    }

    void destroy(GameObject* object) noexcept {
        if (!object) {
            return;
        }
        for (Component* component : object->detachComponents()) {
            destroy(component);
        }
        if (object->storageOrigin == StorageOrigin::GameObjectPool) {
            gameObjectPool_.destroy(object);
            return;
        }
        assert(object->storageOrigin == StorageOrigin::Heap &&
               "Unexpected storage origin on GameObject");
        delete object;
    }

    void releaseEmptyPools() noexcept {
        gameObjectPool_.releaseIfEmpty();
        rigidbodyPool_.releaseIfEmpty();
        boxColliderPool_.releaseIfEmpty();
        circleColliderPool_.releaseIfEmpty();
    }

    static bool isHeapOwned(const BaseObject& object) noexcept {
        return object.storageOrigin == StorageOrigin::Heap;
    }

   private:
    template <typename T>
    static constexpr StorageOrigin originFor() noexcept {
        if constexpr (std::is_same_v<T, GameObject>) {
            return StorageOrigin::GameObjectPool;
        } else if constexpr (std::is_same_v<T, Rigidbody>) {
            return StorageOrigin::RigidbodyPool;
        } else if constexpr (std::is_same_v<T, BoxCollider>) {
            return StorageOrigin::BoxColliderPool;
        } else {
            static_assert(std::is_same_v<T, CircleCollider>, "Unsupported pooled type");
            return StorageOrigin::CircleColliderPool;
        }
    }

    template <typename T>
    auto& poolFor() noexcept {
        if constexpr (std::is_same_v<T, GameObject>) {
            return gameObjectPool_;
        } else if constexpr (std::is_same_v<T, Rigidbody>) {
            return rigidbodyPool_;
        } else if constexpr (std::is_same_v<T, BoxCollider>) {
            return boxColliderPool_;
        } else {
            static_assert(std::is_same_v<T, CircleCollider>, "Unsupported pooled type");
            return circleColliderPool_;
        }
    }

    Pool<GameObject> gameObjectPool_;
    Pool<Rigidbody> rigidbodyPool_;
    Pool<BoxCollider> boxColliderPool_;
    Pool<CircleCollider> circleColliderPool_;
};

}  // namespace platformator_detail
