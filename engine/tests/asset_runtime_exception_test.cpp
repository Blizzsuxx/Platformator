#include "assets/assetrequestaliases.h"
#include "assets/assetstore.h"
#include "core/gamemanager.h"
#include "core/runtimeaccess.h"
#include "filesystem_test_support.h"
#include "test_support.h"
#include <json.hpp>
#include <platformator/animationclip.h>
#include <platformator/assetreference.h>
#include <platformator/runtime.h>
#include <platformator/texturewrapper.h>

#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>

namespace
{
using test_support::require;
namespace fs = std::filesystem;

void exerciseAliasTableShrink()
{
    platformator_detail::AssetRequestAliases aliases;
    for (int i = 0; i < 300; ++i)
        aliases.add("request-" + std::to_string(i), "canonical-" + std::to_string(i));
    require(aliases.paths.bucket_count() > 64 && aliases.reverse.bucket_count() > 64,
            "Alias capacity fixture did not grow both tables");
    for (int i = 0; i < 299; ++i)
        aliases.remove("canonical-" + std::to_string(i));
    require(aliases.find("request-299") && aliases.paths.size() == 1 && aliases.reverse.size() == 1 &&
                aliases.paths.bucket_count() <= 64 && aliases.reverse.bucket_count() <= 64,
            "Alias tables remain oversized after eviction");
    aliases.remove("canonical-299");
    aliases.add("again", "again-canonical");
    require(aliases.find("again") != nullptr, "Alias table could not be reused");
    aliases.remove("again-canonical");
}

void exerciseClipTextureRebind(const fs::path &root)
{
    if (!test_filesystem::supports_symlinks(root))
    {
        return;
    }
    const auto textures = root / "textures";
    const auto firstAlias = textures / "rebind-first.png";
    const auto secondAlias = textures / "rebind-second.png";
    fs::copy_file(textures / "missing.png", textures / "rebind-a.png", fs::copy_options::overwrite_existing);
    fs::copy_file(textures / "missing.png", textures / "rebind-b.png", fs::copy_options::overwrite_existing);
    fs::remove(firstAlias);
    fs::remove(secondAlias);
    fs::create_symlink("rebind-a.png", firstAlias);
    fs::create_symlink("rebind-b.png", secondAlias);

    auto &assets = platformator_detail::RuntimeAccess::gameManager().assetStore();
    const std::string first = "assets/textures/rebind-first.png";
    const std::string second = "assets/textures/rebind-second.png";
    auto *textureA = assets.loadTexture(first);
    auto *textureB = assets.loadTexture(second);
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

    auto clip = Asset::retain(assets.reloadAnimationClip("assets/animations/missing.animset", document));
    const auto &frames = clip->getFrames();
    require(frames.size() == 2 && frames[0].getTextureWrapper() == textureB &&
                frames[1].getTextureWrapper() == textureA,
            "Reload must bind both frames to their current texture targets");
    require(assets.findTexture(first) == textureB && assets.findTexture(second) == textureA &&
                textureA->getReferenceCount() == 1 && textureB->getReferenceCount() == 1,
            "Retargeted aliases must resolve to the textures owned by the replacement clip");
    clip.reset();
    require(assets.findTexture(first) == nullptr && assets.findTexture(second) == nullptr,
            "Releasing the replacement clip must release both textures and their aliases");
}
} // namespace

int main()
{
    test_support::headlessEnvironment();
    const auto root = fs::absolute("asset-runtime-fixtures");
    try
    {
        fs::create_directories(root / "textures");
        fs::create_directories(root / "animations");
        const auto source = fs::path(__FILE__).parent_path() / "fixtures/assets";
        fs::copy_file(source / "textures/missing.png", root / "textures/missing.png", fs::copy_options::overwrite_existing);
        fs::copy_file(source / "animations/missing.animset", root / "animations/missing.animset", fs::copy_options::overwrite_existing);
        {
            RuntimeOptions options;
            options.assetRoot = root.string();
            platformator::Runtime runtime(options);
            exerciseAliasTableShrink();
            exerciseClipTextureRebind(root);
        }
        fs::remove_all(root);
        std::cout << "[PASS] runtime asset alias shrink and clip texture rebind\n";
        return 0;
    }
    catch (const std::exception &error)
    {
        fs::remove_all(root);
        std::cerr << error.what() << '\n';
        return 1;
    }
}
