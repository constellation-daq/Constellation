/**
 * @file
 * @brief Implementation of the Keysight Oscilloscope satellite
 *
 * @copyright Copyright (c) 2026 DESY and the Constellation authors.
 * This software is distributed under the terms of the EUPL-1.2 License, copied verbatim in the file "LICENSE.md".
 * SPDX-License-Identifier: EUPL-1.2
 */

#include "KeysightScopeSatellite.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <format>
#include <optional>
#include <set>
#include <stop_token>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#include "constellation/core/config/Configuration.hpp"
#include "constellation/core/config/exceptions.hpp"
#include "constellation/core/log/log.hpp"
#include "constellation/core/metrics/stat.hpp"
#include "constellation/core/protocol/CSCP_definitions.hpp"
#include "constellation/core/utils/enum.hpp"
#include "constellation/core/utils/string.hpp"
#include "constellation/satellite/exceptions.hpp"
#include "constellation/satellite/TransmitterSatellite.hpp"

#include "SCPILink.hpp"

using namespace constellation::satellite;
using namespace constellation::config;
using namespace constellation::protocol;
using namespace constellation::utils;
using namespace std::chrono_literals;

KeysightScopeSatellite::KeysightScopeSatellite(std::string_view type, std::string_view name, std::string_view version)
    : TransmitterSatellite(type, name, version) {
    register_metric("TRG", "", "Number of triggers received in the current run");

    register_command("query",
                     "Query the oscilloscope with the provided command.",
                     CSCP::states_except({CSCP::State::NEW, CSCP::State::initializing, CSCP::State::ERROR}),
                     [this](const std::string& command) {
                         if(command.empty() || command.back() != '?') {
                             throw SatelliteError("Invalid scope query " + quote(command) + ", needs to end with " +
                                                  "?"_quote);
                         }
                         // Disallow reading the event registers since it clears them
                         const auto header = transform(command.starts_with(':') ? command.substr(1) : command, ::toupper);
                         if(header == "ADER?" || header == "PDER?") {
                             throw SatelliteError("Query " + quote(command) +
                                                  " clears an event register used by the satellite and is not allowed");
                         }
                         return link()->query(command);
                     });
}

