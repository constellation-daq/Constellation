/**
 * @file
 * @brief Thread utilities
 *
 * @copyright Copyright (c) 2025 DESY and the Constellation authors
 * This software is distributed under the terms of the EUPL-1.2 License, copied verbatim in the file "LICENSE.md".
 * SPDX-License-Identifier: EUPL-1.2
 */

#pragma once

#include <concepts>
#include <string>
#include <string_view>
#include <thread>

#include "constellation/build.hpp"

#ifdef __linux__
#include <pthread.h>
#endif

namespace constellation::utils {

    /**
     * @brief Set the name of the calling thread, where supported
     * @details This is best effort. Empty names, embedded NULs and invalid UTF-8 are ignored. Linux names are
     *          limited to 15 bytes and macOS names to 63 bytes, truncated at a UTF-8 boundary. Windows uses the
     *          thread description API when available. A failed platform call leaves the thread running normally.
     * @param name UTF-8 thread name
     */
    CNSTLN_API void set_current_thread_name(std::string_view name) noexcept;

    /**
     * @brief Legacy helper for naming a thread from its owner on Linux
     * @details This helper has no effect on other platforms. Use set_current_thread_name from the worker for
     *          portable naming.
     */
    template <typename T>
        requires std::same_as<T, std::thread> || std::same_as<T, std::jthread>
    inline void set_thread_name([[maybe_unused]] T& thread, [[maybe_unused]] const std::string& name) {
#ifdef __linux__
        pthread_setname_np(thread.native_handle(), name.substr(0, 15).c_str());
#endif
    }

} // namespace constellation::utils
