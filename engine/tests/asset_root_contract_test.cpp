#include <SDL3/SDL.h>
#include <platformator/assets.h>
#include <platformator/scene.h>
#include <platformator/scriptcomponent.h>
#include <platformator/scriptregistration.h>

#include <concepts>
#include <iostream>
#include <string_view>

#include "filesystem_test_support.h"
#include "test_support.h"

using namespace test_support;
namespace fs = std::filesystem;

namespace {
template <class Asset>
concept PointerLikeAsset = requires(Asset& asset) { asset.get(); } ||
                           requires(Asset& asset) { asset.operator->(); } ||
                           requires(Asset& asset) { *asset; };

template <class Asset, class Resource = typename Asset::ResourceType>
concept AssetValue =
    !PointerLikeAsset<Asset> && !PointerLikeAsset<const Asset> &&
    !std::constructible_from<Asset, Resource*> &&
    !requires(Asset& asset, Resource* resource) { asset.set(resource); } &&
    !requires(Asset& asset, Resource* resource) { asset.bind(resource); } &&
    !requires(Asset& asset, Resource* resource) { asset == resource; } &&
    requires(Asset& asset, platformator::Runtime& runtime, platformator::ReferenceResolver& resolver) {
        { asset.resolve() } -> std::same_as<bool>;
        { asset.resolve(runtime) } -> std::same_as<bool>;
        { asset.resolve(resolver) } -> std::same_as<bool>;
    };

static_assert(AssetValue<Texture>);
static_assert(AssetValue<AudioClip>);
static_assert(AssetValue<AnimationClip>);
static_assert(AssetValue<Template>);

struct StartupTexture : ::Behavior {
    Texture texture;
    AnimationClip clip;
    SERIALIZABLE_SCRIPT(StartupTexture, texture, clip);
};

void checkUtf8Paths(const fs::path& directory, const fs::path& source) {
    const auto utf8 = [](const fs::path& path) {
        const auto value = path.generic_u8string();
        return std::string(value.begin(), value.end());
    };
    const auto root = directory / u8"\u8cc7\u6599";
    const auto texturePath = fs::path(u8"textures/\u753b.png");
    const auto audioPath = fs::path(u8"audio/\u97f3.wav");
    const auto clipPath = fs::path(u8"animations/\u52d5.animset");
    const auto scenePath = fs::path(u8"scenes/\u5834.scene");
    const auto templatePath = fs::path(u8"templates/\u578b.pttemplate");
    for (const auto& folder : {"textures", "audio", "animations", "scenes", "templates"}) {
        fs::create_directories(root / folder);
    }
    fs::copy_file(source / "textures/missing.png", root / texturePath,
                  fs::copy_options::overwrite_existing);
    fs::copy_file(source / "audio/missing.wav", root / audioPath,
                  fs::copy_options::overwrite_existing);
    {
        std::ifstream input(source / "animations/missing.animset");
        auto clip = nlohmann::json::parse(input);
        clip["frames"][0]["textureWrapperFilePath"] = utf8("assets" / texturePath);
        std::ofstream(root / clipPath) << clip;
    }
    writeScene(root / scenePath, "utf8 scene");
    {
        std::ifstream input(root / scenePath);
        nlohmann::json fixture{{"format", "platformator.object-template"},
                               {"version", 1},
                               {"root", nlohmann::json::parse(input).at(0)}};
        std::ofstream(root / templatePath) << fixture;
    }

    RuntimeOptions options;
    options.assetRoot = utf8(root);
    platformator::Runtime runtime(options);
    const auto texture = utf8("assets" / texturePath);
    const auto audio = utf8("assets" / audioPath);
    auto wrapper = runtime.loadTexture(texture);
    auto sound = runtime.loadAudio(audio);
    const auto clip = runtime.loadAnimationClip(utf8("assets" / clipPath));
    require(wrapper && wrapper.getFilePathView() == texture && sound &&
                sound.getFilePathView() == audio && clip &&
                clip.getFrames()[0].region.texture == wrapper &&
                runtime.loadTemplate(utf8("assets" / templatePath)),
            "SDL assets and native JSON streams must load UTF-8 paths under the configured root");

    runtime.loadScene(utf8("assets" / scenePath));
    auto* sceneObject = runtime.getGameObject("utf8 scene");
    require(sceneObject, "Loading a UTF-8 logical scene path must publish its object");
    sceneObject->setName("updated scene");
    runtime.saveScene();
    runtime.loadScene(utf8(root / scenePath));
    sceneObject = runtime.getGameObject("updated scene");
    require(sceneObject, "Saving a loaded UTF-8 scene must update it");

    const auto copy = utf8(root / u8"scenes/\u5199.scene");
    runtime.saveScene(copy);
    sceneObject->setName("updated copy");
    runtime.saveScene();
    runtime.loadScene(copy);
    require(runtime.getGameObject("updated copy"),
            "Explicit scene saves must retain the UTF-8 path");
}
}  // namespace

