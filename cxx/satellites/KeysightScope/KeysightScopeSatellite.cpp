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
#include "constellation/core/utils/string.hpp"
#include "constellation/satellite/exceptions.hpp"
#include "constellation/satellite/TransmitterSatellite.hpp"

#include "SCPILink.hpp"

using namespace constellation::satellite;
using namespace constellation::config;
using namespace constellation::protocol;
using namespace constellation::utils;
using namespace std::chrono_literals;

namespace {
    constexpr unsigned DIGITAL_CHANNELS = 16;
} // namespace

KeysightScopeSatellite::KeysightScopeSatellite(std::string_view type, std::string_view name, std::string_view version)
    : TransmitterSatellite(type, name, version) {
    register_metric("TRG", "", "Number of triggers received in the current run");
    register_metric("ACQ_TIME", "s", "Time from arming the scope until all segments of the acquisition were filled");
    register_metric("CYCLE_TIME", "s", "Total cycle time including acquisition and readout");
    register_metric("TRIGGER_RATE", "Hz", "Segments of the last acquisition divided by its acquisition time");
    register_metric("DEAD_TIME", "%", "Fraction of the last acquisition cycle spent reading out, blocking triggers");

    // States in which the satellite is connected to the scope
    const auto connected_states = CSCP::states_except({CSCP::State::NEW, CSCP::State::initializing, CSCP::State::ERROR});

    register_command(
        "query", "Query the oscilloscope with the provided command.", connected_states, [this](const std::string& command) {
            if(command.empty() || command.back() != '?') {
                throw SatelliteError("Invalid scope query " + quote(command) + ", needs to end with " + "?"_quote);
            }
            // Disallow reading the event registers since it clears them
            const auto header = transform(command.starts_with(':') ? command.substr(1) : command, ::toupper);
            if(header == "ADER?" || header == "PDER?") {
                throw SatelliteError("Query " + quote(command) +
                                     " clears an event register used by the satellite and is not allowed");
            }
            return link()->query(command);
        });
    register_command("get_errors",
                     "Read and clear all entries of the oscilloscope's error queue. Returns the list of errors, which is "
                     "empty if there were none.",
                     connected_states,
                     [this]() { return link()->queryErrors(); });
}

std::vector<std::string> KeysightScopeSatellite::command_errors(SCPILink& scope, const std::string& command) {
    scope.send(command);
    auto errors = scope.queryErrors();
    if(!errors.empty()) {
        LOG(DEBUG) << "Oscilloscope rejected " << quote(command) << ": " << range_to_string(errors);
    }
    return errors;
}

void KeysightScopeSatellite::configure(SCPILink& scope,
                                       const std::string& command,
                                       const Section& section,
                                       std::string_view key) {
    if(const auto errors = command_errors(scope, command); !errors.empty()) {
        throw InvalidValueError(section, key, "oscilloscope rejected " + quote(command) + ": " + range_to_string(errors));
    }
}

std::optional<unsigned> KeysightScopeSatellite::number_suffix(std::string_view text, std::string_view prefix) {
    if(!text.starts_with(prefix)) {
        return std::nullopt;
    }
    unsigned number {};
    const auto suffix = text.substr(prefix.size());
    const auto [ptr, ec] = std::from_chars(suffix.data(), suffix.data() + suffix.size(), number);
    if(suffix.empty() || ec != std::errc() || ptr != suffix.data() + suffix.size()) {
        return std::nullopt;
    }
    return number;
}

