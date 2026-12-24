#include "scene/scenecomponentio.h"

#include <cstdint>
#include <limits>
#include <memory>
#include <stdexcept>
#include <string>

#include "assets/assetaccess.h"
#include "core/inputvalidation.h"
#include "core/jsonvalidation.h"
#include "platformator/animationclip.h"
#include "platformator/animator.h"
#include "platformator/audio.h"
#include "platformator/boxcollider.h"
#include "platformator/camera.h"
#include "platformator/circlecollider.h"
#include "platformator/collider.h"
#include "platformator/gameobject.h"
#include "platformator/rigidbody.h"
#include "platformator/runtime.h"
#include "platformator/scriptcomponent.h"
#include "platformator/scriptregistration.h"
#include "platformator/sprite.h"
#include "platformator/texture.h"
#include "scene/referenceresolver.h"

namespace {
void validate_frame_duration_json(const nlohmann::json& frame, std::size_t index) {
    if (!frame.is_object() || !frame.contains("duration") || !frame["duration"].is_number()) {
        throw std::runtime_error("animation frame " + std::to_string(index) +
                                 " requires a numeric duration");
    }
    const double durationValue = frame["duration"].get<double>();
    if (!is_valid_animation_frame_duration(durationValue) ||
        durationValue > static_cast<double>(std::numeric_limits<float>::max()) ||
        static_cast<float>(durationValue) <= 0.0f) {
        throw std::runtime_error("animation frame " + std::to_string(index) +
                                 " duration must convert to a finite positive float");
    }
}

void validate_clip_timing(const nlohmann::json& document) {
    if (!document.is_object() || !document.contains("frames") || !document["frames"].is_array()) {
        throw std::runtime_error("animation clip requires a frame array");
    }
    for (std::size_t index = 0; index < document["frames"].size(); ++index) {
        validate_frame_duration_json(document["frames"][index], index);
    }
}

void validate_clip_timing(const platformator_detail::AnimationClipResource& clip) {
    for (std::size_t index = 0; index < clip.frames.size(); ++index) {
        if (!is_valid_animation_frame_duration(clip.frames[index].duration)) {
            throw std::runtime_error("animation frame " + std::to_string(index) +
                                     " duration must be finite and positive");
        }
    }
}

nlohmann::json serializeColliderBase(const Collider& collider) {
    return nlohmann::json{{"id", collider.getId()},
                          {"offset", collider.getOffset()},
                          {"trigger", collider.getIsTrigger()},
                          {"collisionGroup", collider.getCollisionGroup()},
                          {"type", ComponentType::COLLIDER},
                          {"colliderType", collider.getColliderType()},
                          {"collisionMask", collider.getCollisionMask()}};
}

using platformator_detail::parseCheckedJsonInt;
constexpr auto intRange = "[int_min, int_max]";

void deserializeColliderBase(const nlohmann::json& j, Collider& collider) {
    collider.setId(parseCheckedJsonInt<int>(j.at("id"), "collider.id", intRange));
    collider.setOffset(j.at("offset").get<Eigen::Vector2f>());
    collider.setIsTrigger(j.at("trigger").get<bool>());
    collider.setCollisionGroup(parseCheckedJsonInt<uint64_t>(
        j.at("collisionGroup"), "collider.collisionGroup", "[0, uint64_max]"));
    collider.setCollisionMask(parseCheckedJsonInt<uint64_t>(
        j.at("collisionMask"), "collider.collisionMask", "[0, uint64_max]"));
}

template <typename T>
void pushComponentIfPresent(nlohmann::json& components, const GameObject& gameObject) {
    if (const T* component = gameObject.getComponent<T>()) {
        components.push_back(*component);
    }
}

template <typename T>
void deserializeWithActiveRuntime(const nlohmann::json& j, T& target) {
    platformator_detail::ActiveReferenceResolver resolver(platformator::Runtime::current());
    deserialize(j, target, resolver);
}

template <typename T>
void fillPool(platformator_detail::PreallocatedPool<std::unique_ptr<T>>& pool, size_t count) {
    pool.items.reserve(count);
    for (size_t i = 0; i < count; ++i) {
        pool.items.push_back(std::make_unique<T>());
    }
}

template <typename T>
std::unique_ptr<Component> readComponent(
    const nlohmann::json& entry,
    platformator_detail::PreallocatedPool<std::unique_ptr<T>>* pool = nullptr) {
    auto component = pool != nullptr ? pool->take() : std::make_unique<T>();
    from_json(entry, *component);
    return component;
}

template <typename T>
std::unique_ptr<Component> readComponent(const nlohmann::json& entry,
                                         platformator::ReferenceResolver& resolver) {
    auto component = std::make_unique<T>();
    deserialize(entry, *component, resolver);
    return component;
}
}  // namespace

