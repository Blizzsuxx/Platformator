#include <platformator/animationclip.h>
#include <platformator/assets.h>
#include <platformator/runtime.h>
#include <platformator/texture.h>

#include <filesystem>
#include <fstream>
#include <iostream>
#include <json.hpp>
#include <stdexcept>
#include <string>

#include "assets/assetaccess.h"
#include "assets/assetrequestaliases.h"
#include "assets/assetstore.h"
#include "core/gamemanager.h"
#include "core/runtimeaccess.h"
#include "filesystem_test_support.h"
#include "test_support.h"

namespace {
using platformator_detail::AssetAccess;
using test_support::require;
namespace fs = std::filesystem;

template <class T>
concept BorrowsTemporaryFrames = requires { T{}.getFrames(); };

template <class T>
concept BorrowsTemporaryPath = requires { T{}.getFilePathView(); };

template <class T>
concept BorrowsTemporaryTexture = requires { T{}.getTexture(); };

template <class T>
concept BorrowsTemporaryAudio = requires { T{}.getAudio(); };

static_assert(!BorrowsTemporaryFrames<AnimationClip>);
static_assert(!BorrowsTemporaryPath<Texture> && !BorrowsTemporaryPath<AudioClip> &&
              !BorrowsTemporaryPath<AnimationClip> && !BorrowsTemporaryPath<Template>);
static_assert(!BorrowsTemporaryTexture<Texture> && !BorrowsTemporaryAudio<AudioClip>);

void exerciseClipTextureRebind(const fs::path& root) {
    if (!test_filesystem::supports_symlinks(root)) {
        return;
    }
    const auto textures = root / "textures";
    const auto firstAlias = textures / "rebind-first.png";
    const auto secondAlias = textures / "rebind-second.png";
    fs::copy_file(textures / "missing.png", textures / "rebind-a.png",
                  fs::copy_options::overwrite_existing);
    fs::copy_file(textures / "missing.png", textures / "rebind-b.png",
                  fs::copy_options::overwrite_existing);
    fs::remove(firstAlias);
    fs::remove(secondAlias);
    fs::create_symlink("rebind-a.png", firstAlias);
    fs::create_symlink("rebind-b.png", secondAlias);

    auto& assets = platformator_detail::RuntimeAccess::gameManager().assetStore();
    const std::string first = "assets/textures/rebind-first.png";
    const std::string second = "assets/textures/rebind-second.png";
    auto* textureA = assets.loadTexture(first);
    auto* textureB = assets.loadTexture(second);
    require(textureA->getReferenceCount() == 0 && textureB->getReferenceCount() == 0,
            "The cache aliases must have no independently retained textures");

    fs::remove(firstAlias);
    fs::remove(secondAlias);
    fs::create_symlink("rebind-b.png", firstAlias);
    fs::create_symlink("rebind-a.png", secondAlias);

    nlohmann::json document;
    {
        std::ifstream input(root / "animations/missing.animset");
        input >> document;
    }
    auto frame = document.at("frames").at(0);
    frame["textureWrapperFilePath"] = first;
    document["frames"][0] = frame;
    frame["textureWrapperFilePath"] = second;
    document["frames"].push_back(frame);

    auto clip = platformator_detail::AssetPtr(
        assets.reloadAnimationClip("assets/animations/missing.animset", document));
    const auto& frames = clip->getFrames();
    require(frames.size() == 2 &&
                AssetAccess::get(frames[0].region.texture) == textureB &&
                AssetAccess::get(frames[1].region.texture) == textureA,
            "Reload must bind both frames to their current texture targets");
    require(assets.findTexture(first) == textureB && assets.findTexture(second) == textureA &&
                textureA->getReferenceCount() == 1 && textureB->getReferenceCount() == 1,
            "Retargeted aliases must resolve to the textures owned by the replacement clip");
    clip.reset();
    require(assets.findTexture(first) == nullptr && assets.findTexture(second) == nullptr,
            "Releasing the replacement clip must release both textures and their aliases");
}
}  // namespace