void KeysightScopeSatellite::initializing(Configuration& config) {
    constexpr unsigned MAX_ANALOG_INPUTS = 64;

    const auto address = config.get<std::string>("address");
    const auto port = config.get<std::uint16_t>("port", 5025);
    const auto timeout = config.get<std::chrono::milliseconds>("timeout", 5000ms);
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

    // Detect the number of analog inputs by pinging them and switching all off
    std::size_t analog_inputs = 0;
    while(analog_inputs < MAX_ANALOG_INPUTS) {
        const auto channel = ":CHANnel" + std::to_string(analog_inputs + 1);
        if(!command_errors(*scope, channel + ":DISPlay ON").empty()) {
            break;
        }
        const auto displayed = scope->queryNumber<int>(channel + ":DISPlay?");
        scope->send(channel + ":DISPlay OFF");
        if(displayed == 0) {
            break;
        }
        ++analog_inputs;
    }
    if(analog_inputs == 0) {
        throw SatelliteError("Oscilloscope failed to switch on any analog channel");
    }
    LOG(INFO) << "Detected " << analog_inputs << " analog inputs";

    sources_.clear();

    // Analog channels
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

        if(number < 1 || number > analog_inputs) {
            throw InvalidKeyError(config, key, "channel number needs to be between 1 and " + std::to_string(analog_inputs));
        }

        const auto& section = config.getSection(key);
        const auto channel = ":CHANnel" + std::to_string(number);
        configure(*scope, channel + ":DISPlay ON", config, key);

        const auto coupling = section.getOptional<Coupling>("coupling");
        if(coupling.has_value()) {
            configure(*scope, channel + ":INPut " + to_string(coupling.value()), section, "coupling");
        }
        const auto scale = section.getOptional<double>("scale");
        if(scale.has_value()) {
            configure(*scope, channel + ":SCALe " + std::to_string(scale.value()), section, "scale");
        }
        const auto offset = section.getOptional<double>("offset");
        if(offset.has_value()) {
            configure(*scope, channel + ":OFFSet " + std::to_string(offset.value()), section, "offset");
        }
        sources_.emplace_back("CHANnel" + std::to_string(number));
    }

    // Digital channels
    if(config.has("digital")) {
        // Enable digital acquisition
        LOG(INFO) << "Enabling digital channels";
        const auto errors = command_errors(*scope, ":ENABle DIGital");
        if(!errors.empty()) {
            throw SatelliteError("Oscilloscope has no digital channels: " + range_to_string(errors));
        }

        sources_.emplace_back("PODALL");
        const auto& section = config.getSection("digital");

        // Enable all digital channels - they are read together anyway, and some scopes have problems
        // in the readout when only activating some digital channels
        for(unsigned number = 0; number < DIGITAL_CHANNELS; ++number) {
            configure(*scope, ":DIGital" + std::to_string(number) + ":DISPlay ON", section, "channels");
        }

        if(section.has("threshold")) {
            std::string threshold;
            try {
                const auto digital_threshold = section.get<DigitalThreshold>("threshold");
                threshold = to_string(digital_threshold);
            } catch(InvalidTypeError& e) {
                const auto digital_threshold = section.get<double>("threshold");
                threshold = std::to_string(digital_threshold);
            }
            // The threshold is set per pod: channels 0-7 are pod 1, channels 8-15 pod 2
            configure(*scope, ":DIGital0:THReshold " + threshold, section, "threshold");
            configure(*scope, ":DIGital8:THReshold " + threshold, section, "threshold");
        }
    } else {
        // Switch off all digital channels
        LOG(INFO) << "Disabling digital channels";
        scope->send(":DISABle DIGital");
        for(unsigned number = 0; number < DIGITAL_CHANNELS; ++number) {
            scope->send(":DIGital" + std::to_string(number) + ":DISPlay OFF");
        }
    }

    if(sources_.empty()) {
        throw SatelliteError("No channels configured, add a `channel<N>` or a `digital` section to the configuration");
    }

    // Acquisition in segmented memory, switch interpolation off
    scope->send(":ACQuire:MODE SEGMented");
    scope->send(":ACQuire:INTerpolate OFF");
    auto& acquisition = config.getSection("acquisition");
    const auto segments = acquisition.get<std::uint64_t>("segments");
    transmit_segments_ = acquisition.get<bool>("transmit_segments", true);

    configure(*scope, ":ACQuire:SEGMented:COUNt " + std::to_string(segments), config, "segments");
    const auto points = acquisition.getOptional<std::uint64_t>("points");
    if(points.has_value()) {
        configure(*scope, ":ACQuire:POINts:ANALog " + std::to_string(points.value()), config, "points");
    }
    const auto sample_rate = acquisition.getOptional<double>("sample_rate");
    if(sample_rate.has_value()) {
        configure(*scope, ":ACQuire:SRATe:ANALog " + std::to_string(sample_rate.value()), config, "sample_rate");
    }

    // Time base
    const auto timebase = config.getOptionalSection("timebase");
    if(timebase.has_value()) {
        auto& section = timebase.value().get();

        const auto timebase_scale = section.getOptional<double>("scale");
        if(timebase_scale.has_value()) {
            configure(*scope, ":TIMebase:SCALe " + std::to_string(timebase_scale.value()), config, "scale");
        }
        const auto timebase_position = section.getOptional<double>("position");
        if(timebase_position.has_value()) {
            configure(*scope, ":TIMebase:POSition " + std::to_string(timebase_position.value()), config, "position");
        }
        const auto timebase_reference = section.getOptional<TimebaseReference>("reference");
        if(timebase_reference.has_value()) {
            configure(*scope, ":TIMebase:REFerence " + to_string(timebase_reference.value()), config, "reference");
        }
    }

    // Trigger
    const auto trigger = config.getOptionalSection("trigger");
    if(trigger.has_value()) {
        auto& section = trigger.value().get();
        const auto digital_enabled = std::ranges::find(sources_, "PODALL") != sources_.end();
        const auto mode = section.get<TriggerMode>("mode", TriggerMode::EDGE);
        if(mode == TriggerMode::PATTERN) {
            configure_trigger_pattern(*scope, section, analog_inputs, digital_enabled);
        } else {
            configure_trigger_edge(*scope, section, analog_inputs, digital_enabled);
        }

        // Never auto-trigger without a trigger event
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
        configure(*scope, command, config, "extra_commands");
    }

    // Wait until all commands are executed, then check that none of them failed
    scope->query("*OPC?");

    const auto errors = scope->queryErrors();
    if(!errors.empty()) {
        throw SatelliteError("Oscilloscope reported errors while applying the configuration: " + range_to_string(errors));
    }

    LOG(INFO) << "Configured sources " << range_to_string(sources_) << " with " << segments << " segments per acquisition";
}

