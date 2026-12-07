#pragma once

#include <stdexcept>
#include <unordered_set>
#include <vector>

#include "platformator/baseobject.h"

class GameObject;

namespace platformator_detail {
inline void validateSceneDepth(size_t depth) {
    if (depth > 256) {
        throw std::invalid_argument("Scene object hierarchy exceeds maximum nesting depth");
    }
}

class SceneReferenceScope {
   public:
    explicit SceneReferenceScope(const std::vector<GameObject*>& roots);
    ~SceneReferenceScope();
    SceneReferenceScope(const SceneReferenceScope&) = delete;
    SceneReferenceScope& operator=(const SceneReferenceScope&) = delete;

   private:
    void add(const GameObject& object, size_t depth);
    std::unordered_set<const BaseObject*> objects;
    const std::unordered_set<const BaseObject*>* previous;
};
}  // namespace platformator_detail
