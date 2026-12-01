/**
 * @file
 * @brief Metrics Manager
 *
 * @copyright Copyright (c) 2024 DESY and the Constellation authors.
 * This software is distributed under the terms of the EUPL-1.2 License, copied verbatim in the file "LICENSE.md".
 * SPDX-License-Identifier: EUPL-1.2
 */

#pragma once

#include <chrono>
#include <concepts>
#include <condition_variable>
#include <map>
#include <memory>
#include <mutex>
#include <queue>
#include <stop_token>
#include <string>
#include <string_view>
#include <thread>
#include <utility>

#include "constellation/build.hpp"
#include "constellation/core/config/value_types.hpp"
#include "constellation/core/log/Logger.hpp"
#include "constellation/core/metrics/Metric.hpp"
#include "constellation/core/utils/string_hash_map.hpp"
#include "constellation/core/utils/timers.hpp"

// Forward declaration
namespace constellation::utils {
    class ManagerLocator;
} // namespace constellation::utils

namespace constellation::metrics {

    /** Manager for Metrics handling & transmission */
    class MetricsManager {
    public:
        // No copy/move constructor/assignment
        /// @cond doxygen_suppress
        MetricsManager(MetricsManager& other) = delete;
        MetricsManager& operator=(MetricsManager other) = delete;
        MetricsManager(MetricsManager&& other) = delete;
        MetricsManager& operator=(MetricsManager&& other) = delete;
        /// @endcond

        CNSTLN_API virtual ~MetricsManager() noexcept;

        /**
         * Register a (manually triggered) metric
         *
         * @param metric Shared pointer to the metric
         * @param dynamic Boolean indicating a dynamically registered metric
         */
        CNSTLN_API void registerMetric(std::shared_ptr<Metric> metric, bool dynamic = false);

        /**
         * Register a (manually triggered) metric
         *
         * @param name Unique topic of the metric
         * @param unit Unit of the provided value
         * @param description Description of the metric
         * @param dynamic Boolean indicating a dynamically registered metric
         */
        void registerMetric(std::string name, std::string unit, std::string description, bool dynamic = false);

        /**
         * Register a timed metric
         *
         * @param metric Shared pointer to the timed metric
         * @param dynamic Boolean indicating a dynamically registered metric
         */
        CNSTLN_API void registerTimedMetric(std::shared_ptr<TimedMetric> metric, bool dynamic = false);

        /**
         * Register a timed metric
         *
         * @param name Name of the metric
         * @param unit Unit of the metric as human readable string
         * @param description Description of the metric
         * @param interval Interval in which to send the metric
         * @param value_callback Callback to determine the current value of the metric
         * @param dynamic Boolean indicating a dynamically registered metric
         */
        template <typename C>
            requires std::invocable<C>
        void registerTimedMetric(std::string name,
                                 std::string unit,
                                 std::string description,
                                 std::chrono::steady_clock::duration interval,
                                 C value_callback,
                                 bool dynamic = false);

        /**
         * Unregister a previously registered metric from the manager
         *
         * @param name Name of the metric
         */
        CNSTLN_API void unregisterMetric(std::string_view name);

        /**
         * Unregisters all metrics registered in the manager
         *
         * Equivalent to calling `unregisterMetric` for every registered metric.
         *
         * @param dynamic Only clear dynamically registered metrics if enabled, otherwise clear all metrics
         */
        CNSTLN_API void unregisterAllMetrics();

        /**
         * Unregisters all dynamically registered metrics from the manager
         *
         * This removes all metrics that have been registered with the `dynamic` flag set. Can be used to clear metrics set
         * by user code e.g. in the initialization of the satellite.
         */
        CNSTLN_API void unregisterDynamicMetrics();

        /**
         * Check if a metric should be send given the subscription status
         */
        CNSTLN_API bool shouldStat(std::string_view name) const;

        /**
         * Manually trigger a metric
         *
         * @param name Name of the metric
         * @param value Value of the metric
         */
        template <typename T> void triggerMetric(std::string name, const T& value);

        /**
         * @brief Update topic subscriptions
         *
         * @param global Global Flag for global subscription to all topics
         * @param topic_subscriptions List of individual subscription topics
         */
        void updateSubscriptions(bool global, utils::string_hash_set topic_subscriptions = {});

        /**
         * @brief Obtain map of registered metrics along with their descriptions
         *
         * @return Map with metric descriptions
         */
        CNSTLN_API std::map<std::string, std::string> getMetricsDescriptions() const;

    private:
        /// @cond doxygen_suppress
        friend utils::ManagerLocator;
        CNSTLN_API MetricsManager();
        /// @endcond

        /**
         * Main loop listening and responding to incoming CHIRP messages
         *
         * The run loop responds to incoming CHIRP messages with REQUEST type by sending CHIRP messages with OFFER type for
         * all registered services. It also tracks incoming CHIRP messages with OFFER and DEPART type to form the list of
         * discovered services and calls the corresponding discovery callbacks.
         *
         * @param stop_token Token to stop loop via `std::jthread`
         */
        void run(const std::stop_token& stop_token);

        class TimedMetricEntry {
        public:
            TimedMetricEntry(std::shared_ptr<TimedMetric> metric)
                : metric_(std::move(metric)), timer_(metric_->interval()) {}

            TimedMetric* operator->() const noexcept { return metric_.get(); }
            std::shared_ptr<Metric> getMetric() { return metric_; }
            bool timeoutReached() const { return timer_.timeoutReached(); }
            void resetTimer() { timer_.reset(); }
            std::chrono::steady_clock::time_point nextTrigger() const { return timer_.startTime() + metric_->interval(); }

        private:
            std::shared_ptr<TimedMetric> metric_;
            utils::TimeoutTimer timer_;
        };

    private:
        log::Logger logger_;

        // List of topics with active subscribers
        bool global_subscription_ {};
        utils::string_hash_set subscribed_topics_;
        mutable std::mutex subscription_mutex_;

        // Contains all metrics, including timed ones
        utils::string_hash_map<std::pair<std::shared_ptr<Metric>, bool>> metrics_;
        mutable std::mutex metrics_mutex_;

        // Only timed metrics for background thread
        utils::string_hash_map<std::pair<TimedMetricEntry, bool>> timed_metrics_;
        std::mutex timed_metrics_mutex_;

        // Queue for manually triggered metrics
        std::queue<std::pair<std::string, config::Scalar>> triggered_queue_;
        std::mutex triggered_queue_mutex_;
        std::condition_variable cv_;

        std::jthread thread_;
    };
} // namespace constellation::metrics

// Include template members
#include "MetricsManager.ipp" // IWYU pragma: keep
