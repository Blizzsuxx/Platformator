#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <stdexcept>
#include <type_traits>
#include <typeinfo>

#include <Eigen/Dense>
#include <SDL3/SDL.h>
#include <json.hpp>
#include "platformator/referenceresolver.h"
#include "platformator/scriptmetadata.h"

class Behavior;

namespace platformator
{
void registerScriptFactory(std::string_view typeName, Behavior *(*factory)());
void registerScriptDescriptorProvider(std::string_view typeName, ScriptDescriptorProvider provider);
void registerScriptInspectionProvider(std::string_view typeName, ScriptInspectionProvider provider);
ScriptInspectionResult inspectRegisteredScriptFields(std::string_view typeName, const Behavior &instance,
                                                     ScriptInspectionLimits limits = {});
Behavior *createRegisteredBehavior(std::string_view typeName);
nlohmann::json exportRegisteredBehaviorCatalog();
} // namespace platformator

namespace platformator_json_detail
{
template <typename T>
void resolveSerializedField(T &value, platformator::ReferenceResolver &resolver, std::string_view field,
                            bool templatesOnly = false)
{
    using Value = std::remove_cvref_t<T>;
    if constexpr (requires { value.resolve(resolver); })
    {
        if (templatesOnly)
        {
            if constexpr (!(requires { value.get(); } && std::is_same_v<decltype(value.get()), Template *>))
                return;
        }
        try
        {
            value.resolve(resolver);
        }
        catch (const std::exception &error)
        {
            throw std::runtime_error(std::string("Field '") + std::string(field) + "': " + error.what());
        }
    }
    else if constexpr (platformator::metadata_detail::IsOptional<Value>::value)
    {
        if (value.has_value())
        {
            resolveSerializedField(*value, resolver, field, templatesOnly);
        }
    }
    else if constexpr (platformator::metadata_detail::IsBoundedSequence<Value>::value)
    {
        std::size_t index = 0;
        for (auto &element : value)
        {
            const std::string indexedField = std::string(field) + "[" + std::to_string(index) + "]";
            resolveSerializedField(element, resolver, indexedField, templatesOnly);
            ++index;
        }
    }
}
} // namespace platformator_json_detail

// ============================================================================
// Internal Macro Machinery (SERIALIZABLE_SCRIPT expansion)
// ============================================================================

#define PLATFORMATOR_PARENS ()
#define PLATFORMATOR_EXPAND(...) PLATFORMATOR_EXPAND4(PLATFORMATOR_EXPAND4(PLATFORMATOR_EXPAND4(PLATFORMATOR_EXPAND4(__VA_ARGS__))))
#define PLATFORMATOR_EXPAND4(...) PLATFORMATOR_EXPAND3(PLATFORMATOR_EXPAND3(PLATFORMATOR_EXPAND3(PLATFORMATOR_EXPAND3(__VA_ARGS__))))
#define PLATFORMATOR_EXPAND3(...) PLATFORMATOR_EXPAND2(PLATFORMATOR_EXPAND2(PLATFORMATOR_EXPAND2(PLATFORMATOR_EXPAND2(__VA_ARGS__))))
#define PLATFORMATOR_EXPAND2(...) PLATFORMATOR_EXPAND1(PLATFORMATOR_EXPAND1(PLATFORMATOR_EXPAND1(PLATFORMATOR_EXPAND1(__VA_ARGS__))))
#define PLATFORMATOR_EXPAND1(...) __VA_ARGS__
#define PLATFORMATOR_FOR_EACH_HELPER(macro, first, ...)                                                                \
    macro(first) __VA_OPT__(PLATFORMATOR_FOR_EACH_AGAIN PLATFORMATOR_PARENS(macro, __VA_ARGS__))
#define PLATFORMATOR_FOR_EACH_AGAIN() PLATFORMATOR_FOR_EACH_HELPER
#define PLATFORMATOR_FOR_EACH(macro, ...)                                                                              \
    __VA_OPT__(PLATFORMATOR_EXPAND(PLATFORMATOR_FOR_EACH_HELPER(macro, __VA_ARGS__)))