void KeysightScopeSatellite::configure_trigger_edge(SCPILink& scope,
                                                    Section& section,
                                                    std::size_t analog_inputs,
                                                    bool digital_enabled) {

    const auto source = transform(section.get<std::string>("source"), ::toupper);
    std::string trigger_source;
    const auto analog = number_suffix(source, "CHANNEL");
    const auto digital_channel = number_suffix(source, "DIGITAL");
    if(analog.has_value() && analog.value() >= 1 && analog.value() <= analog_inputs) {
        trigger_source = "CHANnel" + std::to_string(analog.value());
    } else if(digital_channel.has_value() && digital_channel.value() < DIGITAL_CHANNELS) {
        if(!digital_enabled) {
            throw InvalidValueError(section, "source", "triggering on a digital channel requires the `digital` section");
        }
        trigger_source = "DIGital" + std::to_string(digital_channel.value());
    } else if(source == "AUX") {
        trigger_source = "AUX";
    } else {
        throw InvalidValueError(section, "source", "expected `CHANNEL<N>`, `DIGITAL<M>` or `AUX`");
    }

    configure(scope, ":TRIGger:MODE EDGE", section, "mode");
    configure(scope, ":TRIGger:EDGE:SOURce " + trigger_source, section, "source");
    const auto trigger_slope = section.getOptional<TriggerSlope>("slope");
    if(trigger_slope.has_value()) {
        configure(scope, ":TRIGger:EDGE:SLOPe " + to_string(trigger_slope.value()), section, "slope");
    }

    const auto trigger_level = section.getOptional<double>("level");
    if(trigger_level.has_value() && digital_channel.has_value()) {
        throw InvalidCombinationError(
            section, {"source", "level"}, "digital channels trigger at the threshold provided in the `digital` section");
    }
    if(trigger_level.has_value()) {
        configure(scope, ":TRIGger:LEVel " + trigger_source + "," + std::to_string(trigger_level.value()), section, "level");
    }
}

