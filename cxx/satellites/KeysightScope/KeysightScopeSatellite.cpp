/**
 * @file
 * @brief Implementation of the Keysight Oscilloscope satellite
 *
 * @copyright Copyright (c) 2026 DESY and the Constellation authors.
 * This software is distributed under the terms of the EUPL-1.2 License, copied verbatim in the file "LICENSE.md".
 * SPDX-License-Identifier: EUPL-1.2
 */

#include "KeysightScopeSatellite.hpp"

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <asio.hpp>
#include <asio/buffer.hpp>
#include <asio/ip/address_v4.hpp>
#include <asio/system_error.hpp>
#include <asio/use_future.hpp>

#include "constellation/core/config/Configuration.hpp"
#include "constellation/core/config/exceptions.hpp"
#include "constellation/core/log/log.hpp"
#include "constellation/core/metrics/stat.hpp"
#include "constellation/core/networking/asio_helpers.hpp"
#include "constellation/core/protocol/CSCP_definitions.hpp"
#include "constellation/core/utils/enum.hpp"
#include "constellation/core/utils/string.hpp"
#include "constellation/satellite/exceptions.hpp"
#include "constellation/satellite/TransmitterSatellite.hpp"

using namespace constellation::satellite;
using namespace constellation::config;
using namespace constellation::networking;
using namespace constellation::protocol;
using namespace constellation::utils;
using namespace std::chrono_literals;

KeysightScopeSatellite::KeysightScopeSatellite(std::string_view type, std::string_view name, std::string_view version)
    : TransmitterSatellite(type, name, version), socket_(io_context_) {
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
                         return send_recv(command);
                     });
}

void KeysightScopeSatellite::initializing(Configuration& config) {
    const auto address_str = config.get<std::string>("address");
    const auto port = config.get<std::uint16_t>("port", 5025);

    asio::ip::address_v4 address;
    try {
        address = asio::ip::make_address_v4(address_str);
    } catch(const asio::system_error& error) {
        throw InvalidValueError(config, "address", error.what());
    }

    LOG(INFO) << "Connecting to " << to_uri(address, port);
    const asio::ip::tcp::endpoint endpoint = {address, port};
    socket_.connect(endpoint);
    // socket_.bind(endpoint); // TODO(stephan.lachnit): rethrow

    // Identify device
    const auto idn = send_recv("*IDN?");
    LOG(INFO) << "Connected to Oscilloscope " << idn;

    // Send configuration to scope
    const auto params = config.getArray<std::string>("params");
    for(const auto& param : params) {
        if(!param.empty() && param[0] != '#') {
            send(param);
        }
    }

    // Cache channels that were activated in config
    channels_.clear();
    for(int i = 1; i <= 4; i++) {
        std::string cmd = ":CHANNEL" + std::to_string(i) + ":DISPLAY?";
        if(std::stoi(send_recv(cmd)) == 1) {
            channels_.push_back(i);
        }
    }

    // check if a digital channel is enabled: If so read all
    read_digital_channels_ = false;
    for(int i = 0; i < 16; ++i) {
        std::string cmd = (":DIGITAL" + std::to_string(i) + ":DISPLAY?");
        if(std::stoi(send_recv(cmd)) == 1) {
            read_digital_channels_ = true;
            break;
        }
    }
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
