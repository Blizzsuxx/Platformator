#pragma once

#include <cassert>
#include <cstddef>
#include <json.hpp>
#include <memory>
#include <utility>
#include <vector>

#include "platformator/referenceresolver.h"

class Animator;
class BoxCollider;
class CircleCollider;
class Component;
class Rigidbody;

void deserialize(const nlohmann::json&, Animator&, platformator::ReferenceResolver&);
void deserialize(const nlohmann::json&, platformator_detail::AnimationClipResource&,
                 platformator::ReferenceResolver&);

namespace platformator_detail {
template <typename T>
struct PreallocatedPool {
    std::vector<T> items;
    size_t next = 0;

    T take() {
        assert(next < items.size());
        return std::move(items.at(next++));
    }
};

struct PreallocatedComponents {
    PreallocatedPool<std::unique_ptr<Rigidbody>> rigidbodies;
    PreallocatedPool<std::unique_ptr<BoxCollider>> boxColliders;
    PreallocatedPool<std::unique_ptr<CircleCollider>> circleColliders;

    PreallocatedComponents(size_t rigidbodyCount, size_t boxColliderCount,
                           size_t circleColliderCount);
    ~PreallocatedComponents();
    PreallocatedComponents(const PreallocatedComponents&) = delete;
    PreallocatedComponents& operator=(const PreallocatedComponents&) = delete;
};

std::unique_ptr<Component> deserializeComponent(
    const nlohmann::json&, platformator::ReferenceResolver&,
    PreallocatedComponents* preallocated = nullptr);
}  // namespace platformator_detail
