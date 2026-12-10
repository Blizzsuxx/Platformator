#pragma once

#include <cstdint>
#include <functional>

struct AnimationClip;
class AudioManager;
class AudioWrapper;
class GameManager;
class PhysicsManager;
class SDLWindow;
class Template;
class TextureWrapper;
class PathManager;

namespace platformator {
class Runtime;
}

namespace platformator_detail {
class RuntimeAccess {
   public:
    static platformator::Runtime& runtime();
    static PathManager& pathManager();
    static GameManager& gameManager();
    static PhysicsManager* physicsManager();
    static SDLWindow* window();
    static AudioManager* audioManager();
    // The session service runs on the owner thread and reports steps after mutation commit.
    static void runWithOwnerService(
        platformator::Runtime& runtime, const std::function<bool(SDLWindow&)>& ownerThreadService,
        const std::function<void(std::uint64_t)>& afterSimulationStep);
    static void freeTexture(TextureWrapper* textureWrapper);
    static void freeAudio(AudioWrapper* audioWrapper);
    static void freeAnimationClip(AnimationClip* animationClip);
    static void freeTemplate(Template* tpl);
};
}  // namespace platformator_detail