// --- Animation files ---

void to_json(nlohmann::json& j, const AnimationFrame& frame) {
    if (platformator_detail::AssetAccess::isExpired(frame.region.texture)) {
        throw std::logic_error("Cannot save an animation frame with an expired texture");
    }
    j = nlohmann::json{{"duration", frame.duration},
                       {"sourceRect", frame.region.sourceRect},
                       {"hasSourceRect", frame.region.hasSourceRect},
                       {"textureWrapperFilePath", frame.region.texture.getFilePathView()}};
}

namespace {
void deserializeValidatedFrame(const nlohmann::json& j, AnimationFrame& frame,
                               platformator::ReferenceResolver& resolver) {
    const float validatedDuration = static_cast<float>(j.at("duration").get<double>());
    j.at("hasSourceRect").get_to(frame.region.hasSourceRect);
    j.at("sourceRect").get_to(frame.region.sourceRect);
    frame.duration = validatedDuration;
    Texture texture(j.at("textureWrapperFilePath").get<std::string>());
    texture.resolve(resolver);
    frame.region.texture = std::move(texture);
}
}  // namespace

void deserialize(const nlohmann::json& j, AnimationFrame& frame,
                 platformator::ReferenceResolver& resolver) {
    validate_frame_duration_json(j, 0);
    deserializeValidatedFrame(j, frame, resolver);
}

void platformator_detail::to_json(nlohmann::json& j, const AnimationClipResource& clip) {
    validate_clip_timing(clip);
    j = nlohmann::json{
        {"frames", clip.frames}, {"loop", clip.loop}, {"filePath", clip.getFilePath()}};
}

void deserialize(const nlohmann::json& j, platformator_detail::AnimationClipResource& clip,
                 platformator::ReferenceResolver& resolver) {
    validate_clip_timing(j);
    std::vector<AnimationFrame> parsedFrames;
    parsedFrames.reserve(j.at("frames").size());
    for (const auto& frameJson : j.at("frames")) {
        parsedFrames.emplace_back();
        deserializeValidatedFrame(frameJson, parsedFrames.back(), resolver);
    }
    bool loop = false;
    j.at("loop").get_to(loop);

    std::string filePath;
    j.at("filePath").get_to(filePath);

    clip.setFilePath(std::move(filePath));
    clip.frames = std::move(parsedFrames);
    clip.loop = loop;
}

void from_json(const nlohmann::json& j, AnimationFrame& frame) {
    deserializeWithActiveRuntime(j, frame);
}

void platformator_detail::from_json(const nlohmann::json& j, AnimationClipResource& clip) {
    deserializeWithActiveRuntime(j, clip);
}

// --- Animator ---

void to_json(nlohmann::json& j, const Animator& animator) {
    const auto& currentClip = animator.getCurrentClip();
    j = nlohmann::json{{"id", animator.getId()},
                       {"currentFrameIndex", animator.getCurrentFrameIndex()},
                       {"playbackSpeed", animator.getPlaybackSpeed()},
                       {"playing", animator.getIsPlaying()},
                       {"finished", animator.finished},
                       {"type", ComponentType::ANIMATOR},
                       {"animationClipFilePath", currentClip.getFilePathView()}};
}

void deserialize(const nlohmann::json& j, Animator& animator,
                 platformator::ReferenceResolver& resolver) {
    animator.setId(parseCheckedJsonInt<int>(j.at("id"), "animator.id", intRange));

    AnimationClip clip(j.at("animationClipFilePath").get<std::string>());
    clip.resolve(resolver);
    animator.setCurrentClip(clip);

    animator.setCurrentFrameIndex(parseCheckedJsonInt<size_t>(
        j.at("currentFrameIndex"), "animator.currentFrameIndex", "[0, size_max]"));
    animator.setPlaybackSpeed(j.at("playbackSpeed").get<float>());
    animator.finished = j.value("finished", false);
    bool playing;
    j.at("playing").get_to(playing);
    if (playing) {
        animator.resume();
    } else {
        animator.pause();
    }
}

