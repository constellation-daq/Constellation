/**
 * @file
 * @brief Tests for CHIRP manager
 *
 * @copyright Copyright (c) 2023 DESY and the Constellation authors.
 * This software is distributed under the terms of the EUPL-1.2 License, copied verbatim in the file "LICENSE.md".
 * SPDX-License-Identifier: EUPL-1.2
 */

#include <any>
#include <atomic>
#include <chrono> // IWYU pragma: keep
#include <cstddef>
#include <future>
#include <memory>
#include <thread>
#include <utility>

#include <asio.hpp>
#include <catch2/catch_test_macros.hpp>

#include "constellation/core/chirp/Manager.hpp"
#include "constellation/core/chirp/MulticastSocket.hpp"
#include "constellation/core/message/CHIRPMessage.hpp"
#include "constellation/core/protocol/CHIRP_definitions.hpp"

#include "chirp_mock.hpp"

using namespace constellation::chirp;
using namespace constellation::message;
using namespace constellation::protocol::CHIRP;
using namespace std::chrono_literals;

namespace {
    struct ReentrantCallbackContext {
        Manager* manager {};
        std::promise<void> finished;
        bool registered {};
        bool unregistered {};
    };

    void followup_callback(
        // NOLINTNEXTLINE(performance-unnecessary-value-param): callback typedef requires value parameters.
        DiscoveredService service,
        ServiceStatus status,
        std::any user_data) {
        static_cast<void>(service.identifier);
        static_cast<void>(status);
        user_data.reset();
    }

    void reentrant_callback(
        // NOLINTNEXTLINE(performance-unnecessary-value-param): callback typedef requires value parameters.
        DiscoveredService service,
        ServiceStatus status,
        std::any user_data) {
        static_cast<void>(service.identifier);
        static_cast<void>(status);
        const auto context = std::any_cast<std::shared_ptr<ReentrantCallbackContext>>(std::move(user_data));
        context->registered = context->manager->registerDiscoverCallback(&followup_callback, DATA, context);
        context->unregistered = context->manager->unregisterDiscoverCallback(&reentrant_callback, CONTROL);
        context->finished.set_value();
    }

    struct BlockingCallbackContext {
        std::promise<void> started;
        std::shared_future<void> release;
    };

    void blocking_callback(
        // NOLINTNEXTLINE(performance-unnecessary-value-param): callback typedef requires value parameters.
        DiscoveredService service,
        ServiceStatus status,
        std::any user_data) {
        static_cast<void>(service.identifier);
        static_cast<void>(status);
        const auto context = std::any_cast<std::shared_ptr<BlockingCallbackContext>>(std::move(user_data));
        context->started.set_value();
        context->release.wait();
    }

    struct SerializedCallbackContext {
        std::atomic_size_t discovered_count;
        std::atomic_size_t dead_count;
        std::promise<void> both_discovered;
        std::promise<void> first_dead_started;
        std::promise<void> second_dead_started;
        std::shared_future<void> release_first_dead;
    };

    void serialized_callback(
        // NOLINTNEXTLINE(performance-unnecessary-value-param): callback typedef requires value parameters.
        DiscoveredService service,
        ServiceStatus status,
        std::any user_data) {
        static_cast<void>(service.identifier);
        const auto context = std::any_cast<std::shared_ptr<SerializedCallbackContext>>(std::move(user_data));
        if(status == ServiceStatus::DISCOVERED && context->discovered_count.fetch_add(1) == 1) {
            context->both_discovered.set_value();
        } else if(status == ServiceStatus::DEAD) {
            if(context->dead_count.fetch_add(1) == 0) {
                context->first_dead_started.set_value();
                context->release_first_dead.wait();
            } else {
                context->second_dead_started.set_value();
            }
        }
    }
} // namespace

// NOLINTBEGIN(cert-err58-cpp,misc-use-anonymous-namespace)

