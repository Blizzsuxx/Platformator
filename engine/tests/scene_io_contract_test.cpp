#include <platformator/animator.h>
#include <platformator/assets.h>
#include <platformator/boxcollider.h>
#include <platformator/circlecollider.h>
#include <platformator/camera.h>
#include <platformator/objectreference.h>
#include <platformator/rigidbody.h>
#include <platformator/scene.h>
#include <platformator/scriptcomponent.h>
#include <platformator/scriptregistration.h>
#include <platformator/sprite.h>

#include <algorithm>
#include <functional>
#include <iostream>
#include <tuple>
#include <limits>
#include <string_view>

#include "test_support.h"

using namespace test_support;

namespace {
using Json = nlohmann::json;

struct RequiredTarget : ::Behavior {
    ObjectReference<GameObject> target;
    SERIALIZABLE_SCRIPT(RequiredTarget, target);
};

struct RequiredCamera : ::Behavior {
    ObjectReference<Camera> target;
    SERIALIZABLE_SCRIPT(RequiredCamera, target);
};

struct RequiredTexture : ::Behavior {
    Texture texture;
    SERIALIZABLE_SCRIPT(RequiredTexture, texture);
};

struct ThrowingResolver : test_support::Behavior {
    Texture texture;
    inline static int destroyed = 0, callbacks = 0, attempts = 0, starts = 0, updates = 0;
    inline static bool published = false;
    inline static Texture shared;

    ~ThrowingResolver() override {
        ++destroyed;
    }

    void onDestroy() override {
        ++callbacks;
    }

    void start() override {
        ++starts;
    }

    void update(double) override {
        ++updates;
    }

    void resolveReferences(platformator::ReferenceResolver& resolver) override {
        ++attempts;
        auto* object = resolver.findObject(0, platformator_detail::ObjectKind::GameObject);
        published =
            getRuntime().resolveHandle(object->getHandle(),
                                       platformator_detail::ObjectKind::GameObject) != nullptr;
        Texture ball("assets/textures/ball.png");
        require(ball.resolve(resolver) && ball == shared,
                "Scene preparation must reuse a retained resource");
        texture.setFilePath("assets/textures/black_circle.png");
        texture.resolve(resolver);
        throw std::runtime_error("intentional resolver failure");
    }
};

void write(const std::filesystem::path& path, const Json& document) {
    std::ofstream file(path);
    file.exceptions(std::ios::badbit | std::ios::failbit);
    file << document;
}

std::string read(const std::filesystem::path& path) {
    std::ifstream file(path);
    return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}

std::string failure(const std::function<void()>& action) {
    try {
        action();
    } catch (const std::exception& error) {
        return error.what();
    }
    throw std::runtime_error("Expected operation to fail");
}
}  // namespace

