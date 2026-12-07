#include "scene/referenceresolver.h"

#include "core/gamemanager.h"
#include "core/runtimeaccess.h"
#include "platformator/animationclip.h"
#include "platformator/audiowrapper.h"
#include "platformator/baseobject.h"
#include "platformator/template.h"
#include "platformator/texturewrapper.h"

namespace platformator_detail {
TextureWrapper* RuntimeReferenceResolver::loadTexture(const std::string& path) {
    return manager.assetStore().loadTexture(path, true);
}

AudioWrapper* RuntimeReferenceResolver::loadAudio(const std::string& path) {
    return manager.assetStore().loadAudio(path, true);
}

AnimationClip* RuntimeReferenceResolver::loadAnimationClip(const std::string& path) {
    return manager.assetStore().loadAnimationClip(path, *this, true);
}

Template* RuntimeReferenceResolver::loadTemplate(const std::string& path) {
    return manager.assetStore().loadTemplate(path, true);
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

TextureWrapper* RetainingReferenceResolver::loadTexture(const std::string& path) {
    return retainedAssets.retain(RuntimeReferenceResolver::loadTexture(path));
}

AudioWrapper* RetainingReferenceResolver::loadAudio(const std::string& path) {
    return retainedAssets.retain(RuntimeReferenceResolver::loadAudio(path));
}

AnimationClip* RetainingReferenceResolver::loadAnimationClip(const std::string& path) {
    return retainedAssets.retain(RuntimeReferenceResolver::loadAnimationClip(path));
}

Template* RetainingReferenceResolver::loadTemplate(const std::string& path) {
    return retainedAssets.retain(RuntimeReferenceResolver::loadTemplate(path));
}
}  // namespace platformator_detail
