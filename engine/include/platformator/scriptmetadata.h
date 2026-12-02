#pragma once

#include <array>
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <list>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

#include <Eigen/Dense>
#include <SDL3/SDL.h>
#include <json.hpp>

#include "platformator/rigidbody.h"

template <typename T> class AssetReference;
template <typename T> class ObjectReference;
struct AnimationClip;
class Animator;
class Audio;
class AudioWrapper;
class Behavior;
class BoxCollider;
class Camera;
class CircleCollider;
class Collider;
class ScriptComponent;
class Sprite;
class Template;
class TextureWrapper;

namespace platformator
{
enum class ScriptFieldKind
{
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

struct ScriptEnumValue
{
    std::string name;
    std::int64_t value = 0;
};

struct ScriptFieldDescriptor
{
    std::string name;
    ScriptFieldKind kind = ScriptFieldKind::OpaqueJson;
    std::optional<std::string> minimum;
    std::optional<std::string> maximum;
    std::string targetType;
    bool nullable = false;
    std::vector<ScriptEnumValue> enumValues;
    std::shared_ptr<ScriptFieldDescriptor> element;
};

struct ScriptDescriptor
{
    std::string name;
    bool fieldSchemaAvailable = false;
    std::vector<ScriptFieldDescriptor> fields;
};

using ScriptDescriptorProvider = ScriptDescriptor (*)();

struct ScriptInspectionLimits
{
    std::size_t maxFields = 64;
    std::size_t maxStringBytes = 256;
    std::size_t maxArrayItems = 16;
    std::size_t maxOutputBytes = 16 * 1024;
};

struct ScriptFieldSnapshot
{
    std::string name;
    std::string kind;
    bool available = false;
    bool truncated = false;
    nlohmann::json value;
    std::string unavailableReason;
};

struct ScriptInspectionResult
{
    bool providerAvailable = false;
    bool outputTruncated = false;
    std::size_t omittedFieldCount = 0;
    std::size_t retainedOutputBytes = 0;
    std::vector<ScriptFieldSnapshot> fields;
};

// Accessors read declared members directly; they do not call
// Behavior::serialize() or retain the instance.
using ScriptInspectionProvider = ScriptInspectionResult (*)(const Behavior &, const ScriptInspectionLimits &);

ScriptInspectionLimits bounded_script_inspection_limits(ScriptInspectionLimits limits) noexcept;

const char *script_field_kind_name(ScriptFieldKind kind) noexcept;
nlohmann::json script_field_descriptor_json(const ScriptFieldDescriptor &field);
nlohmann::json script_descriptor_json(const ScriptDescriptor &descriptor);

namespace metadata_detail
{
// ============================================================================
// Field Descriptor Traits (editor schema)
// ============================================================================

template <ScriptFieldKind Kind> struct SimpleScriptFieldTraits
{
    static constexpr ScriptFieldKind kind = Kind;
    static ScriptFieldDescriptor describe(std::string_view name)
    {
        return {std::string(name), kind};
    }
};

template <typename T, typename Enable = void>
struct ScriptFieldTraits : SimpleScriptFieldTraits<ScriptFieldKind::OpaqueJson>
{
};

template <> struct ScriptFieldTraits<bool> : SimpleScriptFieldTraits<ScriptFieldKind::Boolean>
{
};

template <typename T> struct ScriptFieldTraits<T, std::enable_if_t<std::is_integral_v<T> && std::is_signed_v<T>>>
{
    static constexpr ScriptFieldKind kind = ScriptFieldKind::SignedInteger;
    static ScriptFieldDescriptor describe(std::string_view name)
    {
        ScriptFieldDescriptor descriptor{std::string(name), kind};
        descriptor.minimum = std::to_string(static_cast<std::int64_t>(std::numeric_limits<T>::lowest()));
        descriptor.maximum = std::to_string(static_cast<std::int64_t>(std::numeric_limits<T>::max()));
        return descriptor;
    }
};

template <typename T>
struct ScriptFieldTraits<T, std::enable_if_t<std::is_integral_v<T> && std::is_unsigned_v<T> &&
                                              !std::is_same_v<T, bool>>>
{
    static constexpr ScriptFieldKind kind = ScriptFieldKind::UnsignedInteger;
    static ScriptFieldDescriptor describe(std::string_view name)
    {
        ScriptFieldDescriptor descriptor{std::string(name), kind};
        descriptor.minimum = "0";
        descriptor.maximum = std::to_string(static_cast<std::uint64_t>(std::numeric_limits<T>::max()));
        return descriptor;
    }
};

template <typename T>
struct ScriptFieldTraits<T, std::enable_if_t<std::is_floating_point_v<T>>>
    : SimpleScriptFieldTraits<ScriptFieldKind::Number>
{
};

template <> struct ScriptFieldTraits<std::string> : SimpleScriptFieldTraits<ScriptFieldKind::String>
{
};

template <typename T> std::vector<ScriptEnumValue> known_enum_values()
{
    return {};
}

template <> inline std::vector<ScriptEnumValue> known_enum_values<BodyType>()
{
    return {{"DYNAMIC", DYNAMIC}, {"STATIC", STATIC}, {"KINEMATIC", KINEMATIC}};
}

template <> inline std::vector<ScriptEnumValue> known_enum_values<SDL_FlipMode>()
{
    return {{"NONE", SDL_FLIP_NONE}, {"HORIZONTAL", SDL_FLIP_HORIZONTAL},
            {"VERTICAL", SDL_FLIP_VERTICAL}, {"HORIZONTAL_AND_VERTICAL", SDL_FLIP_HORIZONTAL_AND_VERTICAL}};
}

template <typename T> struct ScriptFieldTraits<T, std::enable_if_t<std::is_enum_v<T>>>
{
    static constexpr ScriptFieldKind kind = ScriptFieldKind::Enum;
    static ScriptFieldDescriptor describe(std::string_view name)
    {
        ScriptFieldDescriptor descriptor{std::string(name), kind};
        descriptor.enumValues = known_enum_values<T>();
        return descriptor;
    }
};

template <> struct ScriptFieldTraits<Eigen::Vector2f> : SimpleScriptFieldTraits<ScriptFieldKind::Vector2>
{
};

template <> struct ScriptFieldTraits<SDL_FRect> : SimpleScriptFieldTraits<ScriptFieldKind::Rectangle>
{
};

template <typename T> struct IsBoundedSequence : std::false_type
{
};
template <typename T, typename Allocator>
struct IsBoundedSequence<std::vector<T, Allocator>> : std::true_type
{
};
template <typename T, typename Allocator>
struct IsBoundedSequence<std::deque<T, Allocator>> : std::true_type
{
};
template <typename T, typename Allocator>
struct IsBoundedSequence<std::list<T, Allocator>> : std::true_type
{
};
template <typename T, std::size_t Size>
struct IsBoundedSequence<std::array<T, Size>> : std::true_type
{
};

template <typename T> struct ScriptFieldTraits<T, std::enable_if_t<IsBoundedSequence<T>::value>>
{
    static constexpr ScriptFieldKind kind = ScriptFieldKind::Array;
    static ScriptFieldDescriptor describe(std::string_view name)
    {
        ScriptFieldDescriptor descriptor{std::string(name), kind};
        descriptor.element =
            std::make_shared<ScriptFieldDescriptor>(ScriptFieldTraits<typename T::value_type>::describe("element"));
        return descriptor;
    }
};

template <typename T> struct ScriptFieldTraits<std::optional<T>>
{
    static constexpr ScriptFieldKind kind = ScriptFieldKind::Optional;
    static ScriptFieldDescriptor describe(std::string_view name)
    {
        ScriptFieldDescriptor descriptor{std::string(name), kind};
        descriptor.nullable = true;
        descriptor.element = std::make_shared<ScriptFieldDescriptor>(ScriptFieldTraits<T>::describe("value"));
        return descriptor;
    }
};

template <typename T> struct ObjectTargetName
{
    static constexpr std::string_view value = "unknown";
};

template <> struct ObjectTargetName<GameObject>
{
    static constexpr std::string_view value = "GameObject";
};
template <> struct ObjectTargetName<Component>
{
    static constexpr std::string_view value = "Component";
};
template <> struct ObjectTargetName<Camera>
{
    static constexpr std::string_view value = "Camera";
};
template <> struct ObjectTargetName<Collider>
{
    static constexpr std::string_view value = "Collider";
};
template <> struct ObjectTargetName<BoxCollider>
{
    static constexpr std::string_view value = "BoxCollider";
};
template <> struct ObjectTargetName<CircleCollider>
{
    static constexpr std::string_view value = "CircleCollider";
};
template <> struct ObjectTargetName<Rigidbody>
{
    static constexpr std::string_view value = "Rigidbody";
};
template <> struct ObjectTargetName<Sprite>
{
    static constexpr std::string_view value = "Sprite";
};
template <> struct ObjectTargetName<Animator>
{
    static constexpr std::string_view value = "Animator";
};
template <> struct ObjectTargetName<Audio>
{
    static constexpr std::string_view value = "Audio";
};
template <> struct ObjectTargetName<ScriptComponent>
{
    static constexpr std::string_view value = "ScriptComponent";
};

template <typename T> struct ObjectHandleKindName
{
    static constexpr std::string_view value = "object";
};
template <> struct ObjectHandleKindName<GameObject>
{
    static constexpr std::string_view value = "game_object";
};
template <> struct ObjectHandleKindName<Component>
{
    static constexpr std::string_view value = "component";
};
template <> struct ObjectHandleKindName<Camera>
{
    static constexpr std::string_view value = "camera";
};
template <> struct ObjectHandleKindName<Collider>
{
    static constexpr std::string_view value = "collider";
};
template <> struct ObjectHandleKindName<BoxCollider>
{
    static constexpr std::string_view value = "box_collider";
};
template <> struct ObjectHandleKindName<CircleCollider>
{
    static constexpr std::string_view value = "circle_collider";
};
template <> struct ObjectHandleKindName<Rigidbody>
{
    static constexpr std::string_view value = "rigidbody";
};
template <> struct ObjectHandleKindName<Sprite>
{
    static constexpr std::string_view value = "sprite";
};
template <> struct ObjectHandleKindName<Animator>
{
    static constexpr std::string_view value = "animator";
};
template <> struct ObjectHandleKindName<Audio>
{
    static constexpr std::string_view value = "audio";
};
template <> struct ObjectHandleKindName<ScriptComponent>
{
    static constexpr std::string_view value = "script_component";
};

template <typename T> struct AssetTargetName
{
    static constexpr std::string_view value = "Asset";
};
template <> struct AssetTargetName<TextureWrapper>
{
    static constexpr std::string_view value = "Texture";
};
template <> struct AssetTargetName<AudioWrapper>
{
    static constexpr std::string_view value = "Audio";
};
template <> struct AssetTargetName<AnimationClip>
{
    static constexpr std::string_view value = "AnimationClip";
};

template <> struct AssetTargetName<Template>
{
    static constexpr std::string_view value = "Template";
};

template <typename T> struct ScriptFieldTraits<ObjectReference<T>>
{
    static constexpr ScriptFieldKind kind = ScriptFieldKind::ObjectReference;
    static ScriptFieldDescriptor describe(std::string_view name)
    {
        ScriptFieldDescriptor descriptor{std::string(name), kind};
        descriptor.targetType = ObjectTargetName<T>::value;
        descriptor.nullable = true;
        return descriptor;
    }
};

template <typename T> struct ScriptFieldTraits<AssetReference<T>>
{
    static constexpr ScriptFieldKind kind = ScriptFieldKind::AssetReference;
    static ScriptFieldDescriptor describe(std::string_view name)
    {
        ScriptFieldDescriptor descriptor{std::string(name), kind};
        descriptor.targetType = AssetTargetName<T>::value;
        descriptor.nullable = true;
        return descriptor;
    }
};

template <typename Owner, typename T> ScriptFieldDescriptor describe_script_field(std::string_view name,
                                                                                    T Owner::*)
{
    return ScriptFieldTraits<std::remove_cv_t<T>>::describe(name);
}

// ============================================================================
// Runtime Field Inspection (read-only, bounded)
// ============================================================================

template <typename T> struct IsOptional : std::false_type
{
};
template <typename T> struct IsOptional<std::optional<T>> : std::true_type
{
};

template <typename T> struct IsObjectReference : std::false_type
{
};
template <typename T> struct IsObjectReference<::ObjectReference<T>> : std::true_type
{
    using Target = T;
};

template <typename T> struct IsAssetReference : std::false_type
{
};
template <typename T> struct IsAssetReference<::AssetReference<T>> : std::true_type
{
    using Target = T;
};

std::string bounded_utf8_prefix(std::string_view text, std::size_t byteLimit, bool &truncated);
nlohmann::json inspect_script_float(double value);

template <typename T>
nlohmann::json inspect_script_value(const T &value, const ScriptInspectionLimits &limits,
                                    bool &available, bool &truncated,
                                    std::size_t &remainingArrayItems,
                                    std::size_t &remainingStringBytes)
{
    using Value = std::remove_cvref_t<T>;
    if constexpr (std::is_same_v<Value, bool>)
        return value;
    else if constexpr (std::is_integral_v<Value> && std::is_signed_v<Value>)
        return static_cast<std::int64_t>(value);
    else if constexpr (std::is_integral_v<Value> && std::is_unsigned_v<Value>)
        return static_cast<std::uint64_t>(value);
    else if constexpr (std::is_floating_point_v<Value>)
        return inspect_script_float(static_cast<double>(value));
    else if constexpr (std::is_same_v<Value, std::string>)
    {
        auto result = bounded_utf8_prefix(value, std::min(limits.maxStringBytes, remainingStringBytes), truncated);
        remainingStringBytes -= result.size();
        return result;
    }
    else if constexpr (std::is_enum_v<Value>)
    {
        using Underlying = std::underlying_type_t<Value>;
        const auto numeric = static_cast<Underlying>(value);
        nlohmann::json result{{"value", numeric}};
        for (const auto &known : known_enum_values<Value>())
            if (static_cast<std::int64_t>(known.value) == static_cast<std::int64_t>(numeric))
            {
                result["name"] = known.name;
                break;
            }
        return result;
    }
    else if constexpr (std::is_same_v<Value, Eigen::Vector2f>)
        return nlohmann::json{{"x", inspect_script_float(static_cast<double>(value.x()))},
                              {"y", inspect_script_float(static_cast<double>(value.y()))}};
    else if constexpr (std::is_same_v<Value, SDL_FRect>)
        return nlohmann::json{{"x", inspect_script_float(static_cast<double>(value.x))},
                              {"y", inspect_script_float(static_cast<double>(value.y))},
                              {"w", inspect_script_float(static_cast<double>(value.w))},
                              {"h", inspect_script_float(static_cast<double>(value.h))}};
    else if constexpr (IsOptional<Value>::value)
    {
        if (!value)
            return nullptr;
        return inspect_script_value(*value, limits, available, truncated,
                                    remainingArrayItems, remainingStringBytes);
    }
    else if constexpr (IsObjectReference<Value>::value)
    {
        const auto handle = value.getHandle();
        const auto fileId = value.getReferencedId();
        nlohmann::json summary{
            {"target_kind", std::string(ObjectTargetName<typename IsObjectReference<Value>::Target>::value)},
            {"state", handle ? (fileId ? "resolved" : "stale") : (fileId ? "unresolved" : "empty")},
            {"file_id", fileId ? nlohmann::json(*fileId) : nlohmann::json(nullptr)}};
        if (handle)
            summary["handle"] = {
                {"runtime_serial", handle.runtimeSerial},
                {"slot", handle.slot},
                {"generation", handle.generation},
                {"kind", std::string(ObjectHandleKindName<typename IsObjectReference<Value>::Target>::value)}};
        else
            summary["handle"] = nullptr;
        return summary;
    }
    else if constexpr (IsAssetReference<Value>::value)
    {
        const std::string targetKind(AssetTargetName<typename IsAssetReference<Value>::Target>::value);
        if (!value.hasFilePath())
            return nlohmann::json{{"target_kind", targetKind}, {"assigned", false}};
        auto boundedPath = bounded_utf8_prefix(value.getFilePathView(),
            std::min(limits.maxStringBytes, remainingStringBytes), truncated);
        remainingStringBytes -= boundedPath.size();
        return nlohmann::json{{"target_kind", targetKind},
                              {"assigned", true}, {"runtime_serial", value.getRuntimeSerial()},
                              {"path", boundedPath}};
    }
    else if constexpr (IsBoundedSequence<Value>::value)
    {
        nlohmann::json result = nlohmann::json::array();
        for (const auto &element : value)
        {
            if (remainingArrayItems == 0)
            {
                truncated = true;
                break;
            }
            --remainingArrayItems;
            bool elementAvailable = true;
            bool elementTruncated = false;
            auto item = inspect_script_value(element, limits, elementAvailable, elementTruncated,
                                             remainingArrayItems, remainingStringBytes);
            if (!elementAvailable)
            {
                available = false;
                return nullptr;
            }
            result.push_back(std::move(item));
            truncated = truncated || elementTruncated;
        }
        return result;
    }
    else
    {
        available = false;
        return nullptr;
    }
}

template <typename T>
void append_script_field(ScriptInspectionResult &result, std::string_view name, const T &value,
                         const ScriptInspectionLimits &requestedLimits)
{
    const auto limits = bounded_script_inspection_limits(requestedLimits);
    if (result.fields.size() >= limits.maxFields || result.outputTruncated)
    {
        ++result.omittedFieldCount;
        result.outputTruncated = true;
        return;
    }

    using Value = std::remove_cvref_t<T>;
    bool available = true;
    bool truncated = false;
    std::size_t remainingArrayItems = limits.maxArrayItems;
    std::size_t remainingStringBytes = limits.maxStringBytes;
    auto jsonValue = inspect_script_value(value, limits, available, truncated,
                                          remainingArrayItems, remainingStringBytes);
    const auto reason = available ? std::string{} :
        std::string("field type is not allowlisted for read-only inspection");
    const std::string_view kindName(script_field_kind_name(ScriptFieldTraits<Value>::kind));
    const std::size_t projectedBytes = name.size() + kindName.size() +
        reason.size() + jsonValue.dump().size() + 64;
    if (result.retainedOutputBytes >= limits.maxOutputBytes ||
        projectedBytes > limits.maxOutputBytes - result.retainedOutputBytes)
    {
        ++result.omittedFieldCount;
        result.outputTruncated = true;
        return;
    }
    result.fields.push_back({std::string(name), std::string(kindName), available,
                             truncated, std::move(jsonValue), reason});
    result.retainedOutputBytes += projectedBytes;
}

} // namespace metadata_detail

template <typename Owner, typename T> ScriptFieldDescriptor describe_script_field(std::string_view name,
                                                                                  T Owner::*member)
{
    return metadata_detail::describe_script_field(name, member);
}
} // namespace platformator
