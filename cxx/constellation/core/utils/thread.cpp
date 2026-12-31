/**
 * @file
 * @brief Implementation of thread utilities
 *
 * @copyright Copyright (c) 2025 DESY and the Constellation authors.
 * This software is distributed under the terms of the EUPL-1.2 License, copied verbatim in the file "LICENSE.md".
 * SPDX-License-Identifier: EUPL-1.2
 */

#include "thread.hpp"

#include <cstddef>
#include <string_view>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <bit>
#include <limits>
#include <string>

#include <windows.h>
#elif defined(__linux__) || (defined(__APPLE__) && defined(__MACH__))
#include <array>
#include <cstring>

#include <pthread.h>
#endif

namespace constellation::utils {

#if defined(__linux__) || (defined(__APPLE__) && defined(__MACH__))
    namespace {
        // Avoid cutting a UTF-8 sequence in the middle when applying a byte limit.
        std::size_t name_length(std::string_view name, std::size_t limit) noexcept {
            auto length = name.size() < limit ? name.size() : limit;
            if(length < name.size()) {
                while(length > 0 && (static_cast<unsigned char>(name[length]) & 0xC0U) == 0x80U) {
                    --length;
                }
            }
            return length;
        }
    } // namespace
#endif

    void set_current_thread_name(std::string_view name) noexcept {
        name = name.substr(0, name.find('\0'));

#ifdef _WIN32
        using SetDescription = HRESULT(WINAPI*)(HANDLE, PCWSTR);
        static const auto set_description = []() noexcept -> SetDescription {
            // Windows 10 version 1607 exposes the function through KernelBase.
            auto module = GetModuleHandleW(L"Kernel32.dll");
            auto address = module != nullptr ? GetProcAddress(module, "SetThreadDescription") : nullptr;
            if(address == nullptr) {
                module = GetModuleHandleW(L"KernelBase.dll");
                address = module != nullptr ? GetProcAddress(module, "SetThreadDescription") : nullptr;
            }
            return address != nullptr ? std::bit_cast<SetDescription>(address) : nullptr;
        }();
        if(set_description == nullptr || name.size() > static_cast<std::size_t>(std::numeric_limits<int>::max())) {
            return;
        }
        if(name.empty()) {
            set_description(GetCurrentThread(), L"");
            return;
        }
        const auto size =
            MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, name.data(), static_cast<int>(name.size()), nullptr, 0);
        if(size <= 0) {
            return;
        }
        try {
            std::wstring wide_name(static_cast<std::size_t>(size), L'\0');
            if(MultiByteToWideChar(
                   CP_UTF8, MB_ERR_INVALID_CHARS, name.data(), static_cast<int>(name.size()), wide_name.data(), size) ==
               size) {
                set_description(GetCurrentThread(), wide_name.c_str());
            }
        } catch(...) {
            // Naming is best effort, including when allocation fails.
            return;
        }
#elif defined(__linux__) || (defined(__APPLE__) && defined(__MACH__))
#ifdef __linux__
        constexpr std::size_t buffer_size = 16;
#else
        // Darwin's MAXTHREADNAMESIZE includes the terminating null byte.
        constexpr std::size_t buffer_size = 64;
#endif
        std::array<char, buffer_size> buffer {};
        const auto length = name_length(name, buffer_size - 1);
        if(length > 0) {
            std::memcpy(buffer.data(), name.data(), length);
        }
#ifdef __linux__
        pthread_setname_np(pthread_self(), buffer.data());
#else
        pthread_setname_np(buffer.data());
#endif
#else
        (void)name;
#endif
    }

} // namespace constellation::utils
