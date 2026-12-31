/**
 * @copyright Copyright (c) 2024 DESY and the Constellation authors.
 * This software is distributed under the terms of the EUPL-1.2 License, copied verbatim in the file "LICENSE.md".
 * SPDX-License-Identifier: EUPL-1.2
 */

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <future>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <variant>
#include <vector>

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include <catch2/matchers/catch_matchers_exception.hpp>
#include <catch2/matchers/catch_matchers_range_equals.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>
#include <msgpack.hpp>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <bit>
#include <memory>

#include <windows.h>
#elif defined(__linux__) || (defined(__APPLE__) && defined(__MACH__))
#include <pthread.h>
#endif

#include "constellation/core/utils/casts.hpp"
#include "constellation/core/utils/enum.hpp"
#include "constellation/core/utils/env.hpp"
#include "constellation/core/utils/exceptions.hpp"
#include "constellation/core/utils/msgpack.hpp"
#include "constellation/core/utils/std_future.hpp"
#include "constellation/core/utils/thread.hpp"
#include "constellation/core/utils/timers.hpp"
#include "constellation/core/utils/type.hpp"

using namespace Catch::Matchers;
using namespace constellation::utils;

namespace test {
    // NOLINTBEGIN(misc-use-internal-linkage)
    class TestClass {};
    enum class TestEnum : std::uint8_t {
        A = '\x01',
    };
    // NOLINTEND(misc-use-internal-linkage)
}; // namespace test

// NOLINTBEGIN(cert-err58-cpp,misc-use-anonymous-namespace)

TEST_CASE("Stopwatch Timer", "[core]") {
    using namespace std::chrono_literals;
    auto timer = StopwatchTimer();
    timer.start();
    std::this_thread::sleep_for(50ms);
    timer.stop();
    REQUIRE(timer.duration() >= 50ms);
}

TEST_CASE("Timeout Timer", "[core]") {
    using namespace std::chrono_literals;
    auto timer = TimeoutTimer(200ms);
    timer.reset();
    REQUIRE_FALSE(timer.timeoutReached());
    std::this_thread::sleep_for(200ms);
    REQUIRE(timer.timeoutReached());
    REQUIRE(timer.startTime() < std::chrono::steady_clock::now());
}

TEST_CASE("Test demangle", "[core]") {
    // std::vector
    using Vector = std::vector<int>;
    REQUIRE_THAT(demangle<Vector>(), Equals("std::vector<int>"));
    // std::array
    using Array = std::array<double, 1>;
    REQUIRE_THAT(demangle<Array>(), Equals("std::array<double, 1>"));
    // std::map
    using Map = std::map<char, char>;
    REQUIRE_THAT(demangle<Map>(), Equals("std::map<char, char>"));
    // std::string and std::string_view
    REQUIRE_THAT(demangle<std::string>(), Equals("std::string"));
    REQUIRE_THAT(demangle<std::string_view>(), Equals("std::string_view"));
    // std::chrono::system_clock::time_point
    REQUIRE_THAT(demangle<std::chrono::system_clock::time_point>(), Equals("std::chrono::system_clock::time_point"));
    // std::monostate
    REQUIRE_THAT(demangle<std::monostate>(), Equals("std::monostate"));
    // Custom class
    REQUIRE_THAT(demangle<test::TestClass>(), Equals("test::TestClass"));
    // Nesting
    using Nested = std::vector<std::map<std::string, std::array<std::chrono::system_clock::time_point, 123>>>;
    REQUIRE_THAT(demangle<Nested>(),
                 Equals("std::vector<std::map<std::string, std::array<std::chrono::system_clock::time_point, 123>>>"));
}

TEST_CASE("Enum names", "[core]") {
    // Scoped enum
    enum class Color : std::uint8_t { RED = 0x1, BLUE = 0x2, GREEN = 0x4 };
    REQUIRE_THAT(enum_name(Color::RED), Equals("RED"));
    REQUIRE_THAT(enum_names<Color>(), RangeEquals(std::array<std::string_view, 3>({"RED", "BLUE", "GREEN"})));
    // Unscoped enum (works also as flag)
    // NOLINTNEXTLINE(cppcoreguidelines-use-enum-class)
    enum ColorMix : std::uint8_t { WHITE = 0x0, RED = 0x1, BLUE = 0x2, GREEN = 0x4 };
    REQUIRE_THAT(enum_name(ColorMix::WHITE), Equals("WHITE"));
    REQUIRE_THAT(enum_name(ColorMix::RED | ColorMix::BLUE), Equals("RED|BLUE"));
}

