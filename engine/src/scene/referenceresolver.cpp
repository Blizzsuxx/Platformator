#include "scene/referenceresolver.h"

#include "core/gamemanager.h"
#include "core/runtimeaccess.h"
#include "platformator/animationclip.h"
#include "platformator/audioclip.h"
#include "platformator/baseobject.h"
#include "platformator/template.h"
#include "platformator/texture.h"

namespace platformator_detail {
TextureResource* RuntimeReferenceResolver::loadTexture(const std::string& path) {
    return retain(manager.assetStore().loadTexture(path, true));
}

AudioResource* RuntimeReferenceResolver::loadAudio(const std::string& path) {
    return retain(manager.assetStore().loadAudio(path, true));
}

AnimationClipResource* RuntimeReferenceResolver::loadAnimationClip(const std::string& path) {
    return retain(manager.assetStore().loadAnimationClip(path, *this, true));
}

TemplateResource* RuntimeReferenceResolver::loadTemplate(const std::string& path) {
    return retain(manager.assetStore().loadTemplate(path, true));
}

ActiveReferenceResolver::ActiveReferenceResolver(platformator::Runtime&)
    : RuntimeReferenceResolver(RuntimeAccess::gameManager()) {}

BaseObject* ActiveReferenceResolver::findObject(int id, ObjectKind kind) {
    auto* object = manager.getObjectById(id);
    return object ? manager.resolveHandle(object->getHandle(), kind) : nullptr;
}

BaseObject* ActiveReferenceResolver::findHandle(platformator::ObjectHandle handle,
                                                ObjectKind kind) {
    return manager.resolveHandle(handle, kind);
}
}  // namespace platformator_detail