int main() {
    test_support::headlessEnvironment();
    const auto root = fs::absolute("asset-runtime-fixtures");
    try {
        fs::create_directories(root / "textures");
        fs::create_directories(root / "animations");
        const auto source = fs::path(__FILE__).parent_path() / "fixtures/assets";
        fs::copy_file(source / "textures/missing.png", root / "textures/missing.png",
                      fs::copy_options::overwrite_existing);
        fs::copy_file(source / "animations/missing.animset", root / "animations/missing.animset",
                      fs::copy_options::overwrite_existing);
        AnimationClip detached({}, true, "assets/animations/detached.animset");
        auto copyOfDetached = detached;
        detached.clear();
        require(copyOfDetached && copyOfDetached.getLoop(),
                "A file path does not register an in-memory clip with a runtime");
        copyOfDetached.clear();

        Texture pending = nlohmann::json("assets/textures/missing.png").get<Texture>();
        require(!pending && pending.hasFilePath() &&
                    nlohmann::json(pending) == "assets/textures/missing.png",
                "Before runtime startup an unresolved path must round-trip without loading");
        AnimationClip retainedClip;
        AnimationClip documentClip;
        nlohmann::json documentBeforeShutdown;
        {
            RuntimeOptions options;
            options.assetRoot = root.string();
            platformator::Runtime runtime(options);
            exerciseClipTextureRebind(root);
            retainedClip = runtime.loadAnimationClip("assets/animations/missing.animset");
            const auto original = retainedClip.toDocument();
            auto replacement = original;
            replacement["frames"] = nlohmann::json::array();
            replacement["loop"] = !retainedClip.getLoop();
            auto& store = platformator_detail::RuntimeAccess::gameManager().assetStore();
            auto* cached = store.findAnimationClip("assets/animations/missing.animset");
            require(cached && cached == AssetAccess::get(retainedClip),
                    "The cache must contain the retained clip");
            bool rejected = false;
            try {
                replacement.get_to(*cached);
            } catch (const std::logic_error&) {
                rejected = true;
            }
            require(rejected && retainedClip.toDocument() == original,
                    "A rejected animation edit must preserve cached frames, loop and path");
            require(nlohmann::json(retainedClip) == "assets/animations/missing.animset",
                    "A script clip serializes its path, while the document contains frames");
            retainedClip.clear();

            Texture first = std::move(pending);
            require(first.resolve(runtime), "Pending texture must resolve");
            const auto* texture = AssetAccess::get(first);
            auto copy = first;
            auto moved = std::move(first);
            require(!first && !first.hasFilePath() && texture->getReferenceCount() == 2 &&
                        moved.getFilePathView() == texture->getFilePath(),
                    "Copy retains the asset and move transfers the binding");
            copy.clear();
            moved.setFilePath(texture->getFilePath());
            require(!moved && moved.hasFilePath() && moved.resolve(runtime),
                    "A reference can rebind using its last retained asset's own path");
            retainedClip = runtime.loadAnimationClip("assets/animations/missing.animset");
            documentBeforeShutdown = retainedClip.toDocument();
            documentClip = AnimationClip::fromDocument(documentBeforeShutdown);
            require(documentClip.getFrames().at(0).region.texture.hasFilePath(),
                    "The animation document must start with a textured frame");
        }
        require(!retainedClip && retainedClip.getFrames().empty(),
                "Runtime shutdown expires clips");
        const auto& expiredTexture = documentClip.getFrames().at(0).region.texture;
        require(!expiredTexture && nlohmann::json(expiredTexture).is_null(),
                "Runtime shutdown must expire frame textures");
        bool expiredDocumentRejected = false;
        try {
            (void)documentClip.toDocument();
        } catch (const std::logic_error&) {
            expiredDocumentRejected = true;
        }
        require(expiredDocumentRejected,
                "Saving a detached animation document with expired textures must be rejected");
        auto clearedFrame = documentClip.getFrames().at(0);
        clearedFrame.region.texture.clear();
        require(nlohmann::json(clearedFrame).at("textureWrapperFilePath") == "",
                "Explicitly clearing an expired texture must allow saving an unassigned frame");
        fs::remove_all(root);
        std::cout << "[PASS] runtime asset alias shrink and clip texture rebind\n";
        return 0;
    } catch (const std::exception& error) {
        fs::remove_all(root);
        std::cerr << error.what() << '\n';
        return 1;
    }
}