void KeysightScopeSatellite::configure_trigger_pattern(SCPILink& scope,
                                                       Section& section,
                                                       std::size_t analog_inputs,
                                                       bool digital_enabled) {
    scope.send(":TRIGger:MODE ADVanced");
    configure(scope, ":TRIGger:ADVanced:MODE PATTern", section, "mode");
    const auto condition = section.get<PatternCondition>("condition", PatternCondition::ENTERED);
    configure(scope, ":TRIGger:ADVanced:PATTern:CONDition " + to_string(condition), section, "condition");

    // First, set all channels to DONTCARE
    for(std::size_t number = 1; number <= analog_inputs; ++number) {
        scope.send(":TRIGger:ADVanced:PATTern:LOGic CHANnel" + std::to_string(number) + ",DONTcare");
    }
    if(digital_enabled) {
        for(unsigned number = 0; number < DIGITAL_CHANNELS; ++number) {
            scope.send(":TRIGger:ADVanced:PATTern:LOGic DIGital" + std::to_string(number) + ",DONTcare");
        }
    }

    bool pattern_defined = false;
    for(const auto& key : section.getKeys()) {
        if(key == "mode" || key == "condition") {
            continue;
        }

        std::string source;
        const auto analog = number_suffix(key, "channel");
        const auto digital = number_suffix(key, "digital");
        if(analog.has_value()) {
            if(analog.value() < 1 || analog.value() > analog_inputs) {
                throw InvalidKeyError(
                    section, key, "channel number needs to be between 1 and " + std::to_string(analog_inputs));
            }
            source = "CHANnel" + std::to_string(analog.value());
        } else if(digital.has_value()) {
            if(!digital_enabled) {
                throw InvalidKeyError(section, key, "triggering on a digital channel requires the `digital` section");
            }
            if(digital.value() >= DIGITAL_CHANNELS) {
                throw InvalidKeyError(section, key, "digital channel numbers need to be between 0 and 15");
            }
            source = "DIGital" + std::to_string(digital.value());
        } else {
            throw InvalidKeyError(section, key, "expected `mode`, `condition`, `channel<N>` or `digital<M>`");
        }

        const auto& channel = section.getSection(key);
        const auto logic = channel.get<PatternLogic>("logic");
        configure(scope, ":TRIGger:ADVanced:PATTern:LOGic " + source + "," + to_string(logic), channel, "logic");
        pattern_defined = pattern_defined || logic != PatternLogic::DONTCARE;

        const auto level = channel.getOptional<double>("level");
        if(level.has_value() && digital.has_value()) {
            throw InvalidKeyError(
                channel, "level", "digital channels trigger at the threshold provided in the `digital` section");
        }
        if(level.has_value()) {
            configure(scope,
                      ":TRIGger:ADVanced:PATTern:THReshold:LEVel " + source + "," + std::to_string(level.value()),
                      channel,
                      "level");
        }
    }

    if(!pattern_defined) {
        throw InvalidValueError(section,
                                "mode",
                                "pattern trigger needs at least one `channel<N>` or `digital<M>` section with a "
                                "logic other than `DONTCARE`");
    }
}

void KeysightScopeSatellite::starting(std::string_view /*run_identifier*/) {
    // Reset trigger counter
    triggers_seen_ = 0;
    STAT("TRG", triggers_seen_);

    setBORTag("idn", idn_);
    setBORTag("sources", sources_);
}