TEST_CASE("Sorting of registered services", "[chirp]") {
    // test self not smaller than self
    REQUIRE_FALSE(RegisteredService({DATA, 0}) < RegisteredService({DATA, 0}));
    // test sorting after service identifier
    REQUIRE(RegisteredService({CONTROL, 1}) < RegisteredService({DATA, 0}));
    REQUIRE_FALSE(RegisteredService({DATA, 0}) < RegisteredService({CONTROL, 1}));
    // test port is ignored if service identifier is identical
    REQUIRE_FALSE(RegisteredService({DATA, 0}) < RegisteredService({DATA, 1}));
    REQUIRE_FALSE(RegisteredService({DATA, 0}) > RegisteredService({DATA, 1}));
}

TEST_CASE("Sorting of discovered services", "[chirp]") {
    const auto id1 = MD5Hash("a");
    const auto id2 = MD5Hash("b");
    const auto ip1 = asio::ip::make_address_v4("1.2.3.4");
    const auto ip2 = asio::ip::make_address_v4("4.3.2.1");

    // test self not smaller than self
    REQUIRE_FALSE(DiscoveredService({ip1, id1, DATA, 0}) < DiscoveredService({ip1, id1, DATA, 0}));
    // test ip does not change sorting
    REQUIRE_FALSE(DiscoveredService({ip1, id1, DATA, 0}) < DiscoveredService({ip2, id1, DATA, 0}));
    REQUIRE_FALSE(DiscoveredService({ip2, id1, DATA, 0}) < DiscoveredService({ip1, id1, DATA, 0}));
    // test host takes priority
    REQUIRE(DiscoveredService({ip1, id1, DATA, 1}) < DiscoveredService({ip1, id2, CONTROL, 0}));
    REQUIRE_FALSE(DiscoveredService({ip1, id2, CONTROL, 0}) < DiscoveredService({ip1, id1, DATA, 1}));
    // test service identifier takes priority if same host
    REQUIRE(DiscoveredService({ip1, id1, CONTROL, 1}) < DiscoveredService({ip1, id1, DATA, 0}));
    REQUIRE_FALSE(DiscoveredService({ip1, id1, DATA, 0}) < DiscoveredService({ip1, id1, CONTROL, 1}));
    // test port is ignored if same host and service identifier
    REQUIRE_FALSE(DiscoveredService({ip1, id1, DATA, 0}) < DiscoveredService({ip1, id1, DATA, 1}));
    REQUIRE_FALSE(DiscoveredService({ip1, id1, DATA, 0}) > DiscoveredService({ip1, id1, DATA, 1}));
}

TEST_CASE("Sorting of discover callbacks", "[chirp]") {
    auto* cb1 = reinterpret_cast<DiscoverCallback*>(1); // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast)
    auto* cb2 = reinterpret_cast<DiscoverCallback*>(2); // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast)
    const auto ud1 = std::make_any<int>(1);
    const auto ud2 = std::make_any<int>(2);

    // test self not smaller than self
    REQUIRE_FALSE(DiscoverCallbackEntry({cb1, DATA, ud1}) < DiscoverCallbackEntry({cb1, DATA, ud1}));
    // test user data does not change sorting
    REQUIRE_FALSE(DiscoverCallbackEntry({cb1, DATA, ud1}) < DiscoverCallbackEntry({cb1, DATA, ud2}));
    REQUIRE_FALSE(DiscoverCallbackEntry({cb1, DATA, ud2}) < DiscoverCallbackEntry({cb1, DATA, ud1}));
    // test callback address takes priority
    REQUIRE(DiscoverCallbackEntry({cb1, DATA, ud1}) < DiscoverCallbackEntry({cb2, CONTROL, ud1}));
    REQUIRE_FALSE(DiscoverCallbackEntry({cb2, CONTROL, ud1}) < DiscoverCallbackEntry({cb1, DATA, ud1}));
    // test service identifier takes priority if same callback address
    REQUIRE(DiscoverCallbackEntry({cb1, CONTROL, ud1}) < DiscoverCallbackEntry({cb1, DATA, ud1}));
}

