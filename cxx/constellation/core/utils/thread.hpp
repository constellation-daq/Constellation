/**
 * @file
 * @brief Thread utilities
 *
 * @copyright Copyright (c) 2025 DESY and the Constellation authors.
 * This software is distributed under the terms of the EUPL-1.2 License, copied verbatim in the file "LICENSE.md".
 * SPDX-License-Identifier: EUPL-1.2
 */

#pragma once

#include <concepts>
#include <string>
#include <string_view>
#include <thread>

#ifdef __linux__
#include <pthread.h>
#endif

#include "constellation/build.hpp"

namespace constellation::utils {

    /**
     * @brief Set the name of the calling thread for diagnostics
     * @details The name is interpreted as UTF-8. Platform limits may truncate it. Failures are ignored.
     *
     * @param name Thread name
     */
    CNSTLN_API void set_current_thread_name(std::string_view name) noexcept;

    /**
     * @brief Set the name of a thread from its owner
     * @deprecated Use set_current_thread_name from the target thread instead.
     *
     * Retained for source compatibility with existing Linux callers.
     */
    template <typename T>
        requires std::same_as<T, std::thread> || std::same_as<T, std::jthread>
    inline void set_thread_name([[maybe_unused]] T& thread, [[maybe_unused]] const std::string& name) {
#ifdef __linux__
        pthread_setname_np(thread.native_handle(), name.substr(0, 15).c_str());
#endif
    }

} // namespace constellation::utils
