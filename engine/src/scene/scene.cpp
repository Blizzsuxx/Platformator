#include "platformator/scene.h"

#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <random>
#include <utility>

#if defined(_WIN32)
#include <fcntl.h>
#include <io.h>
#include <sys/stat.h>
#endif

#include "core/gamemanager.h"
#include "core/pathmanager.h"
#include "core/runtimeaccess.h"
#include "platformator/gameobject.h"
#include "scene/referenceserialization.h"

namespace {
// Writes to a uniquely named sibling temp file, then renames over the destination so readers never
// observe a partially written scene.
void writeFileAtomically(const std::filesystem::path& destination, const std::string& contents) {
    const auto destinationUtf8 = platformator_detail::pathToUtf8(destination);
    struct TemporaryFile {
        std::filesystem::path path;
        std::FILE* file = nullptr;

        ~TemporaryFile() {
            if (file) {
                std::fclose(file);
            }
            std::error_code ignored;
            if (!path.empty()) {
                std::filesystem::remove(path, ignored);
            }
        }
    } temporary;

    static std::atomic<uint64_t> sequence{0};
    static const uint64_t processToken = [] {
        std::random_device rd;
        return (static_cast<uint64_t>(rd()) << 32) ^ static_cast<uint64_t>(rd());
    }();
    for (unsigned attempt = 0; attempt < 16; ++attempt) {
        auto candidate = destination;
        candidate += ".tmp." + std::to_string(processToken) + "." +
                     std::to_string(sequence.fetch_add(1, std::memory_order_relaxed));
#if defined(_WIN32)
        std::FILE* file = nullptr;
        const int fd = ::_wopen(candidate.c_str(), _O_CREAT | _O_EXCL | _O_WRONLY | _O_BINARY,
                                _S_IREAD | _S_IWRITE);
        if (fd != -1) {
            file = ::_fdopen(fd, "wb");
            if (!file) {
                const int error = errno;
                ::_close(fd);
                temporary.path = std::move(candidate);
                throw std::runtime_error("Cannot open scene temporary file for '" +
                                         destinationUtf8 + "': " + std::strerror(error));
            }
        }
#else
        auto* file = std::fopen(candidate.c_str(), "wbx");
#endif
        if (file) {
            temporary.path = std::move(candidate);
            temporary.file = file;
            break;
        }
        if (errno != EEXIST) {
            throw std::runtime_error("Cannot create scene temporary file for '" + destinationUtf8 +
                                     "': " + std::strerror(errno));
        }
    }
    if (!temporary.file) {
        throw std::runtime_error("Cannot reserve scene temporary file for '" + destinationUtf8 +
                                 "'");
    }
    if (std::fwrite(contents.data(), 1, contents.size(), temporary.file) != contents.size()) {
        throw std::runtime_error("Cannot write scene temporary file for '" + destinationUtf8 + "'");
    }
    if (std::fclose(std::exchange(temporary.file, nullptr)) != 0) {
        throw std::runtime_error("Cannot close scene temporary file for '" + destinationUtf8 + "'");
    }
    std::filesystem::rename(temporary.path, destination);
    temporary.path.clear();
}
}  // namespace

Scene::Scene(std::string filepath) : filePath(std::move(filepath)) {}

Scene::~Scene() = default;

std::vector<GameObject*> Scene::loadScene() {
    auto& manager = platformator_detail::RuntimeAccess::gameManager();
    manager.assertCanMutate();
    if (!manager.isIdle()) {
        throw std::logic_error(
            "Scene::loadScene requires an idle runtime. Use Runtime::requestLoadScene in "
            "callbacks.");
    }
    manager.loadScene(*this);
    return manager.collectRootObjects();
}

void Scene::saveScene(const std::vector<GameObject*>& gameObjects) const {
    platformator_detail::RuntimeAccess::gameManager().saveScene(*this, &gameObjects);
}

std::filesystem::path Scene::writeScene(const std::vector<GameObject*>& gameObjects) const {
    platformator_detail::SceneReferenceScope references(gameObjects);
    nlohmann::json document = nlohmann::json::array();
    for (const auto* object : gameObjects) {
        document.push_back(*object);
    }
    const auto contents = document.dump(4);
    auto destination = resolvedFilePath();
    writeFileAtomically(destination, contents);
    return destination;
}

std::filesystem::path Scene::resolvedFilePath() const {
    return PathManager::getInstance().resolveScenePath(filePath);
}
