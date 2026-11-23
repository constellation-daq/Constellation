/**
 * @file
 * @brief Keysight Oscilloscope satellite
 *
 * @copyright Copyright (c) 2026 DESY and the Constellation authors.
 * This software is distributed under the terms of the EUPL-1.2 License, copied verbatim in the file "LICENSE.md".
 * SPDX-License-Identifier: EUPL-1.2
 */

#pragma once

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
    KeysightScopeSatellite(std::string_view type, std::string_view name, std::string_view version);

    void initializing(constellation::config::Configuration& config) final;
    void starting(std::string_view run_identifier) final;
    void running(const std::stop_token& stop_token) final;
    void stopping() final;

private:
    /** Input coupling and impedance of an analog channel (:CHANnel<N>:INPut) */
    enum class Coupling : std::uint8_t {
        DC,
        DC50,
        AC,
        LFR1,
        LFR2,
    };

    /** Reference point of the time base (:TIMebase:REFerence) */
    enum class TimebaseReference : std::uint8_t {
        LEFT,
        CENTER,
        RIGHT,
    };

    /** Edge trigger slope (:TRIGger:EDGE:SLOPe) */
    enum class TriggerSlope : std::uint8_t {
        POSITIVE,
        NEGATIVE,
        EITHER,
    };

    struct AnalogChannel {
        unsigned number {};
        std::optional<double> scale;
        std::optional<double> offset;
        std::optional<Coupling> coupling;
    };

    struct Waveform {
        std::string source;
        std::string preamble;
        std::size_t points {};
        std::size_t segments {};
        std::vector<std::uint8_t> data;
    };

private:
    std::vector<int> channels_;
    bool read_digital_channels_ {false};
    std::size_t triggers_seen_;

    asio::io_context io_context_;
    asio::ip::tcp::socket socket_;
};
