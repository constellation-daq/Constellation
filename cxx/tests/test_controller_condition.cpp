/**
 * @copyright Copyright (c) 2026 DESY and the Constellation authors.
 * This software is distributed under the terms of the EUPL-1.2 License, copied verbatim in the file "LICENSE.md".
 * SPDX-License-Identifier: EUPL-1.2
 */

#include <atomic>
#include <chrono>
#include <cstdint>
#include <future>
#include <string>
#include <thread>

#include <catch2/catch_test_macros.hpp>

#include "constellation/controller/MeasurementCondition.hpp"
#include "constellation/core/config/value_types.hpp"
#include "constellation/core/log/Logger.hpp"
#include "constellation/core/utils/ManagerLocator.hpp"

#include "chirp_mock.hpp"
#include "cmdp_mock.hpp"
#include "dummy_controller.hpp"

using namespace constellation::config;
using namespace constellation::controller;
using namespace constellation::log;
using namespace constellation::utils;
using namespace std::chrono_literals;

namespace {
    // Sender "Sputnik.One" publishes EVENT_RATE = 10, returns whether the condition is met within three seconds
    bool condition_met(const std::string& remote, const std::string& metric) {
        create_chirp_manager();
        DummyController controller {"ctrl"};
        controller.start();
        CMDPSender sender {"Sputnik.One"};
        sender.mockChirpService();

        const MetricCondition condition {
            remote, metric, std::int64_t(10), [](const Scalar& a, const Scalar& b) { return a == b; }, "=="};

        std::atomic_bool running {true};
        Logger logger {"TEST"};
        auto waiting = std::async(std::launch::async, [&]() { condition.await(running, controller, logger); });

        bool met = false;
        for(int i = 0; i < 30 && !met; ++i) {
            sender.sendStatMessage("EVENT_RATE", "Hz", std::int64_t(10));
            met = waiting.wait_for(100ms) == std::future_status::ready;
        }

        running = false;
        waiting.get();
        controller.stop();
        ManagerLocator::getCHIRPManager()->forgetDiscoveredServices();
        return met;
    }
} // namespace

TEST_CASE("Metric condition with exact names", "[controller]") {
    REQUIRE(condition_met("Sputnik.One", "EVENT_RATE"));
}

TEST_CASE("Metric condition with lower-case satellite name", "[controller]") {
    REQUIRE(condition_met("sputnik.one", "EVENT_RATE"));
}

TEST_CASE("Metric condition with lower-case metric name", "[controller]") {
    REQUIRE(condition_met("Sputnik.One", "event_rate"));
}
