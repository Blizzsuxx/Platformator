#pragma once

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shellapi.h>

#include <memory>
#include <stdexcept>
#include <string>
#include <vector>
#endif

namespace platformator_detail {
template <typename Run>
int withUtf8Arguments(int argc, char* argv[], Run run) {
#ifdef _WIN32
    std::unique_ptr<LPWSTR, decltype(&LocalFree)> wideArgs(
        CommandLineToArgvW(GetCommandLineW(), &argc), LocalFree);
    if (!wideArgs) {
        throw std::runtime_error("Cannot read the Windows command line");
    }

    std::vector<std::string> utf8;
    utf8.reserve(argc);
    for (int i = 0; i < argc; ++i) {
        const wchar_t* arg = wideArgs.get()[i];
        const int bytes = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, arg, -1,
                                              nullptr, 0, nullptr, nullptr);
        if (bytes == 0) {
            throw std::runtime_error("Cannot convert a command-line argument to UTF-8");
        }
        auto& value = utf8.emplace_back(bytes, '\0');
        if (WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, arg, -1, value.data(), bytes,
                                nullptr, nullptr) == 0) {
            throw std::runtime_error("Cannot convert a command-line argument to UTF-8");
        }
        value.pop_back();
    }

    std::vector<char*> args;
    args.reserve(utf8.size() + 1);
    for (auto& value : utf8) {
        args.push_back(value.data());
    }
    args.push_back(nullptr);
    argv = args.data();
#endif
    return run(argc, argv);
}
}  // namespace platformator_detail