void KeysightScopeSatellite::initializing(Configuration& config) {

    const auto address = config.get<std::string>("address");
    const auto port = config.get<std::uint16_t>("port", 5025);
    const auto timeout = config.get<std::chrono::milliseconds>("timeout", 1000ms);
    if(timeout <= 0ms) {
        throw InvalidValueError(config, "timeout", "needs to be larger than zero");
    }

    // Hold the link for the entire configuration sequence
    auto scope = link();
    scope->connect(address, port, timeout);

    // Identify device
    idn_ = scope->query("*IDN?");
    LOG(INFO) << "Connected to Oscilloscope " << idn_;

    // Clear status and error queue, optionally start from the default setup
    scope->send("*CLS");
    if(config.get<bool>("reset", false)) {
        scope->send("*RST");
        scope->query("*OPC?");
    }
    // Responses must not carry command headers, they are parsed as plain values
    scope->send(":SYSTem:HEADer OFF");

    sources_.clear();

    // Analog channels
    std::vector<AnalogChannel> channels;
    for(const auto& key : config.getKeys()) {
        if(!key.starts_with("channel")) {
            continue;
        }

        unsigned number {};
        const auto suffix = std::string_view(key).substr(std::string_view("channel").size());
        const auto [ptr, ec] = std::from_chars(suffix.data(), suffix.data() + suffix.size(), number);
        if(suffix.empty() || ec != std::errc() || ptr != suffix.data() + suffix.size()) {
            throw InvalidKeyError(config, key, "expected `channel<N>` with the channel number N");
        }

        if(number < 1 || number > MAX_ANALOG_INPUTS) {
            throw InvalidKeyError(
                config, key, "channel number needs to be between 1 and " + std::to_string(MAX_ANALOG_INPUTS));
        }
        const auto& section = config.getSection(key);
        channels.push_back({.number = number,
                            .scale = section.getOptional<double>("scale"), // FIXME positive
                            .offset = section.getOptional<double>("offset"),
                            .coupling = section.getOptional<Coupling>("coupling")});
    }
    std::ranges::sort(channels, {}, &AnalogChannel::number);

    // Analog channels
    for(unsigned number = 1; number <= MAX_ANALOG_INPUTS; ++number) {
        const auto channel = ":CHANnel" + std::to_string(number);
        const auto it = std::ranges::find(channels, number, &AnalogChannel::number);
        scope->send(channel + ":DISPlay " + (it != channels.end() ? "ON" : "OFF"));
        if(it == channels.end()) {
            continue;
        }
        const auto& [_, scale, offset, coupling] = *it;
        if(coupling.has_value()) {
            scope->send(channel + ":INPut " + std::string(enum_name(coupling.value())));
        }
        if(scale.has_value()) {
            scope->send(channel + ":SCALe " + std::format("{}", scale.value()));
        }
        if(offset.has_value()) {
            scope->send(channel + ":OFFSet " + std::format("{}", offset.value()));
        }
        sources_.emplace_back("CHANnel" + std::to_string(number));
    }

    // Digital channels
    std::set<unsigned> digital_channels;
    if(const auto digital = config.getOptionalSection("digital"); digital.has_value()) {
        const auto& section = digital.value().get();
        digital_channels = section.getSet<unsigned>("channels");
        if(digital_channels.empty()) {
            throw InvalidValueError(section, "channels", "needs to contain at least one channel");
        }
        if(*digital_channels.rbegin() >= DIGITAL_CHANNELS) {
            throw InvalidValueError(section, "channels", "digital channel numbers need to be between 0 and 15");
        }
        const auto digital_threshold = section.getOptional<double>("threshold");

        if(!digital_channels.empty()) {
            scope->send(":ENABle DIGital");
            for(unsigned number = 0; number < DIGITAL_CHANNELS; ++number) {
                scope->send(":DIGital" + std::to_string(number) + ":DISPlay " +
                            (digital_channels.contains(number) ? "ON" : "OFF"));
            }
            if(digital_threshold.has_value()) {
                // The threshold is set per pod: channels 0-7 are pod 1, channels 8-15 pod 2
                const auto threshold = std::format("{}", digital_threshold.value());
                if(*digital_channels.begin() < DIGITAL_CHANNELS / 2) {
                    scope->send(":DIGital0:THReshold " + threshold);
                }
                if(*digital_channels.rbegin() >= DIGITAL_CHANNELS / 2) {
                    scope->send(":DIGital8:THReshold " + threshold);
                }
            }
        }
    }
    if(!digital_channels.empty()) {
        sources_.emplace_back("PODALL");
    }

    if(channels.empty() && digital_channels.empty()) {
        throw SatelliteError("No channels configured, add a `channel<N>` or a `digital` section to the configuration");
    }

    // Acquisition in segmented memory
    scope->send(":ACQuire:MODE SEGMented");
    auto& acquisition = config.getSection("acquisition");
    const auto segments = acquisition.get<std::uint64_t>("segments");
    scope->send(":ACQuire:SEGMented:COUNt " + std::to_string(segments));
    const auto points = acquisition.getOptional<std::uint64_t>("points");
    if(points.has_value()) {
        scope->send(":ACQuire:POINts:ANALog " + std::to_string(points.value()));
    }
    const auto sample_rate = acquisition.getOptional<double>("sample_rate");
    if(sample_rate.has_value()) {
        scope->send(":ACQuire:SRATe:ANALog " + std::format("{}", sample_rate.value()));
    }

    // Time base
    if(const auto timebase = config.getOptionalSection("timebase"); timebase.has_value()) {
        auto& section = timebase.value().get();

        const auto timebase_scale = section.getOptional<double>("scale");
        if(timebase_scale.has_value()) {
            scope->send(":TIMebase:SCALe " + std::format("{}", timebase_scale.value()));
        }
        const auto timebase_position = section.getOptional<double>("position");
        if(timebase_position.has_value()) {
            scope->send(":TIMebase:POSition " + std::format("{}", timebase_position.value()));
        }
        const auto timebase_reference = section.getOptional<TimebaseReference>("reference");
        if(timebase_reference.has_value()) {
            scope->send(":TIMebase:REFerence " + std::string(enum_name(timebase_reference.value())));
        }
    }

    // Trigger
    if(const auto trigger = config.getOptionalSection("trigger"); trigger.has_value()) {
        const auto& section = trigger.value().get();
        const auto source = transform(section.get<std::string>("source"), ::toupper);

        const auto number_of = [&](std::string_view prefix) -> std::optional<unsigned> {
            if(!source.starts_with(prefix)) {
                return std::nullopt;
            }
            unsigned number {};
            const auto suffix = std::string_view(source).substr(prefix.size());
            const auto [ptr, ec] = std::from_chars(suffix.data(), suffix.data() + suffix.size(), number);
            if(suffix.empty() || ec != std::errc() || ptr != suffix.data() + suffix.size()) {
                return std::nullopt;
            }
            return number;
        };

        std::string trigger_source;
        const auto analog = number_of("CHANNEL");
        const auto digital_channel = number_of("DIGITAL");
        if(analog.has_value() && analog.value() >= 1 && analog.value() <= MAX_ANALOG_INPUTS) {
            trigger_source = "CHANnel" + std::to_string(analog.value());
        } else if(digital_channel.has_value() && digital_channel.value() < DIGITAL_CHANNELS) {
            if(digital_channels.empty()) {
                throw InvalidValueError(section, "source", "triggering on a digital channel requires the `digital` section");
            }
            trigger_source = "DIGital" + std::to_string(digital_channel.value());
        } else if(source == "AUX") {
            trigger_source = "AUX";
        } else {
            throw InvalidValueError(section, "source", "expected `CHANNEL<N>`, `DIGITAL<M>` or `AUX`");
        }

        // Trigger: edge trigger if configured, and never auto-trigger without a trigger event
        scope->send(":TRIGger:MODE EDGE");
        scope->send(":TRIGger:EDGE:SOURce " + trigger_source);
        const auto trigger_slope = section.getOptional<TriggerSlope>("slope");
        if(trigger_slope.has_value()) {
            scope->send(":TRIGger:EDGE:SLOPe " + std::string(enum_name(trigger_slope.value())));
        }

        const auto trigger_level = section.getOptional<double>("level");
        if(trigger_level.has_value() && digital_channel.has_value()) {
            throw InvalidCombinationError(
                section, {"source", "level"}, "digital channels trigger at the threshold of the digital section");
        }
        if(trigger_level.has_value()) {
            scope->send(":TRIGger:LEVel " + trigger_source + "," + std::format("{}", trigger_level.value()));
        }

        scope->send(":TRIGger:SWEep TRIGgered");
    }

    // Waveform setup: 16-bit little-endian, blocked transfer
    scope->send(":WAVeform:FORMat WORD");
    scope->send(":WAVeform:BYTeorder LSBFirst");
    scope->send(":WAVeform:STReaming OFF");
    scope->send(":WAVeform:SEGMented:ALL ON");

    const auto extra_commands = config.getArray<std::string>("extra_commands", {});
    for(const auto& command : extra_commands) {
        if(command.empty() || command.find('?') != std::string::npos) {
            throw InvalidValueError(config, "extra_commands", "commands must not be empty or contain queries");
        }
        scope->send(command);
    }

    // Wait until all commands are executed, then check that none of them failed
    scope->query("*OPC?");

    for(std::size_t i = 0; i < MAX_ERROR_QUEUE; ++i) {
        const auto response = scope->query(":SYSTem:ERRor? STRing");
        int code {};
        std::string_view value {response};
        if(value.starts_with('+')) {
            value.remove_prefix(1);
        }
        const auto [ptr, ec] = std::from_chars(value.data(), value.data() + value.size(), code);
        if(ec != std::errc()) {
            throw CommunicationError("Invalid response " + quote(response) + " to query " + ":SYSTem:ERRor?"_quote);
        }
        if(code != 0) {
            throw SatelliteError("Oscilloscope reported errors while applying the configuration: " + response);
        }
    }

    LOG(INFO) << "Configured sources " << range_to_string(sources_) << " with " << segments << " segments per acquisition";
}