void KeysightScopeSatellite::running(const std::stop_token& stop_token) {
    acquisition_armed_ = false;
    std::chrono::steady_clock::time_point scope_acq_start {};

    while(!stop_token.stop_requested()) {

        // Arm a single segmented acquisition
        if(!acquisition_armed_) {
            auto scope = link();
            scope->send(":STOP");

            // Clear the processing and acquisition done event registers
            scope->query(":PDER?");
            scope->query(":ADER?");

            // Arm the scope acquisition
            scope->send(":SINGle");
            acquisition_armed_ = true;
            scope_acq_start = std::chrono::steady_clock::now();
        }

        // Check if we have enough segments, otherwise sleep and check again
        const std::chrono::duration<double> waiting = std::chrono::steady_clock::now() - scope_acq_start;
        LOG(TRACE) << "Acquiring segments, waiting for " << waiting.count() << "s";
        if(link()->queryNumber<int>(":ADER?") == 0) {
            std::this_thread::sleep_for(10ms);
            continue;
        }

        // The acquisition is complete, wait for waveforms to be ready
        acquisition_armed_ = false;
        const auto acquisition_done = std::chrono::steady_clock::now();
        if(!wait_for_processing(5s)) {
            LOG(WARNING) << "Processing of the acquisition not done after timeout, reading waveforms anyway";
        }

        const auto segments = transmit_segments_ ? read_data_segments() : read_data();
        const auto readout_done = std::chrono::steady_clock::now();

        // Timing of this acquisition cycle
        const std::chrono::duration<double> acquisition_time = acquisition_done - scope_acq_start;
        const std::chrono::duration<double> processing_time = readout_done - acquisition_done;
        const auto cycle_time = acquisition_time + processing_time;
        STAT("ACQ_TIME", acquisition_time.count());
        STAT("CYCLE_TIME", cycle_time.count());
        STAT_IF("TRIGGER_RATE", static_cast<double>(segments) / acquisition_time.count(), acquisition_time.count() > 0.);
        STAT_IF("DEAD_TIME", 100. * (processing_time) / (cycle_time), cycle_time.count() > 0.);
    }
}

std::size_t KeysightScopeSatellite::read_data() {
    // Read all sources and create DataRecord
    auto data_record = newDataRecord(sources_.size());
    std::vector<std::string> preambles {};
    std::size_t segments = 0;
    std::size_t points = 0;
    for(const auto& source : sources_) {
        // Waveform source, preamble and data have to be read without interruption
        auto waveform = fetch_waveform(*link(), source);
        if(waveform.segments == 0) {
            LOG(INFO) << "No segments available for " << waveform.source << ", placing empty block";
        }
        preambles.emplace_back(std::move(waveform.preamble));
        data_record.addBlock(std::move(waveform.data));

        // These are the same for all waveforms
        points = waveform.points;
        segments = waveform.segments;
    }
    data_record.addTag("points", points);
    data_record.addTag("segments", segments);
    data_record.addTag("preambles", preambles);

    sendDataRecord(std::move(data_record));

    // Count the triggers that were actually read out
    triggers_seen_ += segments;
    STAT("TRG", triggers_seen_);
    LOG(DEBUG) << "Read " << segments << " segments of " << points << " points from " << sources_.size()
               << " sources, triggers seen: " << triggers_seen_;

    return segments;
}