TEST_CASE("Register services in CHIRP manager", "[chirp][chirp::manager]") {
    Manager manager {"group1", "sat1", get_loopback_if()};

    // test that first register works
    REQUIRE(manager.registerService(CONTROL, 23999));
    // test that second register does not work
    REQUIRE_FALSE(manager.registerService(CONTROL, 23999));
    // test that second register on a different port does not work
    REQUIRE_FALSE(manager.registerService(CONTROL, 24000));
    // test that unregistering works
    REQUIRE(manager.unregisterService(CONTROL, 23999));
    // test that unregistering for not registered service does not work
    REQUIRE_FALSE(manager.unregisterService(CONTROL, 23999));
    // test unregister all services
    manager.registerService(CONTROL, 23999);
    manager.registerService(DATA, 24000);
    REQUIRE(manager.getRegisteredServices().size() == 2);
    manager.unregisterServices();
    REQUIRE(manager.getRegisteredServices().empty());
}

TEST_CASE("Register callbacks in CHIRP manager", "[chirp][chirp::manager]") {
    Manager manager {"group1", "sat1", get_loopback_if()};

    // DiscoverCallback signature NOLINTNEXTLINE(performance-unnecessary-value-param)
    const auto callback = [](DiscoveredService, ServiceStatus, std::any) {};

    // test that first register works
    REQUIRE(manager.registerDiscoverCallback(callback, CONTROL, nullptr));
    // test that second register does not work
    REQUIRE_FALSE(manager.registerDiscoverCallback(callback, CONTROL, nullptr));
    // test that unregistering works
    REQUIRE(manager.unregisterDiscoverCallback(callback, CONTROL));
    // test that unregistering for not registered service does not work
    REQUIRE_FALSE(manager.unregisterDiscoverCallback(callback, CONTROL));

    // coverage test for unregister all services
    manager.registerDiscoverCallback(callback, CONTROL, nullptr);
    manager.registerDiscoverCallback(callback, HEARTBEAT, nullptr);
    manager.unregisterDiscoverCallbacks();
}

TEST_CASE("Get async timeout in CHIRP manager", "[chirp][chirp::manager]") {
    Manager manager {"group1", "sat1", get_loopback_if()};
    manager.start();
    // This is purely a coverage test to ensure that the async receive works
    std::this_thread::sleep_for(100ms);
}

TEST_CASE("Ignore CHIRP message from other group in CHIRP manager", "[chirp][chirp::manager]") {
    MulticastSocket sender {get_loopback_if(), asio::ip::address_v4(MULTICAST_ADDRESS), PORT};
    Manager manager {"group1", "sat1", get_loopback_if()};
    manager.start();

    const auto asm_msg = CHIRPMessage(OFFER, "group2", "sat2", CONTROL, 23999).assemble();
    sender.sendMessage(asm_msg);

    REQUIRE(manager.getDiscoveredServices().empty());
}

TEST_CASE("Ignore CHIRP message from self in CHIRP manager", "[chirp][chirp::manager]") {
    MulticastSocket sender {get_loopback_if(), asio::ip::address_v4(MULTICAST_ADDRESS), PORT};
    Manager manager {"group1", "sat1", get_loopback_if()};
    manager.start();

    const auto asm_msg = CHIRPMessage(OFFER, "group1", "sat1", CONTROL, 23999).assemble();
    sender.sendMessage(asm_msg);

    REQUIRE(manager.getDiscoveredServices().empty());
}