TEST_CASE("Msgpack enum", "[core]") {
    msgpack::sbuffer sbuf {};
    std::size_t offset = 0;
    // Pack and unpack valid enum
    const auto valid_enum = test::TestEnum::A;
    msgpack_pack(sbuf, std::to_underlying(valid_enum));
    const auto valid_enum_unpack = msgpack_unpack_to_enum<test::TestEnum>(to_char_ptr(sbuf.data()), sbuf.size(), offset);
    REQUIRE(valid_enum_unpack == valid_enum);
    // Pack and unpack invalid enum
    const auto invalid_enum = static_cast<test::TestEnum>('\x03');
    msgpack_pack(sbuf, std::to_underlying(invalid_enum));
    REQUIRE_THROWS_MATCHES(msgpack_unpack_to_enum<test::TestEnum>(to_char_ptr(sbuf.data()), sbuf.size(), offset),
                           MsgpackUnpackError,
                           Message("Type error for test::TestEnum: value out of range"));
}

TEST_CASE("Msgpack unpack limits", "[core]") {
    // Array header indicating more elements than the buffer can hold
    const std::string array_header = "\xdd\xff\xff\xff\xff";
    REQUIRE_THROWS_MATCHES(msgpack_unpack_to<std::vector<int>>(array_header.data(), array_header.size()),
                           MsgpackUnpackError,
                           Message("Error unpacking data: array size overflow"));
    // Arrays nested deeper than allowed
    const std::string nested = std::string(65, '\x91') + '\x00';
    REQUIRE_THROWS_MATCHES(msgpack_unpack_to<int>(nested.data(), nested.size()),
                           MsgpackUnpackError,
                           Message("Error unpacking data: depth size overflow"));
}

TEST_CASE("Env resolution controller", "[core]") {

    // Set an environment variable
#ifdef _WIN32
    _putenv("CNSTLN_TEST_KEY=value");
#else
    setenv("CNSTLN_TEST_KEY", "value", 1); // NOLINT(concurrency-mt-unsafe,misc-include-cleaner)
#endif

    REQUIRE_THAT(resolve_controller_env("$_{CNSTLN_TEST_KEY}"), Equals("value"));
    REQUIRE_THAT(resolve_controller_env("$_{CNSTLN_TEST_KEY:-default}"), Equals("value"));
    REQUIRE_THAT(resolve_controller_env("prefix_$_{CNSTLN_TEST_KEY}"), Equals("prefix_value"));
    REQUIRE_THAT(resolve_controller_env("$_{CNSTLN_TEST_KEY}&$_{CNSTLN_TEST_KEY}"), Equals("value&value"));
    REQUIRE_THAT(resolve_controller_env("$_{CNSTLN_TEST_KEY}$_{CNSTLN_TEST_KEY}"), Equals("valuevalue"));
    REQUIRE_THAT(resolve_controller_env("\\$_{CNSTLN_TEST_KEY}"), Equals("$_{CNSTLN_TEST_KEY}"));
    REQUIRE_THAT(resolve_controller_env("\\$_{CNSTLN_TEST_KEY}$_{CNSTLN_TEST_KEY}"), Equals("$_{CNSTLN_TEST_KEY}value"));
    REQUIRE_THAT(resolve_controller_env("$_{CNSTLN_TEST_KEY}\\$_{CNSTLN_TEST_KEY}"), Equals("value$_{CNSTLN_TEST_KEY}"));
    REQUIRE_THAT(resolve_controller_env("${CNSTLN_TEST_KEY}"), Equals("${CNSTLN_TEST_KEY}"));
    REQUIRE_THROWS_MATCHES(
        resolve_controller_env("$_{MISSING}"), RuntimeError, Message("Environment variable `MISSING` not defined"));
    REQUIRE_THAT(resolve_controller_env("$_{MISSING:-default}"), Equals("default"));
}

TEST_CASE("Env resolution satellite", "[core]") {

    // Set an environment variable
#ifdef _WIN32
    _putenv("CNSTLN_TEST_KEY=value");
#else
    setenv("CNSTLN_TEST_KEY", "value", 1); // NOLINT(concurrency-mt-unsafe,misc-include-cleaner)
#endif

    REQUIRE_THAT(resolve_satellite_env("${CNSTLN_TEST_KEY}"), Equals("value"));
    REQUIRE_THAT(resolve_satellite_env("${CNSTLN_TEST_KEY:-default}"), Equals("value"));
    REQUIRE_THAT(resolve_satellite_env("prefix_$${CNSTLN_TEST_KEY}"), Equals("prefix_$value"));
    REQUIRE_THAT(resolve_satellite_env("${CNSTLN_TEST_KEY}&${CNSTLN_TEST_KEY}"), Equals("value&value"));
    REQUIRE_THAT(resolve_satellite_env("${CNSTLN_TEST_KEY}${CNSTLN_TEST_KEY}"), Equals("valuevalue"));
    REQUIRE_THAT(resolve_satellite_env("\\${CNSTLN_TEST_KEY}"), Equals("${CNSTLN_TEST_KEY}"));
    REQUIRE_THAT(resolve_satellite_env("\\${CNSTLN_TEST_KEY}${CNSTLN_TEST_KEY}"), Equals("${CNSTLN_TEST_KEY}value"));
    REQUIRE_THAT(resolve_satellite_env("${CNSTLN_TEST_KEY}\\${CNSTLN_TEST_KEY}"), Equals("value${CNSTLN_TEST_KEY}"));
    REQUIRE_THROWS_MATCHES(
        resolve_satellite_env("${MISSING}"), RuntimeError, Message("Environment variable `MISSING` not defined"));
    REQUIRE_THAT(resolve_satellite_env("${MISSING:-default}"), Equals("default"));
}

