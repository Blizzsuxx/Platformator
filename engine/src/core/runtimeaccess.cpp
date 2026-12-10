#include "core/runtimeaccess.h"

#include <stdexcept>

#include "audio/audiomanager.h"
#include "core/gamemanager.h"
#include "platformator/runtime.h"

namespace platformator_detail {
PathManager& RuntimeAccess::pathManager() {
    return *runtime().paths;
}

platformator::Runtime& RuntimeAccess::runtime() {
    return platformator::Runtime::current();
}

GameManager& RuntimeAccess::gameManager() {
    auto* active = platformator::Runtime::tryGetCurrent();
    if (active == nullptr || active->gameManager == nullptr) {
        throw std::logic_error("Platformator runtime is not active.");
    }

    return active->getGameManager();
}

PhysicsManager* RuntimeAccess::physicsManager() {
    return gameManager().getPhysicsManager();
}

SDLWindow* RuntimeAccess::window() {
    return gameManager().getWindow();
}

AudioManager* RuntimeAccess::audioManager() {
    return gameManager().getAudioManager();
}

void RuntimeAccess::runWithOwnerService(
    platformator::Runtime& runtime, const std::function<bool(SDLWindow&)>& ownerThreadService,
    const std::function<void(std::uint64_t)>& afterSimulationStep) {
    if (!ownerThreadService) {
        throw std::invalid_argument("owner-thread Runtime service callback is required");
    }
    if (runtime.smokeStepLimit != 0) {
        throw std::logic_error(
            "owner-thread Runtime services cannot be combined with smoke-step mode");
    }
    runtime.getGameManager().loop(ownerThreadService, afterSimulationStep);
}

void RuntimeAccess::freeTexture(TextureWrapper* textureWrapper) {
    gameManager().assetStore().freeTexture(textureWrapper);
}

void RuntimeAccess::freeAudio(AudioWrapper* audioWrapper) {
    gameManager().assetStore().freeAudio(audioWrapper);
}

void RuntimeAccess::freeAnimationClip(AnimationClip* animationClip) {
    gameManager().assetStore().freeAnimationClip(animationClip);
}

void RuntimeAccess::freeTemplate(Template* tpl) {
    gameManager().assetStore().freeTemplate(tpl);
}
}  // namespace platformator_detail
