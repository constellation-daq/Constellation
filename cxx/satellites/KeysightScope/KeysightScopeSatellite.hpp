/**
 * @file
 * @brief Keysight Oscilloscope satellite
 *
 * @copyright Copyright (c) 2026 DESY and the Constellation authors.
 * This software is distributed under the terms of the EUPL-1.2 License, copied verbatim in the file "LICENSE.md".
 * SPDX-License-Identifier: EUPL-1.2
 */

#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <vector>

#include "constellation/core/config/Configuration.hpp"
#include "constellation/satellite/TransmitterSatellite.hpp"

#include "SCPILink.hpp"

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

    /** Trigger mode, currently supporting edge trigger and pattern trigger */
    enum class TriggerMode : std::uint8_t {
        EDGE,
        PATTERN,
    };

    /** Pattern trigger conditions */
    enum class PatternCondition : std::uint8_t {
        ENTERED,
        EXITED,
        OR,
    };

    /** Logic state of a channel in the trigger pattern */
    enum class PatternLogic : std::uint8_t {
        HIGH,
        LOW,
        DONTCARE,
        RISING,
        FALLING,
    };

    /** Pre-defined digital threshold levels */
    enum class DigitalThreshold : std::uint8_t {
        CMOS50,
        CMOS33,
        CMOS25,
        ECL,
        PECL,
        TTL,
        DIFF,
        DIFFerential,
    };

    struct Waveform {
        std::string source;
        std::string preamble;
        std::size_t points {};
        std::size_t segments {};
        std::vector<std::uint8_t> data {}; // NOLINT(readability-redundant-member-init)
    };

    /**
     * @brief Exclusive access to the scope link, held until the object is destroyed
     *
     * Individual `link()->` calls can be used for a single transactions, or the object can be kept for a sequence that must
     * not be interrupted. Do not call link() while holding it.
     */
    class LinkAccess {
    public:
        LinkAccess(std::mutex& mutex, SCPILink& link) : lock_(mutex), link_(&link) {}
        SCPILink* operator->() const { return link_; }
        SCPILink& operator*() const { return *link_; }

    private:
        std::unique_lock<std::mutex> lock_;
        SCPILink* link_;
    };

    LinkAccess link() { return {link_mutex_, link_}; }

    /**
     * @brief Send a command and return the errors the scope reports for it, empty if it was accepted
     *
     * @param scope SCPI link to the scope
     * @param command command to be sent
     *
     * @return Vector with error messages from the scope
     */
    static std::vector<std::string> command_errors(SCPILink& scope, const std::string& command);

    /** Configure the edge trigger */
    static void configure_trigger_edge(SCPILink& scope,
                                       constellation::config::Section& section,
                                       std::size_t analog_inputs,
                                       bool digital_enabled);

    /** Configure the advanced pattern trigger */
    static void configure_trigger_pattern(SCPILink& scope,
                                          constellation::config::Section& section,
                                          std::size_t analog_inputs,
                                          bool digital_enabled);

    /** Wait until the scope finished processing the acquisition (:PDER?), returns false on timeout */
    bool wait_for_processing(std::chrono::milliseconds timeout);

    /** Send a configuration command for a configuration key, throws an InvalidValueError for the key if rejected */
    static void configure(SCPILink& scope,
                          const std::string& command,
                          const constellation::config::Section& section,
                          std::string_view key);

    /**
     * @brief Read the waveforms of all sources from the last acquisition
     * @return Number of segments read out
     */
    std::size_t read_data();

    /**
     * @brief Read the waveforms of all sources from the last acquisition and send one DataRecord per segment
     * @return Number of segments read out
     */
    std::size_t read_data_segments();

    static Waveform fetch_waveform(SCPILink& scope, const std::string& source);

    /** Number following the prefix if the text consists of the prefix and a number */
    static std::optional<unsigned> number_suffix(std::string_view text, std::string_view prefix);

private:
    /* Waveform sources read out per acquisition, in block order */
    std::vector<std::string> sources_;
    /* Transmit data as individual segments or as blocks */
    bool transmit_segments_ {};
    /* Recorded triggers */
    std::size_t triggers_seen_ {};
    /* An acquisition was armed with :SINGle and has not completed yet (accessed from run loop and stopping) */
    bool acquisition_armed_ {};

    std::string idn_;

    std::mutex link_mutex_;
    SCPILink link_;
};