// --- Audio ---

void to_json(nlohmann::json& j, const Audio& audio) {
    j = nlohmann::json{
        {"id", audio.getId()},          {"filePath", audio.getFilePath()},
        {"gain", audio.getGain()},      {"loopCount", audio.getLoopCount()},
        {"type", ComponentType::AUDIO}, {"autoPlay", audio.getAutoPlay()},
    };
}

void deserialize(const nlohmann::json& j, Audio& audio, platformator::ReferenceResolver& resolver) {
    audio.setId(parseCheckedJsonInt<int>(j.at("id"), "audio.id", intRange));

    AudioClip sound(j.at("filePath").get<std::string>());
    sound.resolve(resolver);
    audio.setAudio(std::move(sound));

    audio.setGain(j.at("gain").get<float>());
    audio.setLoopCount(parseCheckedJsonInt<int>(j.at("loopCount"), "audio.loopCount", intRange));

    bool autoPlay;
    j.at("autoPlay").get_to(autoPlay);
    audio.setAutoPlay(autoPlay);
}

// --- Colliders ---

void to_json(nlohmann::json& j, const BoxCollider& boxCollider) {
    j = serializeColliderBase(boxCollider);
    j["width"] = boxCollider.getWidthWithoutScale();
    j["height"] = boxCollider.getHeightWithoutScale();
}

void from_json(const nlohmann::json& j, BoxCollider& boxCollider) {
    boxCollider.setWidth(j.at("width").get<float>());
    boxCollider.setHeight(j.at("height").get<float>());
    deserializeColliderBase(j, boxCollider);
}

void to_json(nlohmann::json& j, const CircleCollider& circleCollider) {
    j = serializeColliderBase(circleCollider);
    j["radius"] = circleCollider.getRadiusWithoutScale();
}

void from_json(const nlohmann::json& j, CircleCollider& circleCollider) {
    circleCollider.setRadius(j.at("radius").get<float>());
    deserializeColliderBase(j, circleCollider);
}

// --- Camera ---

void to_json(nlohmann::json& j, const Camera& camera) {
    j = nlohmann::json{{"id", camera.getId()},
                       {"width", camera.getWidth()},
                       {"height", camera.getHeight()},
                       {"type", ComponentType::CAMERA}};
}

void from_json(const nlohmann::json& j, Camera& camera) {
    const float width = j.at("width").get<float>();
    const float height = j.at("height").get<float>();
    platformator_detail::positive(width, "camera.width");
    platformator_detail::positive(height, "camera.height");
    camera.setId(parseCheckedJsonInt<int>(j.at("id"), "camera.id", intRange));
    camera.setWidth(width);
    camera.setHeight(height);
}

// --- Rigidbody ---

void to_json(nlohmann::json& j, const Rigidbody& rigidbody) {
    j = nlohmann::json{{"id", rigidbody.getId()},
                       {"velocity", rigidbody.getVelocity()},
                       {"force", rigidbody.getForce()},
                       {"mass", rigidbody.getMass()},
                       {"angularVelocity", rigidbody.getAngularVelocity()},
                       {"torque", rigidbody.getTorque()},
                       {"friction", rigidbody.getFriction()},
                       {"restitution", rigidbody.getRestitution()},
                       {"bodyType", rigidbody.getBodyType()},
                       {"type", ComponentType::RIGID_BODY},
                       {"gravity", rigidbody.getGravity()}};
}

void from_json(const nlohmann::json& j, Rigidbody& rigidbody) {
    const auto bodyType =
        parseCheckedJsonInt<std::uint8_t>(j.at("bodyType"), "rigidbody.bodyType", "[0, 255]");
    if (bodyType > BodyType::KINEMATIC) {
        throw std::invalid_argument("Unknown rigidbody.bodyType");
    }
    rigidbody.setId(parseCheckedJsonInt<int>(j.at("id"), "rigidbody.id", intRange));
    rigidbody.setBodyType(static_cast<BodyType>(bodyType));
    rigidbody.setGravity(j.at("gravity").get<bool>());
    rigidbody.setVelocity(j.at("velocity").get<Eigen::Vector2f>());
    rigidbody.setForce(j.at("force").get<Eigen::Vector2f>());
    rigidbody.setMass(j.at("mass").get<float>());
    rigidbody.setAngularVelocity(j.at("angularVelocity").get<float>());
    rigidbody.setTorque(j.at("torque").get<float>());
    rigidbody.setFriction(j.at("friction").get<float>());
    rigidbody.setRestitution(j.at("restitution").get<float>());
}