TEST_CASE("Discover services in CHIRP manager", "[chirp][chirp::manager]") {
    Manager manager1 {"group1", "sat1", get_loopback_if()};
    Manager manager2 {"group1", "sat2", get_loopback_if()};
    manager2.start();

    // Register service, should send OFFER
    manager1.registerService(DATA, 24000);
    // Wait a bit ensure we received the message
    std::this_thread::sleep_for(100ms);
    // Test that we discovered the service
    const auto services_1 = manager2.getDiscoveredServices();
    REQUIRE(services_1.size() == 1);

    // Test that message is correct
    REQUIRE(services_1[0].host_id == manager1.getHostID());
    REQUIRE(services_1[0].address == asio::ip::make_address_v4("127.0.0.1"));
    REQUIRE(services_1[0].identifier == DATA);
    REQUIRE(services_1[0].port == 24000);

    // Register other services
    manager1.registerService(MONITORING, 65000);
    manager1.registerService(HEARTBEAT, 65001);
    std::this_thread::sleep_for(100ms);

    // Test that we discovered the services
    REQUIRE(manager2.getDiscoveredServices().size() == 3);
    // Unregister a service
    manager1.unregisterService(MONITORING, 65000);
    std::this_thread::sleep_for(100ms);
    // Test that we discovered DEPART message
    REQUIRE(manager2.getDiscoveredServices().size() == 2);
    // Now test that we can filter a service category
    REQUIRE(manager2.getDiscoveredServices(HEARTBEAT).size() == 1);
    // Test that we can forget services
    manager2.forgetDiscoveredService(HEARTBEAT, manager1.getHostID());
    REQUIRE(manager2.getDiscoveredServices().size() == 1);
    manager2.forgetDiscoveredServices(MD5Hash("Some-nonexistent-host-id"));
    manager2.forgetDiscoveredServices(manager1.getHostID());
    manager2.forgetDiscoveredServices();
    REQUIRE(manager2.getDiscoveredServices().empty());

    // Register new services
    manager1.unregisterServices();
    manager1.registerService(CONTROL, 40001);
    manager1.registerService(DATA, 40002);
    std::this_thread::sleep_for(100ms);
    // Test that we discovered services
    REQUIRE(manager2.getDiscoveredServices().size() == 2);
    // Unregister all services
    manager1.unregisterServices();
    std::this_thread::sleep_for(100ms);
    // Test that we discovered DEPART messages
    REQUIRE(manager2.getDiscoveredServices().empty());
}

TEST_CASE("Execute callbacks in CHIRP manager", "[chirp][chirp::manager]") {
    Manager manager1 {"group1", "sat1", get_loopback_if()};
    Manager manager2 {"group1", "sat2", get_loopback_if()};
    manager2.start();

    // Callback test struct to test if callback was properly executed
    struct CBTest {
        ServiceStatus status {};
        DiscoveredService service {}; // NOLINT(bugprone-invalid-enum-default-initialization)
        std::atomic_bool executed {false};
    };
    CBTest cb_test_data {};

    // Create a callback, use pointer to access test variable
    const auto callback = [](DiscoveredService service, ServiceStatus status, std::any cb_info) {
        auto* cb_test_data_p = std::any_cast<CBTest*>(cb_info);
        cb_test_data_p->status = status;
        cb_test_data_p->service = std::move(service);
        // Set callback as executed
        cb_test_data_p->executed = true;
    };

    // Register callback for CONTROL
    manager2.registerDiscoverCallback(callback, CONTROL, &cb_test_data);
    // Register CONTROL service
    manager1.registerService(CONTROL, 50100);
    // Wait for execution of callback
    while(!cb_test_data.executed) {
        std::this_thread::sleep_for(1ms);
    }
    cb_test_data.executed = false;
    // Test that we correct OFFER callback
    REQUIRE(cb_test_data.status == ServiceStatus::DISCOVERED);
    REQUIRE(cb_test_data.service.identifier == CONTROL);
    REQUIRE(cb_test_data.service.port == 50100);

    // Unregister service
    manager1.unregisterService(CONTROL, 50100);
    // Wait for execution of callback
    while(!cb_test_data.executed) {
        std::this_thread::sleep_for(1ms);
    }
    cb_test_data.executed = false;
    // Test that we got DEPART callback
    REQUIRE(cb_test_data.status == ServiceStatus::DEPARTED);

    // Forget service of a host:
    manager1.registerService(CONTROL, 50100);
    // Wait for execution of callback
    while(!cb_test_data.executed) {
        std::this_thread::sleep_for(1ms);
    }
    cb_test_data.executed = false;
    manager2.forgetDiscoveredService(CONTROL, cb_test_data.service.host_id);
    // Wait for execution of callback
    while(!cb_test_data.executed) {
        std::this_thread::sleep_for(1ms);
    }
    cb_test_data.executed = false;
    // Test that we got DEAD callback
    REQUIRE(cb_test_data.status == ServiceStatus::DEAD);

    // Unregister callback
    manager2.unregisterDiscoverCallback(callback, CONTROL);
    // Register CONTROL service
    manager1.registerService(CONTROL, 50100);
    // Wait a bit to check for execution of callback
    std::this_thread::sleep_for(100ms);
    // Test that callback was not executed
    REQUIRE_FALSE(cb_test_data.executed);

    // Register callback for HEARTBEAT and MONITORING
    manager2.registerDiscoverCallback(callback, HEARTBEAT, &cb_test_data);
    manager2.registerDiscoverCallback(callback, MONITORING, &cb_test_data);
    // Register HEARTBEAT service
    manager1.registerService(HEARTBEAT, 50200);
    // Wait for execution of callback
    while(!cb_test_data.executed) {
        std::this_thread::sleep_for(1ms);
    }
    cb_test_data.executed = false;
    // Test that we got HEARTBEAT callback
    REQUIRE(cb_test_data.service.identifier == HEARTBEAT);
    // Register MONITORING service
    manager1.registerService(MONITORING, 50300);
    // Wait for execution of callback
    while(!cb_test_data.executed) {
        std::this_thread::sleep_for(1ms);
    }
    cb_test_data.executed = false;
    // Test that we got MONITORING callback
    REQUIRE(cb_test_data.service.identifier == MONITORING);

    // Unregister all callbacks
    manager2.unregisterDiscoverCallbacks();
    // Unregister all services
    manager1.unregisterServices();
    // Wait a bit to check for execution of callback
    std::this_thread::sleep_for(100ms);
    // Test that callback was not executed
    REQUIRE_FALSE(cb_test_data.executed);
}

