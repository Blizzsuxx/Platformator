#pragma once

#include <stdexcept>

#include "platformator/objecthandle.h"

namespace platformator_detail {
class ObjectRegistry;
class ProceduralStorage;
enum class StorageOrigin : uint8_t {
    Heap,
    GameObjectPool,
    RigidbodyPool,
    BoxColliderPool,
    CircleColliderPool,
};
}
enum class ObjectLifecycle : uint8_t { Staged, Live, PendingRetire };

class BaseObject {
    friend class platformator_detail::ObjectRegistry;
    friend class platformator_detail::ProceduralStorage;

   protected:
    BaseObject() = default;
    ~BaseObject() = default;

   public:
    BaseObject(const BaseObject&) = delete;
    BaseObject& operator=(const BaseObject&) = delete;

    platformator::ObjectHandle getHandle() const {
        return handle;
    }

    ObjectLifecycle getLifecycle() const {
        return lifecycle;
    }

    bool isRetired() const {
        return lifecycle == ObjectLifecycle::PendingRetire;
    }

    int getId() const {
        return id;
    }

    void setId(int value) {
        if (handle) {
            throw std::logic_error("Registered IDs cannot be changed");
        }
        if (value < 0) {
            throw std::invalid_argument("File IDs must be nonnegative");
        }
        id = value;
    }

   protected:
    int id = -1;

   private:
    platformator::ObjectHandle handle;
    ObjectLifecycle lifecycle = ObjectLifecycle::Staged;
    platformator_detail::StorageOrigin storageOrigin = platformator_detail::StorageOrigin::Heap;
};
