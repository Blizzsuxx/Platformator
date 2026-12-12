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

    explicit ObjectReference(int id) : pendingId(id) {}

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
            return pendingId;
        }
        auto* object = get();
        return object ? std::optional<int>(object->getId()) : std::nullopt;
    }

    void set(T* object) {
        handle = object ? object->getHandle() : platformator::ObjectHandle{};
        pendingId.reset();
        if (!handle && object && object->getId() >= 0) {
            pendingId = object->getId();
        }
    }

    void setReferencedId(int id) {
        handle = {};
        pendingId = id;
    }

    void clear() {
        handle = {};
        pendingId.reset();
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
        if (!pendingId) {
            return nullptr;
        }
        auto* target = runtime.getObjectById(*pendingId);
        if (!target) {
            return nullptr;
        }
        auto* typed =
            runtime.resolveHandle(target->getHandle(), platformator_detail::objectKind<T>());
        if (typed) {
            handle = typed->getHandle();
            pendingId.reset();
        }
        return static_cast<T*>(typed);
    }

    T* resolve(platformator::ReferenceResolver& resolver) {
        constexpr auto kind = platformator_detail::objectKind<T>();
        if (handle) {
            auto* target = static_cast<T*>(resolver.findHandle(handle, kind));
            if (target) {
                set(target);
            }
            return target;
        }
        if (!pendingId) {
            return nullptr;
        }
        if (resolver.isExternalObjectId(*pendingId)) {
            clear();
            return nullptr;
        }
        auto* target = resolver.findObject(*pendingId, kind);
        if (!target && !resolver.allowDeferredInternalReferenceError()) {
            throw std::runtime_error("Missing reference target or wrong kind for ID " +
                                     std::to_string(*pendingId));
        }
        if (target) {
            set(static_cast<T*>(target));
        }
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
    // Only unbound references use a file ID. Expired handles must never rebind by ID.
    std::optional<int> pendingId;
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
