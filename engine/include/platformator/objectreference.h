#pragma once

#include <cassert>
#include <cstdint>
#include <json.hpp>
#include <limits>
#include <optional>
#include <stdexcept>
#include <type_traits>

#include "platformator/baseobject.h"
#include "platformator/referenceresolver.h"
#include "platformator/runtime.h"

namespace platformator_detail {
void validateSceneReference(const BaseObject* object);
}

template <typename T>
class ObjectReference {
    static_assert(std::is_base_of_v<BaseObject, T>);

   public:
    ObjectReference() = default;

    explicit ObjectReference(T* object) {
        set(object);
    }

    explicit ObjectReference(int id) : objectId(id) {}

    platformator::ObjectHandle getHandle() const {
        return handle;
    }

    T* get() const {
        auto* runtime = platformator::Runtime::tryGetCurrent();
        return runtime ? static_cast<T*>(
                             runtime->resolveHandle(handle, platformator_detail::objectKind<T>()))
                       : nullptr;
    }

    std::optional<int> getReferencedId() const {
        if (!handle) {
            return objectId;
        }
        auto* object = get();
        return object ? std::optional<int>(object->getId()) : std::nullopt;
    }

    void set(T* object) {
        handle = object ? object->getHandle() : platformator::ObjectHandle{};
        objectId =
            (object && object->getId() >= 0) ? std::optional<int>(object->getId()) : std::nullopt;
    }

    void setReferencedId(int id) {
        handle = {};
        objectId = id;
    }

    void clear() {
        handle = {};
        objectId.reset();
    }

    T* resolve() {
        auto* runtime = platformator::Runtime::tryGetCurrent();
        return runtime ? resolve(*runtime) : nullptr;
    }

    T* resolve(platformator::Runtime& runtime) {
        if (handle) {
            return static_cast<T*>(
                runtime.resolveHandle(handle, platformator_detail::objectKind<T>()));
        }
        if (!objectId) {
            return nullptr;
        }
        auto* target = runtime.getObjectById(*objectId);
        if (!target) {
            return nullptr;
        }
        auto* typed =
            runtime.resolveHandle(target->getHandle(), platformator_detail::objectKind<T>());
        if (typed) {
            handle = typed->getHandle();
        }
        return static_cast<T*>(typed);
    }

    T* resolve(platformator::ReferenceResolver& resolver) {
        if (!handle && !objectId) {
            return nullptr;
        }
        if (!handle && resolver.isExternalObjectId(*objectId)) {
            clear();
            return nullptr;
        }
        auto* target = handle
                           ? resolver.findHandle(handle, platformator_detail::objectKind<T>())
                           : resolver.findObject(*objectId, platformator_detail::objectKind<T>());
        if (!target) {
            if (handle) {
                return nullptr;
            }
            if (resolver.allowDeferredInternalReferenceError()) {
                return nullptr;
            }
            throw std::runtime_error("Missing reference target or wrong kind for ID " +
                                     std::to_string(*objectId));
        }
        handle = target->getHandle();
        objectId = target->getId();
        return static_cast<T*>(target);
    }

    T& operator*() const {
        auto* object = get();
        assert(object);
        return *object;
    }

    T* operator->() const {
        auto* object = get();
        assert(object);
        return object;
    }

    explicit operator bool() const {
        return get() != nullptr;
    }

   private:
    platformator::ObjectHandle handle;
    std::optional<int> objectId;
};

template <typename T>
void to_json(nlohmann::json& j, const ObjectReference<T>& reference) {
    if (auto* object = reference.get()) {
        platformator_detail::validateSceneReference(object);
        j = object->getId();
    } else {
        if (!reference.getHandle() && reference.getReferencedId()) {
            throw std::runtime_error(
                "Cannot serialize an unbound object reference; resolve its file ID first");
        }
        j = nullptr;
    }
}

template <typename T>
void from_json(const nlohmann::json& j, ObjectReference<T>& reference) {
    if (j.is_null()) {
        reference.clear();
        return;
    }
    if (!j.is_number_integer()) {
        throw std::invalid_argument("ObjectReference ID must be an integer or null");
    }
    int id = 0;
    if (j.is_number_unsigned()) {
        const auto raw = j.get<uint64_t>();
        if (raw > static_cast<uint64_t>(std::numeric_limits<int>::max())) {
            throw std::invalid_argument("ObjectReference ID is out of int range");
        }
        id = static_cast<int>(raw);
    } else {
        const auto raw = j.get<int64_t>();
        if (raw < std::numeric_limits<int>::min() || raw > std::numeric_limits<int>::max()) {
            throw std::invalid_argument("ObjectReference ID is out of int range");
        }
        id = static_cast<int>(raw);
    }
    reference.setReferencedId(id);
}