TEST_CASE("CHIRP callbacks can update the callback registry", "[chirp][chirp::manager]") {
    Manager provider {"callback-reentrant", "provider", get_loopback_if()};
    Manager manager {"callback-reentrant", "consumer", get_loopback_if()};
    const auto context = std::make_shared<ReentrantCallbackContext>();
    context->manager = &manager;
    auto finished = context->finished.get_future();

    REQUIRE(manager.registerDiscoverCallback(&reentrant_callback, CONTROL, context));
    manager.start();
    REQUIRE(provider.registerService(CONTROL, 50110));
    REQUIRE(finished.wait_for(3s) == std::future_status::ready);
    finished.get();

    REQUIRE(context->registered);
    REQUIRE(context->unregistered);
    REQUIRE(manager.unregisterDiscoverCallback(&followup_callback, DATA));

    const auto reregistered_context = std::make_shared<ReentrantCallbackContext>();
    reregistered_context->manager = &manager;
    REQUIRE(manager.registerDiscoverCallback(&reentrant_callback, CONTROL, reregistered_context));
    REQUIRE(manager.unregisterDiscoverCallback(&reentrant_callback, CONTROL));
    REQUIRE(provider.unregisterService(CONTROL, 50110));
}

TEST_CASE("CHIRP callback unregistration waits for active callbacks", "[chirp][chirp::manager]") {
    Manager provider {"callback-unregister", "provider", get_loopback_if()};
    Manager manager {"callback-unregister", "consumer", get_loopback_if()};
    std::promise<void> release_callback;
    const auto context = std::make_shared<BlockingCallbackContext>();
    context->release = release_callback.get_future().share();
    const auto started = context->started.get_future();

    REQUIRE(manager.registerDiscoverCallback(&blocking_callback, CONTROL, context));
    manager.start();
    REQUIRE(provider.registerService(CONTROL, 50111));
    REQUIRE(started.wait_for(3s) == std::future_status::ready);

    std::promise<void> unregister_started_promise;
    const auto unregister_started = unregister_started_promise.get_future();
    auto unregistered = std::async(std::launch::async, [&manager, &unregister_started_promise]() {
        unregister_started_promise.set_value();
        return manager.unregisterDiscoverCallback(&blocking_callback, CONTROL);
    });
    const auto unregister_started_in_time = unregister_started.wait_for(3s) == std::future_status::ready;
    const auto waited_for_active_callback = unregistered.wait_for(50ms) == std::future_status::timeout;
    release_callback.set_value();
    const auto unregister_completed = unregistered.wait_for(3s) == std::future_status::ready;
    if(unregister_completed) {
        REQUIRE(unregistered.get());
    }
    REQUIRE(unregister_started_in_time);
    REQUIRE(waited_for_active_callback);
    REQUIRE(unregister_completed);
    REQUIRE(provider.unregisterService(CONTROL, 50111));
}