void KeysightScopeSatellite::starting(std::string_view /*run_identifier*/) {
    // Reset trigger counter
    triggers_seen_ = 0;
    STAT("TRG", triggers_seen_);

    // Clear acquisition flag:
    send_recv(":ADER?");

    // Start acquisition
    send(":RUN");
}

void KeysightScopeSatellite::running(const std::stop_token& stop_token) {
    // FIXME(simon) what is initial value?
    bool scope_acq_running = false;
    std::chrono::time_point<std::chrono::system_clock> scope_acq_start;

    while(!stop_token.stop_requested()) {

        // acquisition should loop via caribouProducer::runLoop, so that graceful stop is possible
        if(!scope_acq_running) { // avoid excessive on/off
            send(":STOP");       // stop
            send_recv(":PDER?"); // progressing done event register
            send_recv(":ADER?"); // clear acquisition done event register
            // CAUTON these^ MUST be RECEIVE, otherwise it is piling up and messes up later readings!
            send(":SINGle");
            scope_acq_running = true;
            scope_acq_start = std::chrono::system_clock::now();
        }

        // check if we got triggered
        const auto running = std::chrono::system_clock::now() - scope_acq_start;
        LOG(DEBUG) << "Acquiring segments. Waiting for [s]: " << running.count();
        if(std::stoi(send_recv(":ADER?")) == 0) { // not enough segments
            // Sleep and try again
            std::this_thread::sleep_for(50ms);
            continue;
        }

        // prefer to use this; "WAVeform:SEGMented:COUNt?" can be delayed.
        triggers_seen_ += std::stoul(send_recv("ACQuire:SEGMented:COUNt?"));
        STAT("TRG", triggers_seen_);

        scope_acq_running = false;
        // 200 seems to be mandatory to prevent empty readings
        std::this_thread::sleep_for(250ms);

        // Create new data record
        auto data_record = newDataRecord(channels_.size() + (read_digital_channels_ ? 1 : 0));
        LOG(DEBUG) << "Reading segments from " << channels_.size() << " analog channel";
        for(auto ch : channels_) {
            auto channel_data = fetch_channel_data(ch);
            if(!channel_data.has_value()) {
                LOG(WARNING) << "No data from channel " << ch << ", placing empty block";
                data_record.addBlock(std::move(std::vector<std::uint16_t>()));
            }
            // Add data to data record
            data_record.addBlock(std::move(channel_data.value()));
        }

        // read the data from the digital channels - the scope seems to always send all
        // 16 input channels, no matter which ones are activated :shrug:
        if(read_digital_channels_) {
            LOG(DEBUG) << "Reading data from digital channels";
            auto pod_data = fetch_channel_data(0, true);
            if(!pod_data.has_value()) {
                LOG(WARNING) << "No data from digital channels, placing empty block";
                data_record.addBlock(std::move(std::vector<std::uint16_t>()));
            }
            data_record.addBlock(std::move(pod_data.value()));
        }
        LOG(DEBUG) << "ReadoutEnd";
        LOG(DEBUG) << "Triggers seen: " << triggers_seen_ << ".";

        sendDataRecord(std::move(data_record));
    }
}

