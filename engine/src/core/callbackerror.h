#pragma once

#include <exception>

namespace platformator_detail {
// Finish the rest of a callback batch or cleanup before reporting its first failure.
template <typename Fn>
void captureFirstException(std::exception_ptr& first, Fn&& invoke) noexcept {
    try {
        invoke();
    } catch (...) {
        if (!first) {
            first = std::current_exception();
        }
    }
}
}  // namespace platformator_detail
