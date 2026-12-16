#include "platformator/assets.h"
#include "scene/referenceresolver.h"

namespace platformator_detail {
template <class T>
bool AssetHandle<T>::resolve() {
    return resolve(platformator::Runtime::current());
}

template <class T>
bool AssetHandle<T>::resolve(platformator::Runtime& runtime) {
    ActiveReferenceResolver resolver(runtime);
    return resolve(resolver);
}

template class AssetHandle<TextureResource>;
template class AssetHandle<AudioResource>;
template class AssetHandle<AnimationClipResource>;
template class AssetHandle<TemplateResource>;
}  // namespace platformator_detail