void KeysightScopeSatellite::stopping() {

    // Stop acquisition
    send(":STOP");
    std::this_thread::sleep_for(500ms);

    // Report trigger statistics
    LOG(STATUS) << "Seen " << triggers_seen_ << " plus " << send_recv("WAVeform:SEGMented:COUNt?")
                << " lost in scope memory";
}

std::optional<std::vector<std::uint16_t>> KeysightScopeSatellite::fetch_channel_data(int channel, bool digital) {

    LOG(DEBUG) << "Retrieving " << (digital ? "digital " : "analog ") << " data from scope"
               << (digital ? " " : "channel " + std::to_string(channel));

    if(digital) {
        send(":WAVeform:SOURce PODALL");
    } else {
        send(":WAVeform:SOURce CHANnel" + std::to_string(channel));
    }

    // Receive preamble from scope:
    auto p = send_recv(":WAVeform:PREamble?");
    LOG(TRACE) << "Preamble: " << p;
    LOG(DEBUG) << "Preamble size: " << p.size();
    std::vector<std::uint16_t> preamble(p.begin(), p.end());

    // Read preamble
    size_t points = std::stoul(send_recv(":WAVeform:POINts?"));
    LOG(DEBUG) << "Points: " << points;
    size_t segments = std::stoul(send_recv(":WAVeform:SEGMented:COUNt?"));
    LOG(DEBUG) << "Segments: " << segments;
    if(segments == 0) {
        LOG(WARNING) << "Found count of zero segments in channel " << std::to_string(channel);
        return std::nullopt;
    }

    // We have 16bit per point so request two packets of uint8_t
    // in digital mode all 16 channels are read out, each one bit -> same size

    // Receive waveform data:
    // points x segments x 2 +3 bytes for streaming header and end character
    send(":WAVeform:STReaming 1");
    auto data = send_recv_data(":WAVEFORM:DATA?", static_cast<std::size_t>(points * segments + 3));
    LOG(DEBUG) << "Retrieved " << data.size() << " words from interface";

    // Build data vector:
    std::vector<uint16_t> channel_data;
    channel_data.reserve(2 + preamble.size() + data.size());
    // 0th word:   total channel data length
    channel_data.push_back(2 + preamble.size() + data.size());
    // 1st word:   preamble length (n)
    channel_data.push_back(preamble.size());
    // n words:    preamble
    channel_data.insert(channel_data.end(), preamble.begin(), preamble.end());
    // n+1st word: data length (m)
    channel_data.push_back(data.size());
    // m words:    data
    channel_data.insert(channel_data.end(), data.begin(), data.end());

    LOG(DEBUG) << "Returning  data with " << channel_data.size() << " words";
    return channel_data;
}

