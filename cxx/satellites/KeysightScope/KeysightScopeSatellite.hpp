/**
 * @file
 * @brief Keysight Oscilloscope satellite
 *
 * @copyright Copyright (c) 2026 DESY and the Constellation authors.
 * This software is distributed under the terms of the EUPL-1.2 License, copied verbatim in the file "LICENSE.md".
 * SPDX-License-Identifier: EUPL-1.2
 */

#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <asio/io_context.hpp>
#include <asio/ip/tcp.hpp>

#include "constellation/core/config/Configuration.hpp"
#include "constellation/satellite/TransmitterSatellite.hpp"

class KeysightScopeSatellite final : public constellation::satellite::TransmitterSatellite {
public:
    KeysightScopeSatellite(std::string_view type, std::string_view name);

    void initializing(constellation::config::Configuration& config) final;
    void starting(std::string_view run_identifier) final;
    void running(const std::stop_token& stop_token) final;
    void stopping() final;

private:
    void send(std::string_view command);
    std::string recv();
    std::vector<std::uint16_t> recv_data(std::size_t elements);
    std::string send_recv(std::string_view command);
    std::vector<std::uint16_t> send_recv_data(std::string_view command, std::size_t elements);

    std::optional<std::vector<std::uint16_t>> fetch_channel_data(int channel, bool digital = false);

private:
    std::vector<int> channels_;
    bool read_digital_channels_ {false};
    std::atomic<std::size_t> triggers_seen_;

    asio::io_context io_context_;
    asio::ip::tcp::socket socket_;
};