#if defined(_WIN32) || defined(__linux__) || (defined(__APPLE__) && defined(__MACH__))
namespace {
#ifdef _WIN32
    using GetDescription = HRESULT(WINAPI*)(HANDLE, PWSTR*);

    GetDescription get_description_function() {
        auto module = GetModuleHandleW(L"Kernel32.dll");
        auto address = module != nullptr ? GetProcAddress(module, "GetThreadDescription") : nullptr;
        if(address == nullptr) {
            module = GetModuleHandleW(L"KernelBase.dll");
            address = module != nullptr ? GetProcAddress(module, "GetThreadDescription") : nullptr;
        }
        return address != nullptr ? std::bit_cast<GetDescription>(address) : nullptr;
    }
#endif

    std::optional<std::string> current_thread_name() {
#ifdef _WIN32
        const auto get_description = get_description_function();
        if(get_description == nullptr) {
            return std::nullopt;
        }
        PWSTR raw = nullptr;
        if(FAILED(get_description(GetCurrentThread(), &raw))) {
            return std::nullopt;
        }
        const auto free_description = [](wchar_t* value) { LocalFree(value); };
        const std::unique_ptr<wchar_t, decltype(free_description)> description {raw, free_description};
        if(!description) {
            return std::string {};
        }
        const auto size = WideCharToMultiByte(CP_UTF8, 0, description.get(), -1, nullptr, 0, nullptr, nullptr);
        if(size <= 0) {
            return std::nullopt;
        }
        std::string result(static_cast<std::size_t>(size), '\0');
        if(WideCharToMultiByte(CP_UTF8, 0, description.get(), -1, result.data(), size, nullptr, nullptr) != size) {
            return std::nullopt;
        }
        result.pop_back();
        return result;
#else
        std::array<char, 64> buffer {};
        if(pthread_getname_np(pthread_self(), buffer.data(), buffer.size()) != 0) {
            return std::nullopt;
        }
        return std::string(buffer.data());
#endif
    }
} // namespace

TEST_CASE("Current thread naming", "[core][thread]") {
#ifdef _WIN32
    if(get_description_function() == nullptr) {
        SKIP("Thread descriptions are unavailable on this Windows version");
    }
#endif
    const auto parent_name = current_thread_name();
    REQUIRE(parent_name.has_value());
    const auto collect_names = [] {
        std::array<std::optional<std::string>, 5> result {};
        set_current_thread_name("worker");
        result[0] = current_thread_name();
        set_current_thread_name(std::string(80, 'x'));
        result[1] = current_thread_name();
        set_current_thread_name("aaaaaaaaaaaaaa\xc3\xa9");
        result[2] = current_thread_name();
        set_current_thread_name("");
        result[3] = current_thread_name();
        set_current_thread_name(std::string_view("abc\0def", 7));
        result[4] = current_thread_name();
#ifdef _WIN32
        set_current_thread_name("\xff");
        if(current_thread_name() != result[4]) {
            result[4] = std::nullopt;
        }
#endif
        return result;
    };
    const auto names = std::async(std::launch::async, collect_names).get();

    REQUIRE(names[0] == "worker");
#ifdef __linux__
    REQUIRE(names[1] == std::string(15, 'x'));
    REQUIRE(names[2] == std::string(14, 'a'));
#elif defined(__APPLE__) && defined(__MACH__)
    REQUIRE(names[1] == std::string(63, 'x'));
    REQUIRE(names[2] == "aaaaaaaaaaaaaa\xc3\xa9");
#else
    REQUIRE(names[1] == std::string(80, 'x'));
    REQUIRE(names[2] == "aaaaaaaaaaaaaa\xc3\xa9");
#endif
    REQUIRE(names[3] == "");
    REQUIRE(names[4] == "abc");
    REQUIRE(current_thread_name() == parent_name);
}
#else
TEST_CASE("Current thread naming", "[core][thread]") {
    SKIP("Thread naming is unavailable on this platform");
}
#endif

// NOLINTEND(cert-err58-cpp,misc-use-anonymous-namespace)