constexpr std::chrono::seconds TIMEOUT {1};
constexpr std::size_t BUFFER_SIZE {2048};

void KeysightScopeSatellite::send(std::string_view command) {
    // Create future for message
    auto length_future = socket_.async_send(asio::buffer(command), asio::use_future);

    // Run IO context for timeout
    io_context_.restart();
    io_context_.run_for(TIMEOUT);

    // If IO context not stopped, then no message received
    if(!io_context_.stopped()) {
        // Cancel async operations
        socket_.cancel();
        return; // TODO(stephan.lachnit): throw
    }

    length_future.get();
}

std::string KeysightScopeSatellite::recv() {
    std::string buffer;
    buffer.resize(BUFFER_SIZE);

    // Create future for message
    auto length_future = socket_.async_receive(asio::buffer(buffer), asio::use_future);

    // Run IO context for timeout
    io_context_.restart();
    io_context_.run_for(TIMEOUT);

    // If IO context not stopped, then no message received
    if(!io_context_.stopped()) {
        // Cancel async operations
        socket_.cancel();
        return buffer; // TODO(stephan.lachnit): throw
    }

    // Check length
    const auto length = length_future.get();
    if(length > BUFFER_SIZE) {
        // TODO(stephan.lachnit): throw
    }

    buffer.resize(length);
    return buffer;
}

std::vector<std::uint16_t> KeysightScopeSatellite::recv_data(std::size_t elements) {
    std::vector<std::uint16_t> buffer;
    buffer.resize(elements);

    // Create future for message
    auto length_future = socket_.async_receive(asio::buffer(buffer), asio::use_future);

    // Run IO context for timeout
    io_context_.restart();
    io_context_.run_for(TIMEOUT);

    // If IO context not stopped, then no message received
    if(!io_context_.stopped()) {
        // Cancel async operations
        socket_.cancel();
        return buffer; // TODO(stephan.lachnit): throw
    }

    // Check length
    const auto length = length_future.get();
    if(length > elements * 2) {
        // TODO(stephan.lachnit): throw
    }

    buffer.resize(length);
    return buffer;
}

std::string KeysightScopeSatellite::send_recv(std::string_view command) {
    LOG(TRACE) << "Sending command  " << command;
    send(command);
    return recv();
}

std::vector<std::uint16_t> KeysightScopeSatellite::send_recv_data(std::string_view command, std::size_t elements) {
    LOG(TRACE) << "Sending command  " << command;
    send(command);
    return recv_data(elements);
}
