#pragma once

#include <SDL3/SDL.h>

#include <Eigen/Dense>
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <json.hpp>
#include <limits>
#include <list>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

#include "platformator/rigidbody.h"

namespace platformator_detail {
class TextureResource;
class AudioResource;
struct AnimationClipResource;
class TemplateResource;
template <class T> class AssetHandle;
}
template <typename T>
class ObjectReference;
class Animator;
class Audio;
class Behavior;
class BoxCollider;
class Camera;
class CircleCollider;
class Collider;
class ScriptComponent;
class Sprite;

namespace platformator {
enum class ScriptFieldKind {
    Boolean,
    SignedInteger,
    UnsignedInteger,
    Number,
    String,
    Enum,
    Vector2,
    Rectangle,
    Array,
    Optional,
    AssetReference,
    ObjectReference,
    OpaqueJson
};

struct ScriptEnumValue {
    std::string name;
    std::int64_t value = 0;
};

struct ScriptFieldDescriptor {
    std::string name;
    ScriptFieldKind kind = ScriptFieldKind::OpaqueJson;
    std::optional<std::string> minimum;
    std::optional<std::string> maximum;
    std::string targetType;
    bool nullable = false;
    std::vector<ScriptEnumValue> enumValues;
    std::shared_ptr<ScriptFieldDescriptor> element;
};

struct ScriptDescriptor {
    std::string name;
    bool fieldSchemaAvailable = false;
    std::vector<ScriptFieldDescriptor> fields;
};

using ScriptDescriptorProvider = ScriptDescriptor (*)();

struct ScriptInspectionLimits {
    std::size_t maxFields = 64;
    std::size_t maxStringBytes = 256;
    std::size_t maxArrayItems = 16;
    std::size_t maxOutputBytes = 16 * 1024;
};

struct ScriptFieldSnapshot {
    std::string name;
    std::string kind;
    bool available = false;
    bool truncated = false;
    nlohmann::json value;
    std::string unavailableReason;
};

struct ScriptInspectionResult {
    bool providerAvailable = false;
    bool outputTruncated = false;
    std::size_t omittedFieldCount = 0;
    std::size_t retainedOutputBytes = 0;
    std::vector<ScriptFieldSnapshot> fields;
};

// Accessors read declared members directly; they do not call
// Behavior::serialize() or retain the instance.
using ScriptInspectionProvider = ScriptInspectionResult (*)(const Behavior&,
                                                            const ScriptInspectionLimits&);

ScriptInspectionLimits bounded_script_inspection_limits(ScriptInspectionLimits limits) noexcept;

const char* script_field_kind_name(ScriptFieldKind kind) noexcept;
nlohmann::json script_field_descriptor_json(const ScriptFieldDescriptor& field);
nlohmann::json script_descriptor_json(const ScriptDescriptor& descriptor);

namespace metadata_detail {
template <typename T>
struct IsBoundedSequence : std::false_type {};

template <typename T, typename A>
struct IsBoundedSequence<std::vector<T, A>> : std::true_type {};

template <typename T, typename A>
struct IsBoundedSequence<std::deque<T, A>> : std::true_type {};

template <typename T, typename A>
struct IsBoundedSequence<std::list<T, A>> : std::true_type {};

template <typename T, std::size_t N>
struct IsBoundedSequence<std::array<T, N>> : std::true_type {};

template <typename T>
struct IsOptional : std::false_type {};

template <typename T>
struct IsOptional<std::optional<T>> : std::true_type {
    using Inner = T;
};

template <typename T>
struct IsObjectReference : std::false_type {};

template <typename T>
struct IsObjectReference<::ObjectReference<T>> : std::true_type {
    using Target = T;
};

template <typename T, typename = void>
struct IsAssetReference : std::false_type {};

template <typename T>
struct IsAssetReference<T, std::void_t<typename T::ResourceType>>
    : std::is_base_of<platformator_detail::AssetHandle<typename T::ResourceType>, T> {
    using Target = typename T::ResourceType;
};

template <typename T>
constexpr std::pair<std::string_view, std::string_view> object_type_names() noexcept {
    if constexpr (std::is_same_v<T, GameObject>) {
        return {"GameObject", "game_object"};
    } else if constexpr (std::is_same_v<T, Component>) {
        return {"Component", "component"};
    } else if constexpr (std::is_same_v<T, Camera>) {
        return {"Camera", "camera"};
    } else if constexpr (std::is_same_v<T, Collider>) {
        return {"Collider", "collider"};
    } else if constexpr (std::is_same_v<T, BoxCollider>) {
        return {"BoxCollider", "box_collider"};
    } else if constexpr (std::is_same_v<T, CircleCollider>) {
        return {"CircleCollider", "circle_collider"};
    } else if constexpr (std::is_same_v<T, Rigidbody>) {
        return {"Rigidbody", "rigidbody"};
    } else if constexpr (std::is_same_v<T, Sprite>) {
        return {"Sprite", "sprite"};
    } else if constexpr (std::is_same_v<T, Animator>) {
        return {"Animator", "animator"};
    } else if constexpr (std::is_same_v<T, Audio>) {
        return {"Audio", "audio"};
    } else if constexpr (std::is_same_v<T, ScriptComponent>) {
        return {"ScriptComponent", "script_component"};
    } else {
        return {"unknown", "object"};
    }
}

template <typename T>
constexpr std::string_view asset_target_name() noexcept {
    if constexpr (std::is_same_v<T, platformator_detail::TextureResource>) {
        return "Texture";
    } else if constexpr (std::is_same_v<T, platformator_detail::AudioResource>) {
        return "Audio";
    } else if constexpr (std::is_same_v<T, platformator_detail::AnimationClipResource>) {
        return "AnimationClip";
    } else if constexpr (std::is_same_v<T, platformator_detail::TemplateResource>) {
        return "Template";
    } else {
        return "Asset";
    }
}

template <typename T>
std::vector<ScriptEnumValue> known_enum_values() {
    if constexpr (std::is_same_v<T, BodyType>) {
        return {{"DYNAMIC", DYNAMIC}, {"STATIC", STATIC}, {"KINEMATIC", KINEMATIC}};
    } else if constexpr (std::is_same_v<T, SDL_FlipMode>) {
        return {{"NONE", SDL_FLIP_NONE},
                {"HORIZONTAL", SDL_FLIP_HORIZONTAL},
                {"VERTICAL", SDL_FLIP_VERTICAL},
                {"HORIZONTAL_AND_VERTICAL", SDL_FLIP_HORIZONTAL_AND_VERTICAL}};
    } else {
        return {};
    }
}

template <typename T>
constexpr ScriptFieldKind script_field_kind() noexcept {
    using V = std::remove_cvref_t<T>;
    if constexpr (std::is_same_v<V, bool>) {
        return ScriptFieldKind::Boolean;
    } else if constexpr (std::is_integral_v<V> && std::is_signed_v<V>) {
        return ScriptFieldKind::SignedInteger;
    } else if constexpr (std::is_integral_v<V> && std::is_unsigned_v<V>) {
        return ScriptFieldKind::UnsignedInteger;
    } else if constexpr (std::is_floating_point_v<V>) {
        return ScriptFieldKind::Number;
    } else if constexpr (std::is_same_v<V, std::string>) {
        return ScriptFieldKind::String;
    } else if constexpr (std::is_enum_v<V>) {
        return ScriptFieldKind::Enum;
    } else if constexpr (std::is_same_v<V, Eigen::Vector2f>) {
        return ScriptFieldKind::Vector2;
    } else if constexpr (std::is_same_v<V, SDL_FRect>) {
        return ScriptFieldKind::Rectangle;
    } else if constexpr (IsBoundedSequence<V>::value) {
        return ScriptFieldKind::Array;
    } else if constexpr (IsOptional<V>::value) {
        return ScriptFieldKind::Optional;
    } else if constexpr (IsObjectReference<V>::value) {
        return ScriptFieldKind::ObjectReference;
    } else if constexpr (IsAssetReference<V>::value) {
        return ScriptFieldKind::AssetReference;
    } else {
        return ScriptFieldKind::OpaqueJson;
    }
}

template <typename T>
ScriptFieldDescriptor describe_field(std::string_view name) {
    using V = std::remove_cvref_t<T>;
    ScriptFieldDescriptor d{std::string(name), script_field_kind<V>()};
    if constexpr (std::is_integral_v<V> && !std::is_same_v<V, bool>) {
        if constexpr (std::is_signed_v<V>) {
            d.minimum = std::to_string(static_cast<std::int64_t>(std::numeric_limits<V>::lowest()));
            d.maximum = std::to_string(static_cast<std::int64_t>(std::numeric_limits<V>::max()));
        } else {
            d.minimum = "0";
            d.maximum = std::to_string(static_cast<std::uint64_t>(std::numeric_limits<V>::max()));
        }
    } else if constexpr (std::is_enum_v<V>) {
        d.enumValues = known_enum_values<V>();
    } else if constexpr (IsBoundedSequence<V>::value) {
        d.element = std::make_shared<ScriptFieldDescriptor>(
            describe_field<typename V::value_type>("element"));
    } else if constexpr (IsOptional<V>::value) {
        d.nullable = true;
        d.element = std::make_shared<ScriptFieldDescriptor>(
            describe_field<typename IsOptional<V>::Inner>("value"));
    } else if constexpr (IsObjectReference<V>::value) {
        d.targetType = object_type_names<typename IsObjectReference<V>::Target>().first;
        d.nullable = true;
    } else if constexpr (IsAssetReference<V>::value) {
        d.targetType = asset_target_name<typename IsAssetReference<V>::Target>();
        d.nullable = true;
    }
    return d;
}

std::string bounded_utf8_prefix(std::string_view text, std::size_t byteLimit, bool& truncated);
nlohmann::json inspect_script_float(double value);
void commit_inspected_field(ScriptInspectionResult& result, const ScriptInspectionLimits& limits,
                            std::string_view name, ScriptFieldKind kind, bool available,
                            bool truncated, nlohmann::json value);

template <typename T>
nlohmann::json inspect_script_value(const T& value, const ScriptInspectionLimits& limits,
                                    bool& available, bool& truncated,
                                    std::size_t& remainingArrayItems,
                                    std::size_t& remainingStringBytes) {
    using Value = std::remove_cvref_t<T>;
    if constexpr (std::is_same_v<Value, bool>) {
        return value;
    } else if constexpr (std::is_integral_v<Value> && std::is_signed_v<Value>) {
        return static_cast<std::int64_t>(value);
    } else if constexpr (std::is_integral_v<Value> && std::is_unsigned_v<Value>) {
        return static_cast<std::uint64_t>(value);
    } else if constexpr (std::is_floating_point_v<Value>) {
        return inspect_script_float(static_cast<double>(value));
    } else if constexpr (std::is_same_v<Value, std::string>) {
        auto result = bounded_utf8_prefix(
            value, std::min(limits.maxStringBytes, remainingStringBytes), truncated);
        remainingStringBytes -= result.size();
        return result;
    } else if constexpr (std::is_enum_v<Value>) {
        const auto numeric = static_cast<std::underlying_type_t<Value>>(value);
        nlohmann::json result{{"value", numeric}};
        for (const auto& known : known_enum_values<Value>()) {
            if (known.value == static_cast<std::int64_t>(numeric)) {
                result["name"] = known.name;
                break;
            }
        }
        return result;
    } else if constexpr (std::is_same_v<Value, Eigen::Vector2f>) {
        return {{"x", inspect_script_float(static_cast<double>(value.x()))},
                {"y", inspect_script_float(static_cast<double>(value.y()))}};
    } else if constexpr (std::is_same_v<Value, SDL_FRect>) {
        return {{"x", inspect_script_float(static_cast<double>(value.x))},
                {"y", inspect_script_float(static_cast<double>(value.y))},
                {"w", inspect_script_float(static_cast<double>(value.w))},
                {"h", inspect_script_float(static_cast<double>(value.h))}};
    } else if constexpr (IsOptional<Value>::value) {
        return value ? inspect_script_value(*value, limits, available, truncated,
                                            remainingArrayItems, remainingStringBytes)
                     : nlohmann::json(nullptr);
    } else if constexpr (IsObjectReference<Value>::value) {
        const auto [targetName, kindName] =
            object_type_names<typename IsObjectReference<Value>::Target>();
        const auto handle = value.getHandle();
        const auto fileId = value.getReferencedId();
        nlohmann::json summary{
            {"target_kind", std::string(targetName)},
            {"state", handle ? (fileId ? "resolved" : "stale") : (fileId ? "unresolved" : "empty")},
            {"file_id", fileId ? nlohmann::json(*fileId) : nlohmann::json(nullptr)},
            {"handle", handle ? nlohmann::json{{"runtime_serial", handle.runtimeSerial},
                                               {"slot", handle.slot},
                                               {"generation", handle.generation},
                                               {"kind", std::string(kindName)}}
                              : nlohmann::json(nullptr)}};
        return summary;
    } else if constexpr (IsAssetReference<Value>::value) {
        const std::string targetKind(asset_target_name<typename IsAssetReference<Value>::Target>());
        if (!value.hasFilePath()) {
            return {{"target_kind", targetKind}, {"assigned", false}};
        }
        auto boundedPath =
            bounded_utf8_prefix(value.getFilePathView(),
                                std::min(limits.maxStringBytes, remainingStringBytes), truncated);
        remainingStringBytes -= boundedPath.size();
        return {{"target_kind", targetKind},
                {"assigned", true},
                {"runtime_serial", value.getRuntimeSerial()},
                {"path", boundedPath}};
    } else if constexpr (IsBoundedSequence<Value>::value) {
        nlohmann::json result = nlohmann::json::array();
        for (const auto& element : value) {
            if (remainingArrayItems == 0) {
                truncated = true;
                break;
            }
            --remainingArrayItems;
            bool elementAvailable = true;
            bool elementTruncated = false;
            auto item = inspect_script_value(element, limits, elementAvailable, elementTruncated,
                                             remainingArrayItems, remainingStringBytes);
            if (!elementAvailable) {
                available = false;
                return nullptr;
            }
            result.push_back(std::move(item));
            truncated = truncated || elementTruncated;
        }
        return result;
    } else {
        available = false;
        return nullptr;
    }
}

template <typename T>
void append_script_field(ScriptInspectionResult& result, std::string_view name, const T& value,
                         const ScriptInspectionLimits& limits) {
    if (result.fields.size() >= limits.maxFields || result.outputTruncated) {
        ++result.omittedFieldCount;
        result.outputTruncated = true;
        return;
    }
    bool available = true;
    bool truncated = false;
    std::size_t remainingArrayItems = limits.maxArrayItems;
    std::size_t remainingStringBytes = limits.maxStringBytes;
    auto jsonValue = inspect_script_value(value, limits, available, truncated, remainingArrayItems,
                                          remainingStringBytes);
    commit_inspected_field(result, limits, name, script_field_kind<T>(), available, truncated,
                           std::move(jsonValue));
}
}  // namespace metadata_detail

template <typename Owner, typename T>
ScriptFieldDescriptor describe_script_field(std::string_view name, T Owner::*) {
    return metadata_detail::describe_field<T>(name);
}
}  // namespace platformator