int main() {
    headlessEnvironment();
    const auto directory = std::filesystem::absolute("scene-io-fixtures");
    std::filesystem::create_directories(directory);
    try {
        platformator::registerScriptFactory("ThrowingResolver",
                                            []() -> ::Behavior* { return new ThrowingResolver(); });
        platformator::Runtime runtime;
        const auto original = directory / "original.scene",
                   candidate = directory / "candidate.scene";
        writeScene(original, "committed");
        runtime.loadScene(original.string());
        auto* committed = runtime.getGameObject("committed");
        auto* editedParent =
            runtime.createGameObject()->setName("unsynchronized-parent")->setPosition({10, 20});
        auto* editedChild =
            runtime.createGameObject()->setName("unsynchronized-child")->setPosition({30, 40});
        auto* editedGrandchild =
            runtime.createGameObject()->setName("unsynchronized-grandchild")->setPosition({35, 30});
        editedParent->addChild(editedChild);
        editedChild->addChild(editedGrandchild);
        editedParent->setPosition({20, 30});
        editedChild->setPosition({45, 65});
        require(editedChild->getPosition() == Eigen::Vector2f(45, 65) &&
                    editedChild->getLocalPosition() == Eigen::Vector2f(25, 35) &&
                    editedGrandchild->getPosition() == Eigen::Vector2f(50, 55) &&
                    editedGrandchild->getLocalPosition() == Eigen::Vector2f(5, -10),
                "Nested edits are current before serialization without a simulation step");
        const auto hierarchyPath = directory / "unsynchronized-hierarchy.scene";
        runtime.saveScene(hierarchyPath.string());
        const Json hierarchyDocument = Json::parse(read(hierarchyPath));
        const auto parentRecord = std::find_if(
            hierarchyDocument.begin(), hierarchyDocument.end(),
            [](const Json& entry) { return entry.value("name", "") == "unsynchronized-parent"; });
        require(parentRecord != hierarchyDocument.end() &&
                    (*parentRecord)["children"].size() == 1 &&
                    (*parentRecord)["children"][0]["position"]["x"] == 25 &&
                    (*parentRecord)["children"][0]["position"]["y"] == 35 &&
                    (*parentRecord)["children"][0]["children"].size() == 1 &&
                    (*parentRecord)["children"][0]["children"][0]["position"]["x"] == 5 &&
                    (*parentRecord)["children"][0]["children"][0]["position"]["y"] == -10,
                "Scene serialization records the current descendant local position before frame "
                "synchronization");
        Json document = Json::parse(read(original));
        const auto base = document[0];
        const auto rejects = [&](const Json& bad, std::string_view diagnostic = {}) {
            write(candidate, bad);
            const auto message = failure([&] { runtime.loadScene(candidate.string()); });
            require(message.find(candidate.string()) != std::string::npos &&
                        message.find(diagnostic) != std::string::npos,
                    "Load diagnostics must identify the scene path and the preparation failure");
            require(runtime.getGameObject("committed") == committed &&
                        runtime.getObjectById(0) == committed,
                    "Failed preparation cannot alter committed ownership or lookup");
        };
        for (const auto& asset : std::vector<std::pair<Json, std::string>>{
                 {{{"id", 2},
                   {"type", AUDIO},
                   {"filePath", "assets/audio/not-present.wav"},
                   {"gain", 1},
                   {"loopCount", 0},
                   {"autoPlay", false}},
                  "assets/audio/not-present.wav"},
                 {{{"id", 2},
                   {"type", ANIMATOR},
                   {"animationClipFilePath", "assets/animations/not-present.animset"},
                   {"currentFrameIndex", 0},
                   {"playbackSpeed", 1},
                   {"playing", false}},
                  "assets/animations/not-present.animset"}}) {
            auto missingObject = base;
            missingObject["components"] = Json::array({asset.first});
            write(candidate, Json::array({missingObject}));
            const auto message = failure([&] { runtime.loadScene(candidate.string()); });
            require(message.find(asset.second) != std::string::npos,
                    "Missing scene asset diagnostic must contain the requested path");
            require(runtime.getGameObject("committed") == committed,
                    "Missing scene asset must preserve the committed scene");
        }
        auto bad = base;
        bad["id"] = -1;
        rejects(Json::array({bad}));
        rejects(Json::array({base, base}));
        bad = base;
        bad["components"] = {{{"id", 0}, {"type", CAMERA}, {"width", 640}, {"height", 480}}};
        rejects(Json::array({bad}));
        bad = base;
        bad["components"] = {
            {{"id", 2}, {"type", SCRIPT}, {"behaviors", {{{"type", "UnknownType"}}}}}};
        rejects(Json::array({bad}));
        bad = base;
        bad["components"] = {{{"id", 2},
                              {"type", SCRIPT},
                              {"behaviors", {{{"type", "RequiredTarget"}, {"target", 999}}}}}};
        auto parent = base;
        parent["id"] = 3;
        parent["children"] = Json::array({bad});
        rejects(Json::array({parent}), "ID 999");
        bad["components"][0]["behaviors"][0]["target"] = 2;
        // The target ID belongs to a script component.
        bad["active"] = false;
        rejects(Json::array({bad}), "ID 2");
        // Only object ID 0 and script ID 2 are authored. The fallback would claim IDs 3 and 4.
        bad["components"][0]["behaviors"][0]["target"] = 3;
        rejects(Json::array({bad}), "Missing reference target or wrong kind for ID 3");
        bad["components"][0]["behaviors"][0] = {{"type", "RequiredCamera"}, {"target", 4}};
        rejects(Json::array({bad}), "Missing reference target or wrong kind for ID 4");
        bad["components"][0]["behaviors"] = {
            {{"type", "RequiredTexture"},
             {"texture", "assets/textures/missing-behavior-resource.png"}}};
        rejects(Json::array({bad}), "missing-behavior-resource.png");
        bad = base;
        bad["scale"]["x"] = 0;
        rejects(Json::array({bad}));
        {
            BoxCollider box;
            box.setId(2);
            auto child = base;
            child["id"] = 1;
            child["components"] = Json::array({box});
            auto root = base;
            root["position"]["x"] = 1e12;
            root["children"] = Json::array({child});
            rejects(Json::array({root}), "outside the supported grid range");
            const auto invalidScene = read(candidate);
            runtime.simulateFrame(dt);
            runtime.saveScene();
            require(read(candidate) == invalidScene &&
                        Json::parse(read(hierarchyPath)) == hierarchyDocument,
                    "An invalid world-space collider must preserve simulation and the save path");
        }
        for (const auto& badCamera : std::vector<Json>{
                 Json{{"id", 2}, {"type", CAMERA}, {"width", 0}, {"height", 480}},
                 Json{{"id", 2}, {"type", CAMERA}, {"width", -10}, {"height", 480}},
                 Json{{"id", 2}, {"type", CAMERA}, {"width", 640}, {"height", 0}},
                 Json{{"id", 2}, {"type", CAMERA}, {"width", 640}, {"height", -10}},
             }) {
            bad = base;
            bad["components"] = Json::array({badCamera});
            rejects(Json::array({bad}));
        }
        Texture retained(runtime.loadTexture("assets/textures/ball.png"));
        require(static_cast<bool>(retained), "Shared texture fixture must load");
        ThrowingResolver::shared = retained;
        bad = base;
        bad["components"] = {
            {{"id", 2}, {"type", SCRIPT}, {"behaviors", {{{"type", "ThrowingResolver"}}}}}};
        for (int i = 0; i < 20; ++i) {
            rejects(Json::array({bad}), "intentional resolver failure");
            require(ThrowingResolver::attempts == i + 1 && ThrowingResolver::destroyed == i + 1 &&
                        !ThrowingResolver::published,
                    "Resolver failure must discard the unpublished behavior immediately");
        }
        ThrowingResolver::shared.clear();
        runtime.simulateFrame(dt);
        require(
            ThrowingResolver::starts == 0 && ThrowingResolver::updates == 0 &&
                ThrowingResolver::callbacks == 0 && retained.getTexture(),
            "Failed preparation must leave staged behaviors undispatched and live assets valid");
        runtime.loadScene(original.string());
        committed = runtime.getGameObject("committed");
        // Fail after one fully constructed behavior, during the next deserialize.
        bad["components"][0]["behaviors"].push_back(
            {{"type", "RequiredTarget"}, {"target", "invalid integer"}});
        rejects(Json::array({bad}));
        runtime.createGameObject()->setName("unsaved");
        const auto oldContents = read(original);
        failure([&] { runtime.saveScene((directory / "absent" / "failed.scene").string()); });
        require(read(original) == oldContents, "Failed save cannot alter the prior destination");
        runtime.saveScene();
        require(read(original).find("unsaved") != std::string::npos,
                "Failed save cannot replace the current successful path");
        const auto subsetPath = directory / "subset.scene";
        Scene(subsetPath.string()).saveScene({committed});
        const auto subset = Json::parse(read(subsetPath));
        require(subset.size() == 1 && subset[0]["name"] == "committed",
                "Direct scene save writes only the supplied roots");
        runtime.createGameObject()->setName("after-subset-save");
        runtime.saveScene();
        require(read(original).find("after-subset-save") != std::string::npos &&
                    Json::parse(read(subsetPath)) == subset,
                "Direct scene save preserves the runtime's current save destination");
        const auto blocked = directory / "blocked.scene";
        std::filesystem::create_directory(blocked);
        write(blocked / "marker", Json("keep"));
        failure([&] { runtime.saveScene(blocked.string()); });
        require(read(blocked / "marker") == "\"keep\"",
                "Replace failure must preserve its prior destination");
        auto longPathDirectory = directory;
#if defined(_WIN32)
        // Allow the fixture to reach the component-length limit even under MAX_PATH.
        const std::wstring native = longPathDirectory.make_preferred().native();
        if (!native.starts_with(LR"(\\?\)")) {
            longPathDirectory = native.starts_with(LR"(\\)") ? LR"(\\?\UNC\)" + native.substr(2)
                                                             : LR"(\\?\)" + native;
        }
#endif
        const auto longPath = longPathDirectory / (std::string(249, 'a') + ".scene");
        write(longPath, Json("original"));
        const auto stageError = failure([&] { runtime.saveScene(longPath.string()); });
        require(stageError.find("Cannot create scene temporary file") != std::string::npos,
                "The long filename fixture must reach temporary file creation");
        require(read(longPath) == "\"original\"",
                "Temporary file creation failure must preserve the destination");
        std::filesystem::remove(longPath);
        bool callbackRejected = false;
        runtime.simulateFrameWithCustomCallback(dt, [&](double) {
            try {
                runtime.saveScene(original.string());
            } catch (const std::logic_error&) {
                callbackRejected = true;
            }
        });
        require(callbackRejected, "Save is an idle-only API");
        // A valid graph can reserve INT_MAX; automatic creation must fail before ownership changes.
        bad = base;
        bad["id"] = std::numeric_limits<int>::max();
        bad["components"] = {{{"id", 0}, {"type", CAMERA}, {"width", 640}, {"height", 480}}};
        write(candidate, Json::array({bad}));
        runtime.loadScene(candidate.string());
        const auto count = runtime.getAllGameObjects().size();
        failure([&] { runtime.createGameObject(); });
        require(runtime.getAllGameObjects().size() == count,
                "ID exhaustion cannot publish an allocation");
        auto* last = runtime.getObjectById(std::numeric_limits<int>::max());
        failure([&] { last->setId(5); });
        runtime.clearScene();
        require(runtime.createGameObject()->getId() == 0,
                "A new empty scene resets its file-ID allocator");
        runtime.loadScene(hierarchyPath.string());
        committed = runtime.getGameObject("committed");
        auto* loadedParent = runtime.getGameObject("unsynchronized-parent");
        auto* loadedChild = runtime.getGameObject("unsynchronized-child");
        auto* loadedGrandchild = runtime.getGameObject("unsynchronized-grandchild");
        require(loadedParent && loadedChild && loadedGrandchild &&
                    loadedChild->getParent() == loadedParent &&
                    loadedGrandchild->getParent() == loadedChild &&
                    loadedParent->getPosition() == Eigen::Vector2f(20, 30) &&
                    loadedParent->getLocalPosition() == Eigen::Vector2f(20, 30) &&
                    loadedChild->getPosition() == Eigen::Vector2f(45, 65) &&
                    loadedChild->getLocalPosition() == Eigen::Vector2f(25, 35) &&
                    loadedGrandchild->getPosition() == Eigen::Vector2f(50, 55) &&
                    loadedGrandchild->getLocalPosition() == Eigen::Vector2f(5, -10),
                "Scene loading interprets child positions as parent-relative local offsets");
        runtime.simulateFrame(dt);
        require(loadedParent->getPosition() == Eigen::Vector2f(20, 30) &&
                    loadedChild->getPosition() == Eigen::Vector2f(45, 65) &&
                    loadedGrandchild->getPosition() == Eigen::Vector2f(50, 55),
                "Loaded local child offsets remain consistent after transform synchronization");
        for (const auto& entry : std::filesystem::directory_iterator(directory)) {
            require(entry.path().filename().string().find(".tmp.") == std::string::npos,
                    "Failed saves must clean temporary files");
        }

        // Sprite zOrder serialization boundaries (T014).
        {
            Sprite directSprite;
            directSprite.setZOrder(42);
            const Json legacyJson{
                {"id", 7},        {"type", SPRITE},  {"textureFilePath", ""},     {"flip", 0},
                {"width", 16.0f}, {"height", 16.0f}, {"sourceRectEnabled", false}};
            from_json(legacyJson, directSprite);
            require(directSprite.getZOrder() == 0,
                    "Omitted zOrder must reset an already nonzero Sprite to zero");

            for (const std::int32_t endpoint : {std::numeric_limits<std::int32_t>::min(),
                                                std::numeric_limits<std::int32_t>::max()}) {
                Sprite outSprite;
                outSprite.setId(8);
                outSprite.setWidth(12.0f);
                outSprite.setHeight(10.0f);
                outSprite.setZOrder(endpoint);
                Json serialized;
                to_json(serialized, outSprite);
                require(serialized.at("zOrder") == endpoint,
                        "to_json must write exact signed 32-bit zOrder");

                Sprite inSprite;
                from_json(serialized, inSprite);
                require(inSprite.getZOrder() == endpoint,
                        "from_json must preserve signed 32-bit zOrder endpoints");
            }

            const std::vector<Json> invalidZValues{
                Json(static_cast<std::uint64_t>(std::numeric_limits<std::int32_t>::max()) + 1ULL),
                Json(static_cast<std::int64_t>(std::numeric_limits<std::int32_t>::min()) - 1LL),
                Json(nullptr),
                Json(true),
                Json(false),
                Json(1.0),
                Json(0.5),
                Json("10"),
                Json::array({0}),
                Json::object({{"value", 0}})};
            for (const Json& badZ : invalidZValues) {
                Sprite guardSprite;
                guardSprite.setZOrder(19);
                Json badSpriteJson = legacyJson;
                badSpriteJson["zOrder"] = badZ;
                failure([&] { from_json(badSpriteJson, guardSprite); });
                require(guardSprite.getZOrder() == 19,
                        "Rejected zOrder input must leave Sprite unchanged");

                auto badSceneObj = base;
                badSceneObj["components"] = Json::array({badSpriteJson});
                rejects(Json::array({badSceneObj}));
            }

            // Round-trip negative/extreme zOrder through scene save/load.
            runtime.loadScene(original.string());
            auto* zObj = runtime.createGameObject()->setName("z-order-object");
            zObj->addComponent<Sprite>(Texture{}, 8.0f, 8.0f);
            zObj->getComponent<Sprite>()->setZOrder(std::numeric_limits<std::int32_t>::min());
            const auto zScenePath = directory / "zorder-roundtrip.scene";
            runtime.saveScene(zScenePath.string());
            runtime.clearScene();
            runtime.loadScene(zScenePath.string());
            auto* reloadedZ = runtime.getGameObject("z-order-object");
            require(reloadedZ != nullptr && reloadedZ->getComponent<Sprite>() != nullptr &&
                        reloadedZ->getComponent<Sprite>()->getZOrder() ==
                            std::numeric_limits<std::int32_t>::min(),
                    "Scene save/load must preserve extreme signed zOrder");

            // Round-trip Sprite color, omitted legacy default reset, and atomic rejection on
            // invalid color.
            auto* colorObj = runtime.createGameObject()->setName("color-object");
            colorObj->addComponent<Sprite>(Texture{}, 8.0f, 8.0f);
            auto* colorSprite = colorObj->getComponent<Sprite>();
            colorSprite->setColor(12, 34, 56, 78);

            const auto colorScenePath = directory / "color-roundtrip.scene";
            runtime.saveScene(colorScenePath.string());
            runtime.clearScene();
            runtime.loadScene(colorScenePath.string());
            auto* reloadedColor = runtime.getGameObject("color-object");
            require(reloadedColor != nullptr && reloadedColor->getComponent<Sprite>() != nullptr,
                    "Reloaded color object must have a Sprite");
            const SDL_Color loadedColor = reloadedColor->getComponent<Sprite>()->getColor();
            require(loadedColor.r == 12 && loadedColor.g == 34 && loadedColor.b == 56 &&
                        loadedColor.a == 78,
                    "Scene save/load must preserve Sprite color RGBA values");

            // Legacy omitted "color" resets an already-tinted Sprite to opaque white.
            Sprite directColorSprite;
            directColorSprite.setId(1);
            directColorSprite.setColor(12, 34, 56, 78);
            Json serializedColorSprite;
            to_json(serializedColorSprite, directColorSprite);
            require(serializedColorSprite.contains("color") &&
                        serializedColorSprite["color"] ==
                            Json{{"r", 12}, {"g", 34}, {"b", 56}, {"a", 78}},
                    "Sprite to_json must serialize RGBA color fields");
            Json omittedColorJson = serializedColorSprite;
            omittedColorJson.erase("color");
            from_json(omittedColorJson, directColorSprite);
            const SDL_Color resetColor = directColorSprite.getColor();
            require(
                resetColor.r == 255 && resetColor.g == 255 && resetColor.b == 255 &&
                    resetColor.a == 255,
                "Deserializing legacy JSON without \"color\" must reset tinted Sprite to white");

            // Invalid "color" payloads must reject cleanly and leave the target Sprite unmodified.
            directColorSprite.setColor(12, 34, 56, 78);
            const std::vector<Json> invalidColorPayloads = {
                123,
                "red",
                Json::array({1, 2, 3, 4}),
                Json{{"r", 1}, {"g", 2}, {"b", 3}},
                Json{{"r", true}, {"g", 2}, {"b", 3}, {"a", 4}},
                Json{{"r", 1}, {"g", 2.5}, {"b", 3}, {"a", 4}},
                Json{{"r", 1}, {"g", 2}, {"b", "3"}, {"a", 4}},
                Json{{"r", 1}, {"g", 2}, {"b", 3}, {"a", -1}},
                Json{{"r", 256}, {"g", 2}, {"b", 3}, {"a", 4}},
            };
            for (const auto& badColor : invalidColorPayloads) {
                Json invalidJson = serializedColorSprite;
                invalidJson["color"] = badColor;
                const std::string err = failure([&] { from_json(invalidJson, directColorSprite); });
                require(!err.empty(), "Invalid Sprite color payload must throw during from_json");
                const SDL_Color preserved = directColorSprite.getColor();
                require(preserved.r == 12 && preserved.g == 34 && preserved.b == 56 &&
                            preserved.a == 78,
                        "Failed Sprite color deserialization must leave target Sprite unmodified");
            }

            // Sol #4: deserializing into an already-populated Sprite must clear texture & crop when
            // absent/disabled.
            {
                Sprite populatedSprite;
                populatedSprite.setTexture(retained);
                populatedSprite.setSourceRect(SDL_FRect{2.0f, 3.0f, 8.0f, 8.0f});
                require(populatedSprite.getTextureRegion().texture == retained &&
                            populatedSprite.hasSourceRect(),
                        "Precondition: populated sprite must start with texture and source rect");
                const Json emptySpriteJson{
                    {"id", 9},        {"type", SPRITE},  {"textureFilePath", ""},     {"flip", 0},
                    {"width", 16.0f}, {"height", 16.0f}, {"sourceRectEnabled", false}};
                from_json(emptySpriteJson, populatedSprite);
                require(!populatedSprite.getTextureRegion().texture &&
                            !populatedSprite.hasSourceRect(),
                        "Deserializing empty texture and disabled sourceRect into existing Sprite "
                        "must clear both");
            }

            // Direct from_json(Camera) rejects non-positive dimensions and
            // from_json(ScriptComponent) rejects non-arrays.
            {
                Camera directCamera;
                require(
                    !failure([&] {
                         from_json(
                             Json{
                                 {"id", 11}, {"type", CAMERA}, {"width", 0.0f}, {"height", 100.0f}},
                             directCamera);
                     }).empty(),
                    "from_json(Camera) must reject non-positive width");
                ScriptComponent directScript;
                require(!failure([&] {
                             from_json(
                                 Json{{"id", 12}, {"type", SCRIPT}, {"behaviors", Json::object()}},
                                 directScript);
                         }).empty(),
                        "from_json(ScriptComponent) must reject non-array behaviors");
            }
        }

        runtime.clearScene();
        const auto deepPath = directory / "depth-boundary.scene";
        auto* deepParent = runtime.createGameObject()->setName("depth-root");
        for (int depth = 1; depth <= 256; ++depth) {
            auto* child = runtime.createGameObject();
            deepParent->addChild(child);
            deepParent = child;
        }
        runtime.saveScene(deepPath.string());
        const auto deepContents = read(deepPath);
        deepParent->addChild(runtime.createGameObject());
        require(failure([&] { runtime.saveScene(deepPath.string()); }).find("nesting depth") !=
                        std::string::npos &&
                    read(deepPath) == deepContents,
                "An over-depth save must leave the prior scene file intact");
        runtime.loadScene(deepPath.string());
        deepParent = runtime.getGameObject("depth-root");
        for (int depth = 1; depth <= 256; ++depth) {
            require(deepParent && deepParent->getChildren().size() == 1,
                    "The maximum supported hierarchy must reload");
            deepParent = deepParent->getChildren().front();
        }
        require(deepParent->getChildren().empty(),
                "Saved hierarchy must have exactly the supported depth");

        // Strict integer validation for ObjectReference and SDL_FlipMode JSON deserialization.
        for (const nlohmann::json badRef :
             {nlohmann::json(true), nlohmann::json(1.5), nlohmann::json(int64_t{1} << 40)}) {
            ObjectReference<GameObject> ref;
            require(
                !failure([&] { from_json(badRef, ref); }).empty(),
                "ObjectReference::from_json must reject non-integer or out-of-range JSON values");
        }
        for (const nlohmann::json badFlip :
             {nlohmann::json(true), nlohmann::json(1.5), nlohmann::json(-1), nlohmann::json(99)}) {
            SDL_FlipMode flip = SDL_FLIP_NONE;
            require(!failure([&] { from_json(badFlip, flip); }).empty(),
                    "SDL_FlipMode::from_json must reject non-integer or out-of-range values");
        }
        {
            Rigidbody body;
            body.setId(1);
            Json record = body;
            for (BodyType type : {DYNAMIC, STATIC, KINEMATIC}) {
                record["bodyType"] = type;
                from_json(record, body);
                require(body.getBodyType() == type, "Rigidbody must accept each defined body type");
            }
            for (const auto& invalid :
                 {Json(256), Json(256u), Json(-256), Json(3), Json(true), Json(1.0)}) {
                record["bodyType"] = invalid;
                failure([&] { from_json(record, body); });
                require(body.getBodyType() == KINEMATIC,
                        "Invalid JSON body type must leave the body's type intact");
            }
        }

        // Finished non-looping Animator::resume() and clone() contracts.
        {
            AnimationClip clip({AnimationFrame({}, 0.05f), AnimationFrame({}, 0.05f)}, false);
            auto* obj = runtime.createGameObject();
            auto* animator = obj->addComponent<Animator>()->getComponent<Animator>();
            int endCount = 0;
            animator->addOnClipEndCallback([&] { ++endCount; });
            animator->play(clip);
            runtime.simulateFrame(0.15);
            require(
                !animator->getIsPlaying() && endCount == 1 && animator->getCurrentFrameIndex() == 1,
                "Non-looping clip must finish on its last frame");
            std::unique_ptr<Animator> cloned(static_cast<Animator*>(animator->clone()));
            cloned->play(clip);
            require(cloned->getCurrentFrameIndex() == 0 && cloned->getIsPlaying(),
                    "Cloning a finished non-looping animator must preserve finished state so "
                    "play() restarts at frame 0");
            animator->resume();
            require(animator->getIsPlaying() && animator->getCurrentFrameIndex() == 0,
                    "Resuming a finished non-looping animator must restart at frame 0");
        }

        // Regression test: pre-allocation validation failures and mid-load malformed component
        // failures after partial pool consumption must report the right diagnostics, preserve the
        // live scene and references, and allow subsequent valid loads to succeed.
        {
            runtime.clearScene();
            const auto validMixedPath = directory / "valid-mixed-prealloc.scene";
            auto* holder = runtime.createGameObject()
                               ->setName("prealloc-holder")
                               ->setPosition({0.0f, 0.0f})
                               ->addComponent<Rigidbody>(DYNAMIC, false)
                               ->addComponent<BoxCollider>(16.0f, 16.0f)
                               ->addComponent<ScriptComponent>();
            auto* target = runtime.createGameObject()
                               ->setName("prealloc-target")
                               ->setPosition({40.0f, 0.0f})
                               ->addComponent<Rigidbody>(DYNAMIC, false)
                               ->addComponent<CircleCollider>(8.0f);
            auto* holderScript = holder->getComponent<ScriptComponent>();
            require(holderScript != nullptr, "Fixture holder must have ScriptComponent");
            auto* refScript = new RequiredTarget();
            refScript->target = ObjectReference<GameObject>(target);
            holderScript->addBehavior(refScript);
            runtime.saveScene(validMixedPath.string());

            auto resolveLiveTriplet = [&](const std::string& context) {
                auto* h = runtime.getGameObject("prealloc-holder");
                auto* t = runtime.getGameObject("prealloc-target");
                require(h != nullptr && t != nullptr, context + ": missing live objects");
                auto* script = h->getComponent<ScriptComponent>();
                require(script != nullptr, context + ": missing ScriptComponent");
                auto* ref = script->getBehavior<RequiredTarget>();
                require(ref != nullptr && ref->target.get() == t,
                        context + ": broken RequiredTarget reference");
                return std::tuple{h, t, ref};
            };

            runtime.loadScene(validMixedPath.string());
            const auto [liveHolder, liveTarget, liveRef] =
                resolveLiveTriplet("Baseline mixed scene load");

            const Json validDoc = Json::parse(read(validMixedPath));
            auto findComponentByType = [&](ComponentType type) -> Json {
                for (const auto& comp : validDoc.at(0).at("components")) {
                    if (comp.at("type").get<int>() == static_cast<int>(type)) {
                        return comp;
                    }
                }
                require(false, "Expected serialized component type in valid mixed scene");
                return Json{};
            };
            Json validBox = findComponentByType(ComponentType::COLLIDER);
            validBox["id"] = 901;
            Json validRb = findComponentByType(ComponentType::RIGID_BODY);
            validRb["id"] = 901;

            auto makeBadNode = [](Json components) {
                return Json{{"id", 900},
                            {"name", "malformed-mid-scene"},
                            {"tag", ""},
                            {"active", true},
                            {"position", {{"x", 80.0}, {"y", 0.0}}},
                            {"scale", {{"x", 1.0}, {"y", 1.0}}},
                            {"rotation", 0.0},
                            {"children", Json::array()},
                            {"components", std::move(components)}};
            };
            auto corruptBox = [&](auto&& mutator) {
                Json c = validBox;
                mutator(c);
                return Json::array({std::move(c)});
            };

            struct MalformedCase {
                const char* name;
                const char* expectedDiagnostic;
                Json components;
            };
            Json dupRb2 = validRb;
            dupRb2["id"] = 902;

            // Pre-allocation validation failure (duplicate slot) + partial-consumption failures
            // (each starts from a complete valid BoxCollider and corrupts exactly one field).
            const std::vector<MalformedCase> cases = {
                {"prealloc-duplicate-slot", "Unknown or duplicate component slot",
                 Json::array({validRb, std::move(dupRb2)})},
                {"partial-missing-colliderType", "colliderType",
                 corruptBox([](Json& c) { c.erase("colliderType"); })},
                {"partial-string-colliderType", "colliderType",
                 corruptBox([](Json& c) { c["colliderType"] = "box"; })},
                {"partial-float-colliderType", "colliderType",
                 corruptBox([](Json& c) { c["colliderType"] = 1.5; })},
                {"partial-oob-colliderType", "colliderType",
                 corruptBox([](Json& c) { c["colliderType"] = int64_t{1} << 40; })},
                {"partial-unknown-colliderType", "Unknown collider shape",
                 corruptBox([](Json& c) { c["colliderType"] = 99; })},
                {"partial-consumed-box-collisionGroup", "collider.collisionGroup",
                 corruptBox([](Json& c) { c["collisionGroup"] = -1; })},
            };

            for (const auto& tc : cases) {
                // Insert between holder and target so partial-consumption failures occur with both
                // already-consumed staged objects and unconsumed preallocated pool entries.
                Json doc = Json::array();
                doc.push_back(validDoc.at(0));
                doc.push_back(makeBadNode(tc.components));
                for (size_t i = 1; i < validDoc.size(); ++i) {
                    doc.push_back(validDoc.at(i));
                }
                const auto badPath = directory / "invalid-component.scene";
                write(badPath, doc);
                const std::string err = failure([&] { runtime.loadScene(badPath.string()); });
                require(err.find(tc.expectedDiagnostic) != std::string::npos,
                        std::string("Unexpected diagnostic for ") + tc.name + ": " + err);
                const auto [h, t, ref] = resolveLiveTriplet(tc.name);
                require(h == liveHolder && t == liveTarget && ref == liveRef,
                        std::string("Failed load must preserve live scene identity: ") + tc.name);
                runtime.simulateFrame(dt);
            }

            runtime.loadScene(validMixedPath.string());
            resolveLiveTriplet("Recovery valid load after rollbacks");
            runtime.simulateFrame(dt);
        }

        std::filesystem::remove_all(directory);
        std::cout << "[PASS] scene I/O contracts\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