TEST_CASE("Unregister all CHIRP callbacks waits for active callbacks", "[chirp][chirp::manager]") {
    Manager provider {"callback-unregister-all", "provider", get_loopback_if()};
    Manager manager {"callback-unregister-all", "consumer", get_loopback_if()};
    std::promise<void> release_callback;
    const auto context = std::make_shared<BlockingCallbackContext>();
    context->release = release_callback.get_future().share();
    const auto callback_started = context->started.get_future();

    REQUIRE(manager.registerDiscoverCallback(&blocking_callback, DATA, context));
    manager.start();
    REQUIRE(provider.registerService(DATA, 50114));
    REQUIRE(callback_started.wait_for(3s) == std::future_status::ready);

    std::promise<void> unregister_started_promise;
    const auto unregister_started = unregister_started_promise.get_future();
    auto unregistered = std::async(std::launch::async, [&manager, &unregister_started_promise]() {
        unregister_started_promise.set_value();
        manager.unregisterDiscoverCallbacks();
    });
    const auto unregister_started_in_time = unregister_started.wait_for(3s) == std::future_status::ready;
    const auto waited_for_active_callback = unregistered.wait_for(50ms) == std::future_status::timeout;
    release_callback.set_value();
    const auto unregister_completed = unregistered.wait_for(3s) == std::future_status::ready;
    if(unregister_completed) {
        unregistered.get();
    }

    REQUIRE(unregister_started_in_time);
    REQUIRE(waited_for_active_callback);
    REQUIRE(unregister_completed);
    REQUIRE(provider.unregisterService(DATA, 50114));
}

TEST_CASE("Concurrent CHIRP dispatches remain serialized", "[chirp][chirp::manager]") {
    Manager provider1 {"callback-serialized", "provider1", get_loopback_if()};
    Manager provider2 {"callback-serialized", "provider2", get_loopback_if()};
    Manager manager {"callback-serialized", "consumer", get_loopback_if()};
    std::promise<void> release_first_dead;
    const auto context = std::make_shared<SerializedCallbackContext>();
    context->release_first_dead = release_first_dead.get_future().share();
    const auto both_discovered = context->both_discovered.get_future();
    const auto first_dead_started = context->first_dead_started.get_future();
    const auto second_dead_started = context->second_dead_started.get_future();

    REQUIRE(manager.registerDiscoverCallback(&serialized_callback, CONTROL, context));
    manager.start();
    REQUIRE(provider1.registerService(CONTROL, 50112));
    REQUIRE(provider2.registerService(CONTROL, 50113));
    REQUIRE(both_discovered.wait_for(3s) == std::future_status::ready);

    const auto services = manager.getDiscoveredServices(CONTROL);
    REQUIRE(services.size() == 2);
    auto first_forget = std::async(
        std::launch::async, [&manager, host = services[0].host_id]() { manager.forgetDiscoveredService(CONTROL, host); });
    const auto first_entered = first_dead_started.wait_for(3s) == std::future_status::ready;

    std::promise<void> second_forget_started_promise;
    const auto second_forget_started = second_forget_started_promise.get_future();
    auto second_forget =
        std::async(std::launch::async, [&manager, host = services[1].host_id, &second_forget_started_promise]() {
            second_forget_started_promise.set_value();
            manager.forgetDiscoveredService(CONTROL, host);
        });
    const auto second_started = second_forget_started.wait_for(3s) == std::future_status::ready;
    const auto callbacks_serialized = second_dead_started.wait_for(50ms) == std::future_status::timeout;
    release_first_dead.set_value();

    const auto first_finished = first_forget.wait_for(3s) == std::future_status::ready;
    const auto second_callback_started = second_dead_started.wait_for(3s) == std::future_status::ready;
    const auto second_finished = second_forget.wait_for(3s) == std::future_status::ready;
    if(first_finished) {
        first_forget.get();
    }
    if(second_finished) {
        second_forget.get();
    }

    REQUIRE(first_entered);
    REQUIRE(second_started);
    REQUIRE(callbacks_serialized);
    REQUIRE(second_callback_started);
    REQUIRE(first_finished);
    REQUIRE(second_finished);
    REQUIRE(provider1.unregisterService(CONTROL, 50112));
    REQUIRE(provider2.unregisterService(CONTROL, 50113));
}

