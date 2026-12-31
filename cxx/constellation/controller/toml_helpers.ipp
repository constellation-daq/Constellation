/**
 * @file
 * @brief Inline implementation of configuration TOML helpers
 *
 * @copyright Copyright (c) 2025 DESY and the Constellation authors.
 * This software is distributed under the terms of the EUPL-1.2 License, copied verbatim in the file "LICENSE.md".
 * SPDX-License-Identifier: EUPL-1.2
 */

#pragma once

#include "toml_helpers.hpp" // NOLINT(misc-header-include-cycle)

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <sstream>
#include <string>
#include <vector>

#include <toml++/toml.hpp>

#include "constellation/controller/exceptions.hpp"
#include "constellation/core/config/value_types.hpp"
#include "constellation/core/utils/env.hpp"
#include "constellation/core/utils/exceptions.hpp"
#include "constellation/core/utils/time.hpp"

namespace constellation::controller {

    namespace detail {
        inline std::chrono::system_clock::duration toml_subseconds(const toml::time& time) {
            return std::chrono::duration_cast<std::chrono::system_clock::duration>(
                std::chrono::nanoseconds {time.nanosecond});
        }
    } // namespace detail

    template <typename T, typename F> config::Array convert_toml_array(const toml::array& array, F op) {
        std::vector<T> out {};
        out.reserve(array.size());
        for(const auto& element : array) {
            out.push_back(op(element));
        }

        // For strings, resolve controller-side environment variables:
        if constexpr(std::is_same_v<T, std::string>) {
            std::ranges::transform(out, out.begin(), [](const auto& val) { return utils::resolve_controller_env(val); });
        }

        return {out};
    }

    // NOLINTBEGIN(misc-no-recursion)
    config::Composite parse_toml_value(const std::string& key, auto&& value) {
        using T = decltype(value);

        if constexpr(toml::is_boolean<T> || toml::is_integer<T> || toml::is_floating_point<T>) {
            return {value.get()};
        }
        if constexpr(toml::is_string<T>) {
            // Resolve environment variables
            try {
                return utils::resolve_controller_env(value.as_string()->get());
            } catch(const utils::RuntimeError& e) {
                throw ConfigValueError(key, e.what());
            }
        }

        if constexpr(toml::is_time<T>) {
            const auto time = value.get();
            return {utils::localtime_to_system(time.hour, time.minute, time.second) + detail::toml_subseconds(time)};
        }

        if constexpr(toml::is_date<T>) {
            return {utils::localdate_to_system(value.get().year, value.get().month, value.get().day)};
        }

        if constexpr(toml::is_date_time<T>) {
            const auto toml_datetime = value.get();
            std::stringstream offset;
            if(toml_datetime.offset.has_value()) {
                offset << toml_datetime.offset.value();
            }
            return utils::datetime_to_system(toml_datetime.date.year,
                                             toml_datetime.date.month,
                                             toml_datetime.date.day,
                                             toml_datetime.time.hour,
                                             toml_datetime.time.minute,
                                             toml_datetime.time.second,
                                             offset.str()) +
                   detail::toml_subseconds(toml_datetime.time);
        }

        if constexpr(toml::is_array<T>) {
            // Check for empty array first
            if(value.empty()) {
                return {config::Array()};
            }
            // Throw if inhomogeneous array
            if(!value.is_homogeneous()) {
                throw ConfigValueError(key, "array is not homogeneous");
            }
            // Check first entry
            if(value.front().is_boolean()) {
                return {convert_toml_array<bool>(value, [](const auto& element) { return element.as_boolean()->get(); })};
            }
            if(value.front().is_integer()) {
                return {convert_toml_array<std::int64_t>(value,
                                                         [](const auto& element) { return element.as_integer()->get(); })};
            }
            if(value.front().is_floating_point()) {
                return {convert_toml_array<double>(value,
                                                   [](const auto& element) { return element.as_floating_point()->get(); })};
            }
            if(value.front().is_string()) {
                try {
                    return {convert_toml_array<std::string>(value,
                                                            [](const auto& element) { return element.as_string()->get(); })};
                } catch(const utils::RuntimeError& e) {
                    throw ConfigValueError(key, e.what());
                }
            }
            if(value.front().is_time()) {
                return {convert_toml_array<std::chrono::system_clock::time_point>(value, [](const auto& element) {
                    const auto time = element.as_time()->get();
                    return utils::localtime_to_system(time.hour, time.minute, time.second) + detail::toml_subseconds(time);
                })};
            }
            if(value.front().is_date()) {
                return {convert_toml_array<std::chrono::system_clock::time_point>(value, [](const auto& element) {
                    const auto date = element.as_date()->get();
                    return utils::localdate_to_system(date.year, date.month, date.day);
                })};
            }
            if(value.front().is_date_time()) {
                return {convert_toml_array<std::chrono::system_clock::time_point>(value, [](const auto& element) {
                    const auto toml_datetime = element.as_date_time()->get();
                    std::stringstream offset;
                    if(toml_datetime.offset.has_value()) {
                        offset << toml_datetime.offset.value();
                    }
                    return utils::datetime_to_system(toml_datetime.date.year,
                                                     toml_datetime.date.month,
                                                     toml_datetime.date.day,
                                                     toml_datetime.time.hour,
                                                     toml_datetime.time.minute,
                                                     toml_datetime.time.second,
                                                     offset.str()) +
                           detail::toml_subseconds(toml_datetime.time);
                })};
            }
        }

        if constexpr(toml::is_table<T>) {
            return {parse_toml_table(key, value)};
        }

        // If not returned yet then unknown type
        throw ConfigValueError(key, "unknown type");
    }
    // NOLINTEND(misc-no-recursion)

} // namespace constellation::controller