int main() {
    headlessEnvironment();
    const auto previous = fs::current_path();
    const auto directory = fs::absolute("asset-root-fixtures");
    const auto root = directory / "Data";
    try {
        fs::create_directories(root / "textures");
        fs::create_directories(root / "scenes");
        fs::create_directories(root / "audio");
        fs::create_directories(root / "animations/nested");
        const auto source = fs::path(__FILE__).parent_path() / "fixtures/assets";
        for (const auto& name : {"MiXeD.PNG", "missing.png"}) {
            fs::copy_file(source / "textures/missing.png", root / "textures" / name,
                          fs::copy_options::overwrite_existing);
        }
        fs::copy_file(source / "audio/missing.wav", root / "audio/missing.wav",
                      fs::copy_options::overwrite_existing);
        fs::copy_file(source / "animations/missing.animset", root / "animations/missing.animset",
                      fs::copy_options::overwrite_existing);
        nlohmann::json clipDocument;
        {
            std::ifstream file(source / "animations/missing.animset");
            file >> clipDocument;
        }
        clipDocument["frames"][0]["textureWrapperFilePath"] = "assets/textures/MiXeD.PNG";
        {
            std::ofstream file(root / "animations/nested/Valid.animset");
            file << clipDocument;
        }
        RuntimeOptions options;
        options.assetRoot = fs::relative(root, previous).string();
        {
            platformator::Runtime runtime(options);
            require(runtime.getAssetRoot() == fs::weakly_canonical(root),
                    "Explicit relative root must normalize once at startup");
            Texture texture(
                runtime.loadTexture("assets/textures/MiXeD.PNG"));
            require(texture && runtime.loadTexture("assets\\textures\\MiXeD.PNG") == texture,
                    "Assets paths preserve filename case and normalize separators");
            const auto rejects = [](auto&& action) {
                bool failed = false;
                try {
                    action();
                } catch (const std::exception&) {
                    failed = true;
                }
                require(failed, "Unsupported asset paths must fail instead of using a fallback");
            };
            for (const auto& invalid :
                 {"textures/MiXeD.PNG", "../textures/MiXeD.PNG", "./assets/textures/MiXeD.PNG",
                  "assets/scenes/../textures/MiXeD.PNG", "assets/../outside.png", "assets"}) {
                rejects([&] { runtime.loadTexture(invalid); });
            }
            rejects([&] { runtime.loadTexture((root / "textures/MiXeD.PNG").string()); });
            try {
                runtime.loadTexture("assets/../original-request.png");
                throw std::runtime_error("Invalid traversal unexpectedly accepted");
            } catch (const std::invalid_argument& error) {
                require(std::string(error.what()).find("assets/../original-request.png") !=
                            std::string::npos,
                        "Invalid asset diagnostics retain the original requested path");
            }
            rejects([&] { runtime.loadAudio("audio/missing.wav"); });
            rejects([&] { runtime.loadAnimationClip("animations/missing.animset"); });
            fs::copy_file(source / "textures/missing.png", directory / "outside.png",
                          fs::copy_options::overwrite_existing);
            fs::remove(root / "outside-link.png");
            const bool symlinks = test_filesystem::supports_symlinks(root);
            if (symlinks) {
                fs::create_symlink(directory / "outside.png", root / "outside-link.png");
                rejects([&] { runtime.loadTexture("assets/outside-link.png"); });
            }
            const auto missing = [](const std::string& path, auto&& load) {
                try {
                    load(path);
                    throw std::runtime_error("Missing asset was unexpectedly accepted: " + path);
                } catch (const std::runtime_error& error) {
                    require(std::string(error.what()).find(path) != std::string::npos,
                            "Missing asset diagnostic must include the original request");
                    require(std::string(error.what()).find("unexpectedly accepted") ==
                                std::string::npos,
                            "Missing asset must fail rather than use a fallback");
                }
            };
            missing("assets/absent.png", [&](const auto& path) { runtime.loadTexture(path); });
            missing("assets/absent.wav", [&](const auto& path) { runtime.loadAudio(path); });
            missing("assets/absent.animset",
                    [&](const auto& path) { runtime.loadAnimationClip(path); });
            const std::string filesystemError = "assets\\loop\\file.png";
            const auto reportsFilesystemError = [&](auto&& load) {
                try {
                    load(filesystemError);
                    throw std::runtime_error("Filesystem error unexpectedly accepted");
                } catch (const std::runtime_error& error) {
                    const std::string message = error.what();
                    require(message.find(filesystemError) != std::string::npos &&
                                message.find("unexpectedly accepted") == std::string::npos &&
                                message.find("loop") != std::string::npos,
                            "Filesystem errors retain the original request and underlying context");
                }
            };
            if (symlinks) {
                fs::create_directory_symlink("loop", root / "loop");
                reportsFilesystemError([&](const auto& path) { runtime.loadTexture(path); });
                reportsFilesystemError([&](const auto& path) { runtime.loadAudio(path); });
                reportsFilesystemError([&](const auto& path) { runtime.loadAnimationClip(path); });
            }
            for (const auto& name : {"broken.png", "broken.wav", "broken.animset"}) {
                std::ofstream broken(root / name);
                broken << "not a valid asset";
            }
            missing("assets/broken.png", [&](const auto& path) { runtime.loadTexture(path); });
            missing("assets/broken.wav", [&](const auto& path) { runtime.loadAudio(path); });
            missing("assets/broken.animset",
                    [&](const auto& path) { runtime.loadAnimationClip(path); });
            Texture explicitMissing(
                runtime.loadTexture("assets/textures/missing.png"));
            require(static_cast<bool>(explicitMissing),
                    "Explicit formerly-fallback file remains loadable");
            require(!runtime.loadTexture("") && !runtime.loadAudio("") &&
                        !runtime.loadAnimationClip(""),
                    "Empty paths still represent no asset");

            fs::copy_file(source / "textures/missing.png", root / "textures/temporary.png",
                          fs::copy_options::overwrite_existing);
            {
                Texture held(
                    runtime.loadTexture("assets/textures/temporary.png"));
                require(runtime.loadTexture("assets\\textures\\temporary.png") == held,
                        "Validated aliases share the same resource");
                fs::remove(root / "textures/temporary.png");
                require(runtime.loadTexture("assets/textures/temporary.png") == held &&
                            runtime.loadTexture("assets\\textures\\temporary.png") == held,
                        "Previously resolved aliases reuse retained resources after deletion");
            }
            missing("assets/textures/temporary.png",
                    [&](const auto& path) { runtime.loadTexture(path); });
            missing("assets\\textures\\temporary.png",
                    [&](const auto& path) { runtime.loadTexture(path); });
            fs::copy_file(source / "audio/missing.wav", root / "audio/temporary.wav",
                          fs::copy_options::overwrite_existing);
            {
                AudioClip held(runtime.loadAudio("assets/audio/temporary.wav"));
                fs::remove(root / "audio/temporary.wav");
                require(runtime.loadAudio("assets/audio/temporary.wav") == held,
                        "Retained audio request survives file deletion");
            }
            missing("assets/audio/temporary.wav",
                    [&](const auto& path) { runtime.loadAudio(path); });
            fs::copy_file(root / "animations/nested/Valid.animset",
                          root / "animations/nested/temporary.animset",
                          fs::copy_options::overwrite_existing);
            {
                AnimationClip held(
                    runtime.loadAnimationClip("assets/animations/nested/temporary.animset"));
                fs::remove(root / "animations/nested/temporary.animset");
                require(runtime.loadAnimationClip("assets/animations/nested/temporary.animset") ==
                            held,
                        "Retained animation request survives file deletion");
            }
            missing("assets/animations/nested/temporary.animset",
                    [&](const auto& path) { runtime.loadAnimationClip(path); });
            if (symlinks) {
                fs::create_symlink(root / "textures/MiXeD.PNG", root / "cached-link.png");
                Texture link(runtime.loadTexture("assets/cached-link.png"));
                fs::remove(root / "cached-link.png");
                fs::create_symlink(directory / "outside.png", root / "cached-link.png");
                require(runtime.loadTexture("assets/cached-link.png") == link,
                        "Previously validated request remains stable after symlink change");
                rejects([&] { runtime.loadTexture("assets\\cached-link.png"); });
                fs::remove(root / "cached-link.png");
            }
            fs::create_directories(directory / "Elsewhere");
            fs::current_path(directory / "Elsewhere");
            require(runtime.loadTexture("assets/textures/MiXeD.PNG") == texture,
                    "Changing cwd cannot alter an active root");
            const auto scene = root / "scenes/Case.scene";
            writeScene(scene, "case");
            nlohmann::json document;
            {
                std::ifstream file(scene);
                file >> document;
            }
            document[0]["components"] = {{{"id", 1},
                                          {"type", SPRITE},
                                          {"textureFilePath", "assets/textures/MiXeD.PNG"},
                                          {"flip", 0},
                                          {"width", 20},
                                          {"height", 20},
                                          {"sourceRectEnabled", false}}};
            document[0]["components"].push_back(
                {{"id", 2},
                 {"type", SCRIPT},
                 {"behaviors",
                  {{{"type", "StartupTexture"},
                    {"texture", "assets/textures/MiXeD.PNG"},
                    {"clip", "assets/animations/nested/Valid.animset"}}}}});
            {
                std::ofstream file(scene);
                file << document;
            }
            runtime.loadScene("assets/scenes/Case.scene");
            require(runtime.getGameObject("case"),
                    "Scene component assets must resolve inside the configured root");
            auto* behavior = runtime.getGameObject("case")
                                 ->getComponent<ScriptComponent>()
                                 ->getBehavior<StartupTexture>();
            require(behavior->texture == texture && behavior->clip &&
                        behavior->clip.getFrames()[0].region.texture == texture,
                    "Scene preparation resolves behavior assets under the configured root");
            runtime.saveScene(scene.string());
            {
                nlohmann::json saved;
                std::ifstream file(scene);
                file >> saved;
                bool checked = false;
                for (const auto& component : saved[0]["components"]) {
                    if (component["type"] == SCRIPT) {
                        const auto& fields = component["behaviors"][0];
                        require(fields["texture"] == "assets/textures/MiXeD.PNG" &&
                                    fields["clip"] == "assets/animations/nested/Valid.animset",
                                "Serialization preserves canonical case-sensitive assets paths");
                        checked = true;
                    }
                }
                require(checked, "Saved scene must include the behavior asset fields");
            }
            auto* committed = runtime.getGameObject("case");
            if (symlinks) {
                document[0]["components"][0]["textureFilePath"] = filesystemError;
                {
                    std::ofstream file(scene);
                    file << document;
                }
                reportsFilesystemError([&](const auto&) { runtime.loadScene(scene.string()); });
                require(runtime.getGameObject("case") == committed,
                        "Filesystem errors during scene preparation preserve the committed scene");
            }
            document[0]["components"][0]["textureFilePath"] = "../textures/MiXeD.PNG";
            {
                std::ofstream file(scene);
                file << document;
            }
            rejects([&] { runtime.loadScene(scene.string()); });
            require(runtime.getGameObject("case") == committed,
                    "Relative component assets reject preparation without replacing the scene");
            document[0]["components"][0]["textureFilePath"] = "assets/absent-required.png";
            {
                std::ofstream file(scene);
                file << document;
            }
            bool failed = false;
            try {
                runtime.loadScene("assets/scenes/Case.scene");
            } catch (const std::exception&) {
                failed = true;
            }
            require(failed && runtime.getGameObject("case"),
                    "Required scene resources cannot fall back silently");
            document[0]["components"][0]["textureFilePath"] = "assets/textures/MiXeD.PNG";
            document[0]["components"][1]["behaviors"][0]["texture"] = "../textures/MiXeD.PNG";
            {
                std::ofstream file(scene);
                file << document;
            }
            failed = false;
            try {
                runtime.loadScene(scene.string());
            } catch (const std::exception& error) {
                failed =
                    std::string(error.what()).find("../textures/MiXeD.PNG") != std::string::npos;
            }
            require(failed && runtime.getGameObject("case") == committed,
                    "An invalid behavior asset path must reject the load and preserve the scene");
            clipDocument["frames"][0]["textureWrapperFilePath"] = "../../textures/MiXeD.PNG";
            {
                std::ofstream file(root / "animations/nested/Invalid.animset");
                file << clipDocument;
            }
            rejects([&] { runtime.loadAnimationClip("assets/animations/nested/Invalid.animset"); });
            clipDocument["frames"][0]["textureWrapperFilePath"] =
                "assets/textures/missing-nested.png";
            {
                std::ofstream file(root / "animations/nested/MissingFrame.animset");
                file << clipDocument;
            }
            try {
                runtime.loadAnimationClip("assets/animations/nested/MissingFrame.animset");
                throw std::runtime_error("Missing nested frame unexpectedly accepted");
            } catch (const std::exception& error) {
                require(std::string(error.what()).find("assets/textures/missing-nested.png") !=
                            std::string::npos,
                        "Nested frame failure identifies the missing frame request");
            }
        }
        fs::current_path(previous);
        checkUtf8Paths(directory, source);
        {
            platformator::Runtime runtime;
            const std::string_view base(SDL_GetBasePath());
            require(runtime.getAssetRoot() ==
                        fs::weakly_canonical(fs::path(std::u8string(base.begin(), base.end())) /
                                             "assets"),
                    "Default root must use executable/assets without searching for demo folders");
        }
        fs::remove_all(directory);
        std::cout << "[PASS] explicit/default asset roots\n";
        return 0;
    } catch (const std::exception& error) {
        fs::current_path(previous);
        std::cerr << error.what() << '\n';
        return 1;
    }
}