// --- ScriptComponent ---

void to_json(nlohmann::json& j, const ScriptComponent& scriptComponent) {
    j["id"] = scriptComponent.getId();
    j["behaviors"] = nlohmann::json::array();
    const auto serialize = [&](Behavior* behavior) {
        nlohmann::json behaviorJson;
        behavior->serialize(behaviorJson);
        j["behaviors"].push_back(behaviorJson);
    };
    for (auto* behavior : scriptComponent.getBehaviors()) {
        serialize(behavior);
    }
    for (auto* behavior : scriptComponent.getPendingBehaviors()) {
        serialize(behavior);
    }
    j["type"] = ComponentType::SCRIPT;
}

void from_json(const nlohmann::json& j, ScriptComponent& scriptComponent) {
    const auto& behaviors = j.at("behaviors");
    if (!behaviors.is_array()) {
        throw std::invalid_argument("ScriptComponent behaviors must be a JSON array");
    }
    scriptComponent.setId(parseCheckedJsonInt<int>(j.at("id"), "script.id", intRange));
    for (const auto& behaviorJson : behaviors) {
        std::string type = behaviorJson.at("type").get<std::string>();
        std::unique_ptr<Behavior> behavior(platformator::createRegisteredBehavior(type));
        if (!behavior) {
            throw std::runtime_error("Unknown behavior type: " + type);
        }
        behavior->deserialize(behaviorJson);
        scriptComponent.addBehavior(behavior.get());
        behavior.release();
    }
}

// --- Sprite ---

void to_json(nlohmann::json& j, const Sprite& sprite) {
    const SDL_Color color = sprite.getColor();
    j["id"] = sprite.getId();
    j["textureFilePath"] = sprite.getTextureRegion().texture.getFilePathView();
    j["flip"] = sprite.getFlip();
    j["width"] = sprite.getWidthWithoutScale();
    j["height"] = sprite.getHeightWithoutScale();
    j["zOrder"] = sprite.getZOrder();
    j["color"] = {{"r", color.r}, {"g", color.g}, {"b", color.b}, {"a", color.a}};
    j["sourceRectEnabled"] = sprite.hasSourceRect();
    if (sprite.hasSourceRect()) {
        j["sourceRect"] = *sprite.getSourceRect();
    }
    j["type"] = ComponentType::SPRITE;
}

void deserialize(const nlohmann::json& j, Sprite& sprite,
                 platformator::ReferenceResolver& resolver) {
    std::int32_t zOrder = 0;
    if (const auto found = j.find("zOrder"); found != j.end()) {
        zOrder =
            parseCheckedJsonInt<std::int32_t>(*found, "Sprite zOrder", "[-2147483648, 2147483647]");
    }

    SDL_Color color{255, 255, 255, 255};
    if (const auto foundColor = j.find("color"); foundColor != j.end()) {
        if (!foundColor->is_object()) {
            throw std::invalid_argument(
                "Sprite color must be a JSON object with r, g, b, and a in [0, 255]");
        }
        const auto parseChannel = [&](const char* channelName) -> std::uint8_t {
            const auto ch = foundColor->find(channelName);
            const std::string field = std::string("Sprite color.") + channelName;
            if (ch == foundColor->end()) {
                throw std::invalid_argument(field + " must be an integer in [0, 255]");
            }
            return parseCheckedJsonInt<std::uint8_t>(*ch, field, "[0, 255]");
        };
        color.r = parseChannel("r");
        color.g = parseChannel("g");
        color.b = parseChannel("b");
        color.a = parseChannel("a");
    }

    const std::string filePath = j.at("textureFilePath").get<std::string>();
    const SDL_FlipMode flip = j.at("flip").get<SDL_FlipMode>();
    const float width = j.at("width").get<float>();
    const float height = j.at("height").get<float>();
    const bool sourceRectEnabled = j.at("sourceRectEnabled").get<bool>();
    SDL_FRect sourceRect{};
    if (sourceRectEnabled) {
        sourceRect = j.at("sourceRect").get<SDL_FRect>();
    }

    TextureRegion region;
    region.texture.setFilePath(filePath);
    region.texture.resolve(resolver);
    if (sourceRectEnabled) {
        region.setSourceRect(sourceRect);
    }

    sprite.setId(parseCheckedJsonInt<int>(j.at("id"), "sprite.id", intRange));
    sprite.setTextureRegion(region);
    sprite.setFlip(flip);
    sprite.setWidth(width);
    sprite.setHeight(height);
    sprite.setZOrder(zOrder);
    sprite.setColor(color);
}

