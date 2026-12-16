#pragma once

#include <string>

#include "platformator/objecthandle.h"

namespace platformator_detail {
class TextureResource;
class AudioResource;
struct AnimationClipResource;
class TemplateResource;
}  // namespace platformator_detail

namespace platformator {
class ReferenceResolver {
   public:
    virtual ~ReferenceResolver() = default;
    virtual BaseObject* findObject(int id, platformator_detail::ObjectKind kind) = 0;
    virtual BaseObject* findHandle(ObjectHandle handle, platformator_detail::ObjectKind kind) = 0;
    virtual platformator_detail::TextureResource* loadTexture(const std::string& path) = 0;
    virtual platformator_detail::AudioResource* loadAudio(const std::string& path) = 0;
    virtual platformator_detail::AnimationClipResource* loadAnimationClip(
        const std::string& path) = 0;
    virtual platformator_detail::TemplateResource* loadTemplate(const std::string& path) = 0;

    virtual bool allowDeferredTemplate(const std::string&) {
        return false;
    }

    virtual bool allowDeferredInternalReferenceError() const {
        return false;
    }

    virtual bool isExternalObjectId(int) const {
        return false;
    }
};
}  // namespace platformator