#define PLATFORMATOR_CHECK_RESERVED_FIELD(field)                                                                       \
    static_assert(std::string_view(#field) != "type",                                                                  \
                  "SERIALIZABLE_SCRIPT field name 'type' is reserved for script serialization");
#define PLATFORMATOR_METADATA_FIELD_ITEM(field) platformator::describe_script_field(#field, &SelfType::field),
#define PLATFORMATOR_INSPECT_SCRIPT_FIELD(field)                                                                       \
    platformator::metadata_detail::append_script_field(result, #field, instance.field, limits);
#define PLATFORMATOR_RESOLVE_SERIALIZED_FIELD(field)                                                                   \
    platformator_json_detail::resolveSerializedField(field, resolver, #field);
#define PLATFORMATOR_RESOLVE_TEMPLATE_FIELD(field)                                                                     \
    platformator_json_detail::resolveSerializedField(field, resolver, #field, true);

#define PLATFORMATOR_SCRIPT_JSON_0(Type)                                                                               \
    friend void to_json(nlohmann::json &j, const Type &) { j = nlohmann::json::object(); }                             \
    friend void from_json(const nlohmann::json &, Type &) {}
#define PLATFORMATOR_SCRIPT_JSON_1(Type, ...) NLOHMANN_DEFINE_TYPE_INTRUSIVE_WITH_DEFAULT(Type, __VA_ARGS__)
#define PLATFORMATOR_PICK_SECOND(_1, second, ...) second
#define PLATFORMATOR_SCRIPT_JSON(Type, ...)                                                                            \
    PLATFORMATOR_PICK_SECOND(0 __VA_OPT__(, PLATFORMATOR_SCRIPT_JSON_1), PLATFORMATOR_SCRIPT_JSON_0)(                  \
        Type __VA_OPT__(, __VA_ARGS__))

#define SERIALIZABLE_SCRIPT(Type, ...)                                                                                 \
  public:                                                                                                              \
    static bool registerScriptType()                                                                                   \
    {                                                                                                                  \
        platformator::registerScriptFactory(#Type, []() -> Behavior * { return new Type(); });                         \
        platformator::registerScriptDescriptorProvider(#Type, &Type::platformatorDescribeScriptMetadata);              \
        platformator::registerScriptInspectionProvider(#Type, &Type::platformatorInspectScriptInstance);               \
        return true;                                                                                                   \
    }                                                                                                                  \
    inline static const bool platformatorRegisteredBehavior = registerScriptType();                                    \
    static platformator::ScriptDescriptor platformatorDescribeScriptMetadata()                                         \
    {                                                                                                                  \
        using SelfType = Type;                                                                                         \
        (void)sizeof(SelfType);                                                                                        \
        PLATFORMATOR_FOR_EACH(PLATFORMATOR_CHECK_RESERVED_FIELD, __VA_ARGS__)                                          \
        return platformator::ScriptDescriptor{                                                                         \
            #Type, true, {PLATFORMATOR_FOR_EACH(PLATFORMATOR_METADATA_FIELD_ITEM, __VA_ARGS__)}};                      \
    }                                                                                                                  \
    static platformator::ScriptInspectionResult platformatorInspectScriptFields(                                       \
        const Type &instance, const platformator::ScriptInspectionLimits &requestedLimits)                             \
    {                                                                                                                  \
        (void)instance;                                                                                                \
        platformator::ScriptInspectionResult result;                                                                   \
        result.providerAvailable = true;                                                                               \
        const auto limits = platformator::bounded_script_inspection_limits(requestedLimits);                           \
        (void)limits;                                                                                                  \
        PLATFORMATOR_FOR_EACH(PLATFORMATOR_INSPECT_SCRIPT_FIELD, __VA_ARGS__)                                          \
        return result;                                                                                                 \
    }                                                                                                                  \
    static platformator::ScriptInspectionResult platformatorInspectScriptInstance(                                     \
        const Behavior &instance, const platformator::ScriptInspectionLimits &limits)                                  \
    {                                                                                                                  \
        const auto *typed = dynamic_cast<const Type *>(&instance);                                                     \
        return typed != nullptr ? platformatorInspectScriptFields(*typed, limits)                                      \
                                : platformator::ScriptInspectionResult{};                                              \
    }                                                                                                                  \
    uint8_t getUpdateMask() const noexcept override                                                                    \
    {                                                                                                                  \
        return typeid(*this) == typeid(Type) ? platformator_detail::detectBehaviorUpdateMask<Type>()                   \
                                             : Behavior::getUpdateMask();                                              \
    }                                                                                                                  \
    PLATFORMATOR_SCRIPT_JSON(Type __VA_OPT__(, __VA_ARGS__))                                                           \
    void resolveTemplateAssets(platformator::ReferenceResolver &resolver) override                                     \
    {                                                                                                                  \
        (void)resolver;                                                                                                \
        PLATFORMATOR_FOR_EACH(PLATFORMATOR_RESOLVE_TEMPLATE_FIELD, __VA_ARGS__)                                        \
    }                                                                                                                  \
    void resolveReferences(platformator::ReferenceResolver &resolver) override                                         \
    {                                                                                                                  \
        (void)resolver;                                                                                                \
        PLATFORMATOR_FOR_EACH(PLATFORMATOR_RESOLVE_SERIALIZED_FIELD, __VA_ARGS__)                                      \
    }                                                                                                                  \
    std::string getTypeName() const override { return #Type; }                                                         \
    void serialize(nlohmann::json &j) const override                                                                   \
    {                                                                                                                  \
        to_json(j, *this);                                                                                             \
        j["type"] = getTypeName();                                                                                     \
    }                                                                                                                  \
    void deserialize(const nlohmann::json &j) override { from_json(j, *this); }                                        \
    Behavior *clone() const override { return new Type(*this); }

// ============================================================================
// Built-in JSON Serializers (SDL / Eigen value types)
// ============================================================================

inline void to_json(nlohmann::json &j, const SDL_FRect &rect)
{
    j = nlohmann::json{{"x", rect.x}, {"y", rect.y}, {"w", rect.w}, {"h", rect.h}};
}

inline void from_json(const nlohmann::json &j, SDL_FRect &rect)
{
    rect.x = j.at("x").get<float>();
    rect.y = j.at("y").get<float>();
    rect.w = j.at("w").get<float>();
    rect.h = j.at("h").get<float>();
}

NLOHMANN_JSON_NAMESPACE_BEGIN

template <> struct adl_serializer<Eigen::Vector2f>
{
    static void to_json(json &j, const Eigen::Vector2f &vec)
    {
        j = json{{"x", vec.x()}, {"y", vec.y()}};
    }

    static void from_json(const json &j, Eigen::Vector2f &vec)
    {
        vec.x() = j.at("x").get<float>();
        vec.y() = j.at("y").get<float>();
    }
};

NLOHMANN_JSON_NAMESPACE_END

inline void to_json(nlohmann::json &j, const SDL_FlipMode &flipMode)
{
    j = static_cast<int>(flipMode);
}

inline void from_json(const nlohmann::json &j, SDL_FlipMode &flipMode)
{
    if (!j.is_number_integer())
        throw std::invalid_argument("SDL_FlipMode must be an integer");
    const auto raw = j.get<int64_t>();
    constexpr int64_t validMask =
        static_cast<int64_t>(SDL_FLIP_HORIZONTAL) | static_cast<int64_t>(SDL_FLIP_VERTICAL);
    if (raw < 0 || (raw & ~validMask) != 0)
        throw std::invalid_argument("SDL_FlipMode value is out of range");
    flipMode = static_cast<SDL_FlipMode>(raw);
}
