/**
 * @file
 * @brief Tests for operating-system thread names
 *
 * @copyright Copyright (c) 2026 DESY and the Constellation authors
 * This software is distributed under the terms of the EUPL-1.2 License, copied verbatim in the file "LICENSE.md".
 * SPDX-License-Identifier: EUPL-1.2
 */

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <thread>

#include <catch2/catch_test_macros.hpp>

#include "constellation/core/utils/thread.hpp"

#if defined(__linux__) || defined(__APPLE__)
#include <array>

#include <pthread.h>
#elif defined(_WIN32)
#include <bit>

#include <windows.h>
#endif

using constellation::utils::set_current_thread_name;

namespace {

#ifdef _WIN32
    using GetThreadDescriptionFunction = HRESULT(WINAPI*)(HANDLE, PWSTR*);

    GetThreadDescriptionFunction get_description_function() {
        const auto module = GetModuleHandleW(L"KernelBase.dll");
        if(module == nullptr) {
            return nullptr;
        }
        const auto address = GetProcAddress(module, "GetThreadDescription");
        return address == nullptr ? nullptr : std::bit_cast<GetThreadDescriptionFunction>(address);
    }
#endif

    std::optional<std::string> current_name() {
#if defined(__linux__) || defined(__APPLE__)
        std::array<char, 64> buffer {};
        if(pthread_getname_np(pthread_self(), buffer.data(), buffer.size()) != 0) {
            return std::nullopt;
        }
        return std::string(buffer.data());
#elif defined(_WIN32)
        const auto get_description = get_description_function();
        if(get_description == nullptr) {
            return std::nullopt;
        }
        PWSTR description = nullptr;
        if(FAILED(get_description(GetCurrentThread(), &description))) {
            return std::nullopt;
        }
        if(description == nullptr) {
            return std::string {};
        }
        const auto size = WideCharToMultiByte(CP_UTF8, 0, description, -1, nullptr, 0, nullptr, nullptr);
        std::string result;
        if(size > 0) {
            result.resize(static_cast<std::size_t>(size));
            if(WideCharToMultiByte(CP_UTF8, 0, description, -1, result.data(), size, nullptr, nullptr) == size) {
                result.pop_back();
            } else {
                LocalFree(description);
                return std::nullopt;
            }
        } else {
            LocalFree(description);
            return std::nullopt;
        }
        LocalFree(description);
        return result;
#else
        return std::nullopt;
#endif
    }

    std::optional<std::string> name_worker(std::string_view name) {
        std::optional<std::string> result;
        std::jthread worker([&] {
            set_current_thread_name("worker-before");
            set_current_thread_name(name);
            result = current_name();
        });
        worker.join();
        return result;
    }

} // namespace

// NOLINTBEGIN(misc-use-anonymous-namespace)
TEST_CASE("Current thread naming", "[core][thread]") {
#if !defined(__linux__) && !defined(__APPLE__) && !defined(_WIN32)
    SKIP("Thread naming is not supported on this platform");
#endif
#ifdef _WIN32
    if(get_description_function() == nullptr ||
       GetProcAddress(GetModuleHandleW(L"KernelBase.dll"), "SetThreadDescription") == nullptr) {
        SKIP("Thread description API is unavailable");
    }
#endif
    const auto parent_name = current_name();
    REQUIRE(parent_name.has_value());
    REQUIRE(name_worker("worker-name") == "worker-name");
    REQUIRE(current_name() == parent_name);

    // Empty or malformed names leave the existing name intact.
    REQUIRE(name_worker("") == "worker-before");
    REQUIRE(name_worker(std::string_view {"bad\0name", 8}) == "worker-before");
    REQUIRE(name_worker("\xC0\xAF") == "worker-before");
    REQUIRE(name_worker("\xED\xA0\x80") == "worker-before");
    REQUIRE(name_worker("\xF4\x90\x80\x80") == "worker-before");

#if defined(__linux__) || defined(__APPLE__)
#ifdef __linux__
    constexpr std::size_t limit = 15;
#else
    constexpr std::size_t limit = 63;
#endif
    const std::string maximum(limit, 'a');
    REQUIRE(name_worker(maximum) == maximum);
    REQUIRE(name_worker(maximum + "tail") == maximum);
    const std::string prefix(limit - 1, 'b');
    REQUIRE(name_worker(prefix + "\xC3\xA9") == prefix);
    const std::string complete(limit - 2, 'c');
    REQUIRE(name_worker(complete + "\xC3\xA9" + "tail") == complete + "\xC3\xA9");
#elif defined(_WIN32)
    const std::string long_name = std::string(128, 'a') + "\xC3\xA9";
    REQUIRE(name_worker(long_name) == long_name);
#endif
    REQUIRE(current_name() == parent_name);
}
// NOLINTEND(misc-use-anonymous-namespace)
