#pragma once

#include <cstdint>
#include <functional>

class AudioManager;
class GameManager;
class PhysicsManager;
class SDLWindow;
class PathManager;

namespace platformator {
class Runtime;
}

namespace platformator_detail {
class AssetStore;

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
    static AssetStore& assetStore();
};
}  // namespace platformator_detail
