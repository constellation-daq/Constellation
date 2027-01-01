/**
 * @file
 * @brief Thread utility implementation
 *
 * @copyright Copyright (c) 2026 DESY and the Constellation authors
 * This software is distributed under the terms of the EUPL-1.2 License, copied verbatim in the file "LICENSE.md".
 * SPDX-License-Identifier: EUPL-1.2
 */

#include "thread.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <string_view>

#if defined(__linux__) || defined(__APPLE__)
#include <pthread.h>
#elif defined(_WIN32)
#include <bit>
#include <limits>
#include <string>

#include <windows.h>
#endif

namespace {

    // Validate the entire input and find the longest complete UTF-8 prefix within the byte limit.
    bool valid_name(std::string_view name, std::size_t limit, std::size_t& prefix) noexcept {
        prefix = 0;
        for(std::size_t pos = 0; pos < name.size();) {
            const auto first = static_cast<unsigned char>(name[pos]);
            std::size_t width = 0;
            if(first > 0 && first < 0x80) {
                width = 1;
            } else if(first >= 0xC2 && first <= 0xDF) {
                width = 2;
            } else if(first >= 0xE0 && first <= 0xEF) {
                width = 3;
            } else if(first >= 0xF0 && first <= 0xF4) {
                width = 4;
            } else {
                return false;
            }
            if(width > name.size() - pos) {
                return false;
            }
            for(std::size_t i = 1; i < width; ++i) {
                const auto byte = static_cast<unsigned char>(name[pos + i]);
                if(byte < 0x80 || byte > 0xBF) {
                    return false;
                }
            }
            if(width >= 3) {
                const auto second = static_cast<unsigned char>(name[pos + 1]);
                if((first == 0xE0 && second < 0xA0) || (first == 0xED && second >= 0xA0) ||
                   (first == 0xF0 && second < 0x90) || (first == 0xF4 && second >= 0x90)) {
                    return false;
                }
            }
            pos += width;
            if(pos <= limit) {
                prefix = pos;
            }
        }
        return true;
    }

#ifdef _WIN32
    using SetThreadDescriptionFunction = HRESULT(WINAPI*)(HANDLE, PCWSTR);

    SetThreadDescriptionFunction thread_description_function() noexcept {
        // Older Windows 10 releases expose the function through KernelBase only.
        const auto module = GetModuleHandleW(L"KernelBase.dll");
        if(module == nullptr) {
            return nullptr;
        }
        const auto address = GetProcAddress(module, "SetThreadDescription");
        return address == nullptr ? nullptr : std::bit_cast<SetThreadDescriptionFunction>(address);
    }
#endif

} // namespace

void constellation::utils::set_current_thread_name(std::string_view name) noexcept {
    if(name.empty()) {
        return;
    }

#ifdef __linux__
    constexpr std::size_t limit = 15;
#elif defined(__APPLE__)
    constexpr std::size_t limit = 63;
#else
    const auto limit = name.size();
#endif

    std::size_t prefix = 0;
    if(!valid_name(name, limit, prefix) || prefix == 0) {
        return;
    }

#if defined(__linux__) || defined(__APPLE__)
    std::array<char, 64> buffer {};
    std::copy_n(name.begin(), prefix, buffer.begin());
#ifdef __linux__
    pthread_setname_np(pthread_self(), buffer.data());
#else
    pthread_setname_np(buffer.data());
#endif
#elif defined(_WIN32)
    if(name.size() > static_cast<std::size_t>((std::numeric_limits<int>::max)())) {
        return;
    }
    const auto set_description = thread_description_function();
    if(set_description == nullptr) {
        return;
    }
    try {
        const auto length = static_cast<int>(name.size());
        const auto size = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, name.data(), length, nullptr, 0);
        if(size <= 0) {
            return;
        }
        std::wstring wide(static_cast<std::size_t>(size), L'\0');
        if(MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, name.data(), length, wide.data(), size) != size) {
            return;
        }
        set_description(GetCurrentThread(), wide.c_str());
    } catch(...) {
        // Naming is best effort, including when allocation fails.
    }
#endif
}
