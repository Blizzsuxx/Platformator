#include "camerainterpretation.h"

#include <cmath>

namespace platformator_editor
{
namespace
{
std::optional<double> numeric_value(const Json *value) noexcept
{
    if (value == nullptr || !value->is_number())
        return std::nullopt;
    try
    {
        const double number = value->get<double>();
        return std::isfinite(number) ? std::optional<double>(number) : std::nullopt;
    }
    catch (...)
    {
        return std::nullopt;
    }
}

const Json *member(const Json &object, const char *key) noexcept
{
    if (!object.is_object())
        return nullptr;
    const auto found = object.find(key);
    return found == object.end() ? nullptr : &*found;
}

void interpret_dimension(const Json &component, const char *name, std::optional<double> &result,
                         bool &malformed) noexcept
{
    const Json *canonical = member(component, name);
    const auto canonicalValue = numeric_value(canonical);
    malformed = canonical != nullptr && !canonicalValue;
    if (canonicalValue)
        result = canonicalValue;
}
} // namespace

CameraDimensions interpret_camera_dimensions(const Json &component) noexcept
{
    CameraDimensions result;
    interpret_dimension(component, "width", result.width, result.widthMalformed);
    interpret_dimension(component, "height", result.height, result.heightMalformed);
    return result;
}
} // namespace platformator_editor