void from_json(const nlohmann::json& j, Sprite& sprite) {
    deserializeWithActiveRuntime(j, sprite);
}

platformator_detail::PreallocatedComponents::PreallocatedComponents(size_t rigidbodyCount,
                                                                    size_t boxColliderCount,
                                                                    size_t circleColliderCount) {
    fillPool(rigidbodies, rigidbodyCount);
    fillPool(boxColliders, boxColliderCount);
    fillPool(circleColliders, circleColliderCount);
}

platformator_detail::PreallocatedComponents::~PreallocatedComponents() = default;

std::unique_ptr<Component> platformator_detail::deserializeComponent(
    const nlohmann::json& entry, platformator::ReferenceResolver& resolver,
    PreallocatedComponents* preallocated) {
    switch (parseCheckedJsonInt<int>(entry.at("type"), "component.type", intRange)) {
        case ANIMATOR:
            return readComponent<Animator>(entry, resolver);
        case AUDIO:
            return readComponent<Audio>(entry, resolver);
        case CAMERA:
            return readComponent<Camera>(entry);
        case COLLIDER:
            switch (parseCheckedJsonInt<int>(entry.at("colliderType"), "colliderType", intRange)) {
                case static_cast<int>(ColliderType::BoxCollider):
                    return readComponent<BoxCollider>(
                        entry, preallocated ? &preallocated->boxColliders : nullptr);
                case static_cast<int>(ColliderType::CircleCollider):
                    return readComponent<CircleCollider>(
                        entry, preallocated ? &preallocated->circleColliders : nullptr);
                default:
                    throw std::invalid_argument("Unknown collider shape");
            }
        case RIGID_BODY:
            return readComponent<Rigidbody>(
                entry, preallocated ? &preallocated->rigidbodies : nullptr);
        case SCRIPT:
            return readComponent<ScriptComponent>(entry);
        case SPRITE:
            return readComponent<Sprite>(entry, resolver);
        default:
            throw std::invalid_argument("Unknown component type");
    }
}

// --- GameObject ---

void to_json(nlohmann::json& j, const GameObject& gameObject) {
    j = nlohmann::json{
        {"id", gameObject.getId()},         {"rotation", gameObject.getRotation()},
        {"active", gameObject.getActive()}, {"position", gameObject.getLocalPosition()},
        {"scale", gameObject.getScale()},   {"name", gameObject.getName()},
        {"tag", gameObject.getTag()}};

    j["children"] = nlohmann::json::array();
    for (const GameObject* child : gameObject.getChildren()) {
        j["children"].push_back(*child);
    }

    auto& components = j["components"] = nlohmann::json::array();
    if (const Collider* collider = gameObject.getComponent<Collider>()) {
        if (collider->getColliderType() == ColliderType::BoxCollider) {
            components.push_back(*static_cast<const BoxCollider*>(collider));
        } else if (collider->getColliderType() == ColliderType::CircleCollider) {
            components.push_back(*static_cast<const CircleCollider*>(collider));
        }
    }
    pushComponentIfPresent<Rigidbody>(components, gameObject);
    pushComponentIfPresent<Sprite>(components, gameObject);
    pushComponentIfPresent<Animator>(components, gameObject);
    pushComponentIfPresent<ScriptComponent>(components, gameObject);
    pushComponentIfPresent<Camera>(components, gameObject);
    pushComponentIfPresent<Audio>(components, gameObject);
}
