#include "platformator/scriptmetadata.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace platformator {
ScriptInspectionLimits bounded_script_inspection_limits(ScriptInspectionLimits limits) noexcept {
    limits.maxFields = std::min<std::size_t>(limits.maxFields, 64);
    limits.maxStringBytes = std::min<std::size_t>(limits.maxStringBytes, 1024);
    limits.maxArrayItems = std::min<std::size_t>(limits.maxArrayItems, 32);
    limits.maxOutputBytes = std::clamp<std::size_t>(limits.maxOutputBytes, 256, 64 * 1024);
    return limits;
}

namespace metadata_detail {
std::string bounded_utf8_prefix(std::string_view text, std::size_t byteLimit, bool& truncated) {
    std::string result;
    result.reserve(std::min(text.size(), byteLimit));
    constexpr std::string_view replacement = "\xef\xbf\xbd";
    std::size_t offset = 0;
    while (offset < text.size()) {
        const auto first = static_cast<unsigned char>(text[offset]);
        std::size_t width = 1;
        if (first >= 0xc2 && first <= 0xdf) {
            width = 2;
        } else if (first >= 0xe0 && first <= 0xef) {
            width = 3;
        } else if (first >= 0xf0 && first <= 0xf4) {
            width = 4;
        }

        const bool validLeading = first <= 0x7f || (first >= 0xc2 && first <= 0xf4);
        bool valid = validLeading && offset + width <= text.size();
        for (std::size_t index = 1; valid && index < width; ++index) {
            const auto continuation = static_cast<unsigned char>(text[offset + index]);
            valid = continuation >= 0x80 && continuation <= 0xbf;
        }
        if (valid && width == 3) {
            const auto second = static_cast<unsigned char>(text[offset + 1]);
            valid = !((first == 0xe0 && second < 0xa0) || (first == 0xed && second >= 0xa0));
        }
        if (valid && width == 4) {
            const auto second = static_cast<unsigned char>(text[offset + 1]);
            valid = !((first == 0xf0 && second < 0x90) || (first == 0xf4 && second >= 0x90));
        }

        const auto appendWidth = valid ? width : replacement.size();
        if (appendWidth > byteLimit - result.size()) {
            truncated = true;
            break;
        }
        if (valid) {
            result.append(text.substr(offset, width));
        } else {
            result.append(replacement);
        }
        offset += valid ? width : 1;
    }
    return result;
}

nlohmann::json inspect_script_float(double value) {
    if (std::isfinite(value)) {
        return value;
    }
    if (std::isnan(value)) {
        return "NaN";
    }
    return value < 0.0 ? nlohmann::json("-Infinity") : nlohmann::json("Infinity");
}

void commit_inspected_field(ScriptInspectionResult& result, const ScriptInspectionLimits& limits,
                            std::string_view name, ScriptFieldKind kind, bool available,
                            bool truncated, nlohmann::json value) {
    const std::string reason =
        available ? std::string{}
                  : std::string("field type is not allowlisted for read-only inspection");
    const std::string_view kindName(script_field_kind_name(kind));
    const std::size_t projectedBytes =
        name.size() + kindName.size() + reason.size() + value.dump().size() + 64;
    if (result.retainedOutputBytes >= limits.maxOutputBytes ||
        projectedBytes > limits.maxOutputBytes - result.retainedOutputBytes) {
        ++result.omittedFieldCount;
        result.outputTruncated = true;
        return;
    }
    result.fields.push_back(
        {std::string(name), std::string(kindName), available, truncated, std::move(value), reason});
    result.retainedOutputBytes += projectedBytes;
}
}  // namespace metadata_detail

const char* script_field_kind_name(ScriptFieldKind kind) noexcept {
    switch (kind) {
        case ScriptFieldKind::Boolean:
            return "boolean";
        case ScriptFieldKind::SignedInteger:
            return "signed_integer";
        case ScriptFieldKind::UnsignedInteger:
            return "unsigned_integer";
        case ScriptFieldKind::Number:
            return "number";
        case ScriptFieldKind::String:
            return "string";
        case ScriptFieldKind::Enum:
            return "enum";
        case ScriptFieldKind::Vector2:
            return "vector2";
        case ScriptFieldKind::Rectangle:
            return "rectangle";
        case ScriptFieldKind::Array:
            return "array";
        case ScriptFieldKind::Optional:
            return "optional";
        case ScriptFieldKind::AssetReference:
            return "asset_reference";
        case ScriptFieldKind::ObjectReference:
            return "object_reference";
        case ScriptFieldKind::OpaqueJson:
            return "opaque_json";
    }
    return "opaque_json";
}

nlohmann::json script_field_descriptor_json(const ScriptFieldDescriptor& field) {
    nlohmann::json result{{"name", field.name}, {"kind", script_field_kind_name(field.kind)}};
    if (field.minimum) {
        result["minimum"] = *field.minimum;
    }
    if (field.maximum) {
        result["maximum"] = *field.maximum;
    }
    if (!field.targetType.empty()) {
        result["target"] = field.targetType;
    }
    if (field.nullable) {
        result["nullable"] = true;
    }
    if (!field.enumValues.empty()) {
        result["enum_values"] = nlohmann::json::array();
        for (const auto& value : field.enumValues) {
            result["enum_values"].push_back({{"name", value.name}, {"value", value.value}});
        }
    }
    if (field.element) {
        result["element"] = script_field_descriptor_json(*field.element);
    }
    return result;
}

nlohmann::json script_descriptor_json(const ScriptDescriptor& descriptor) {
    nlohmann::json fields = nlohmann::json::array();
    if (descriptor.fieldSchemaAvailable) {
        for (const auto& field : descriptor.fields) {
            fields.push_back(script_field_descriptor_json(field));
        }
    }
    return {{"name", descriptor.name},
            {"field_schema_available", descriptor.fieldSchemaAvailable},
            {"fields", std::move(fields)}};
}
}  // namespace platformator
