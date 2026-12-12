#pragma once

#include <cmath>
#include <cstdint>
#include <json.hpp>
#include <limits>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <utility>

namespace platformator_detail {
template <typename IntT>
bool tryParseJsonInt(const nlohmann::json& value, IntT& out) noexcept {
    static_assert(std::is_integral_v<IntT> && !std::is_same_v<IntT, bool>,
                  "IntT must be a non-bool integer type");
    if (!value.is_number_integer()) {
        return false;
    }
    const auto assign = [&](auto number) {
        if (!std::in_range<IntT>(number)) {
            return false;
        }
        out = static_cast<IntT>(number);
        return true;
    };
    return value.is_number_unsigned() ? assign(value.get<std::uint64_t>())
                                      : assign(value.get<std::int64_t>());
}

template <typename IntT>
IntT parseCheckedJsonInt(const nlohmann::json& value, const std::string& fieldName,
                         const char* rangeText) {
    if (!value.is_number_integer()) {
        throw std::invalid_argument(fieldName + " must be an integer in " + rangeText);
    }
    IntT parsed{};
    if (!tryParseJsonInt(value, parsed)) {
        throw std::out_of_range(fieldName + " is outside " + rangeText);
    }
    return parsed;
}

template <typename IntT>
bool readOptionalJsonInt(const nlohmann::json& body, const char* key, IntT defaultValue,
                         IntT& out) noexcept {
    const auto it = body.find(key);
    if (it == body.end()) {
        out = defaultValue;
        return true;
    }
    return tryParseJsonInt(*it, out);
}

inline bool readOptionalJsonFloat(const nlohmann::json& body, const char* key, float defaultValue,
                                  float& out) noexcept {
    const auto it = body.find(key);
    if (it == body.end()) {
        out = defaultValue;
        return true;
    }
    if (it->is_boolean() || !it->is_number()) {
        return false;
    }
    const double raw = it->get<double>();
    if (!std::isfinite(raw) ||
        std::abs(raw) > static_cast<double>(std::numeric_limits<float>::max())) {
        return false;
    }
    out = static_cast<float>(raw);
    return true;
}

inline bool readOptionalJsonBool(const nlohmann::json& body, const char* key, bool defaultValue,
                                 bool& out) noexcept {
    const auto it = body.find(key);
    if (it == body.end()) {
        out = defaultValue;
        return true;
    }
    if (!it->is_boolean()) {
        return false;
    }
    out = it->get<bool>();
    return true;
}
}  // namespace platformator_detail