TEST_CASE("Send CHIRP requests in CHIRP manager", "[chirp][chirp::manager]") {
    Manager manager {"group1", "sat1", get_loopback_if()};
    MulticastSocket receiver {get_loopback_if(), asio::ip::address_v4(MULTICAST_ADDRESS), PORT};
    // Note: it seems we have to construct receiver after manager, else we do not receive messages
    // Why? we can only have one working recv binding to the same socket per process unfortunately :/

    // Start listening for request message
    auto raw_msg_fut = std::async(&MulticastSocket::recvMessage, &receiver, 10ms);
    // Send request
    manager.sendRequest(CONTROL);
    // Receive message
    const auto raw_msg = raw_msg_fut.get();
    const auto msg_from_manager =
        CHIRPMessage::disassemble(raw_msg.value().content); // NOLINT(bugprone-unchecked-optional-access)
    // Check message
    REQUIRE(msg_from_manager.getType() == REQUEST);
    REQUIRE(msg_from_manager.getServiceIdentifier() == CONTROL);
    REQUIRE(msg_from_manager.getPort() == 0);
}

TEST_CASE("Receive CHIRP requests in CHIRP manager", "[chirp][chirp::manager]") {
    Manager manager {"group1", "sat1", get_loopback_if()};
    MulticastSocket sender {get_loopback_if(), asio::ip::address_v4(MULTICAST_ADDRESS), PORT};
    // Note: we cannot test if an offer is actually replied, see `test_manager_send_request`

    // Register service
    manager.start();
    manager.registerService(CONTROL, 45454);
    // Send requests
    const auto asm_msg_a = CHIRPMessage(REQUEST, "group1", "sat2", CONTROL, 0).assemble();
    const auto asm_msg_b = CHIRPMessage(REQUEST, "group1", "sat2", DATA, 0).assemble();
    sender.sendMessage(asm_msg_a);
    sender.sendMessage(asm_msg_b);
    // Wait a bit ensure we received the message
    std::this_thread::sleep_for(100ms);

    // If everything worked, the corresponding lines should be marked as executed in coverage
}

TEST_CASE("Detect incorrect CHIRP message in CHIRP manager", "[chirp][chirp::manager]") {
    MulticastSocket sender {get_loopback_if(), asio::ip::address_v4(MULTICAST_ADDRESS), PORT};
    Manager manager {"group1", "sat1", get_loopback_if()};
    manager.start();

    // Create invalid message
    auto asm_msg = CHIRPMessage(REQUEST, "group1", "sat2", CONTROL, 0).assemble();
    asm_msg[0] = std::byte('X');
    // Send message
    sender.sendMessage(asm_msg);
    // Wait a bit ensure we received the message
    std::this_thread::sleep_for(100ms);

    // If everything worked, the corresponding lines should be marked as executed in coverage
}

TEST_CASE("Detect CHIRP OFFER message with port 0", "[chirp][chirp::manager]") {
    MulticastSocket sender {get_loopback_if(), asio::ip::address_v4(MULTICAST_ADDRESS), PORT};
    Manager manager {"group1", "sat1", get_loopback_if()};
    manager.start();

    const auto asm_msg = CHIRPMessage(OFFER, "group1", "sat2", CONTROL, 0).assemble();
    sender.sendMessage(asm_msg);

    // Wait a bit ensure we received the message
    std::this_thread::sleep_for(100ms);

    REQUIRE(manager.getDiscoveredServices().empty());
}

// NOLINTEND(cert-err58-cpp,misc-use-anonymous-namespace)