std::size_t KeysightScopeSatellite::read_data_segments() {
    std::vector<Waveform> waveforms {};
    waveforms.reserve(sources_.size());
    std::size_t segments = 0;
    std::size_t points = 0;
    for(const auto& source : sources_) {
        auto waveform = fetch_waveform(*link(), source);
        if(waveform.segments == 0) {
            LOG(INFO) << "No segments available for " << waveform.source << ", placing empty blocks";
        } else if(segments != 0 && waveform.segments != segments) {
            throw CommunicationError("Source " + waveform.source + " has " + std::to_string(waveform.segments) +
                                     " segments, previous sources have " + std::to_string(segments));
        } else {
            segments = waveform.segments;
            points = waveform.points;
        }
        waveforms.emplace_back(std::move(waveform));
    }

    std::vector<std::string> preambles {};
    preambles.reserve(waveforms.size());
    for(const auto& waveform : waveforms) {
        preambles.emplace_back(waveform.preamble);
    }

    for(std::size_t segment = 0; segment < segments; ++segment) {
        auto data_record = newDataRecord(waveforms.size());
        for(const auto& waveform : waveforms) {
            if(waveform.segments == 0) {
                data_record.addBlock(std::vector<std::uint8_t> {});
                continue;
            }
            const auto segment_bytes = static_cast<std::ptrdiff_t>(waveform.points * sizeof(std::uint16_t));
            const auto begin = waveform.data.begin() + (static_cast<std::ptrdiff_t>(segment) * segment_bytes);
            data_record.addBlock(std::vector<std::uint8_t>(begin, begin + segment_bytes));
        }

        // Add preambles only for first of the segments
        if(segment == 0) {
            data_record.addTag("points", points);
            data_record.addTag("segments", segments);
            data_record.addTag("preambles", preambles);
        }

        sendDataRecord(std::move(data_record));
    }

    // Count the triggers that were actually read out
    triggers_seen_ += segments;
    STAT("TRG", triggers_seen_);
    LOG(DEBUG) << "Read " << segments << " segments of " << points << " points from " << sources_.size()
               << " sources into separate records, triggers seen: " << triggers_seen_;

    return segments;
}

bool KeysightScopeSatellite::wait_for_processing(std::chrono::milliseconds timeout) {
    const auto start = std::chrono::steady_clock::now();
    while(link()->queryNumber<int>(":PDER?") == 0) {
        if(std::chrono::steady_clock::now() - start > timeout) {
            return false;
        }
        std::this_thread::sleep_for(10ms);
    }
    return true;
}

void KeysightScopeSatellite::stopping() {

    // Stop acquisition, an incomplete acquisition keeps the segments captured so far
    link()->send(":STOP");

    if(acquisition_armed_) {
        acquisition_armed_ = false;

        // Wait for the remaining segments to be processed
        wait_for_processing(1s);

        const auto segments = link()->queryNumber<std::size_t>(":WAVeform:SEGMented:COUNt?");
        if(segments > 0) {
            LOG(INFO) << "Reading out incomplete acquisition with " << segments << " segments";
            const auto seg = transmit_segments_ ? read_data_segments() : read_data();
            LOG(DEBUG) << "Read " << seg << " additional segments";
        }
    }

    LOG(STATUS) << "Read out " << triggers_seen_ << " triggers";
}

KeysightScopeSatellite::Waveform KeysightScopeSatellite::fetch_waveform(SCPILink& scope, const std::string& source) {
    LOG(DEBUG) << "Retrieving waveform of " << source;
    scope.send(":WAVeform:SOURce " + source);

    Waveform waveform {source,
                       scope.query(":WAVeform:PREamble?"),
                       scope.queryNumber<std::size_t>(":WAVeform:POINts?"),
                       scope.queryNumber<std::size_t>(":WAVeform:SEGMented:COUNt?")};
    LOG(TRACE) << "Preamble: " << waveform.preamble;

    if(waveform.segments == 0) {
        return waveform;
    }

    // WORD format: 16 bit per point; for PODALL each word holds the 16 digital channels as bits
    const auto expected_bytes = waveform.points * waveform.segments * sizeof(std::uint16_t);
    waveform.data = scope.queryBlock(":WAVeform:DATA?");
    if(waveform.data.size() != expected_bytes) {
        throw CommunicationError("Received " + std::to_string(waveform.data.size()) + " bytes of waveform data for " +
                                 source + ", expected " + std::to_string(expected_bytes));
    }
    return waveform;
}
