/**
 * @file
 * @brief Metrics Manager
 *
 * @copyright Copyright (c) 2024 DESY and the Constellation authors.
 * This software is distributed under the terms of the EUPL-1.2 License, copied verbatim in the file "LICENSE.md".
 * SPDX-License-Identifier: EUPL-1.2
 */

#include "MetricsManager.hpp"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <stop_token>
#include <string>
#include <thread>
#include <utility>

#include "constellation/core/config/value_types.hpp"
#include "constellation/core/log/log.hpp"
#include "constellation/core/metrics/Metric.hpp"
#include "constellation/core/utils/ManagerLocator.hpp"

using namespace constellation::config;
using namespace constellation::log;
using namespace constellation::message;
using namespace constellation::metrics;
using namespace constellation::utils;
using namespace std::chrono_literals;

MetricsManager::MetricsManager() : logger_("MNTR"), thread_(std::bind_front(&MetricsManager::run, this)) {};

MetricsManager::~MetricsManager() noexcept {
    thread_.request_stop();
    cv_.notify_one();

    if(thread_.joinable()) {
        thread_.join();
    }
}

bool MetricsManager::shouldStat(std::string_view name) const {
    const std::scoped_lock subscription_lock {subscription_mutex_};
    return global_subscription_ || subscribed_topics_.contains(name);
}

void MetricsManager::updateSubscriptions(bool global, string_hash_set topic_subscriptions) {
    const std::scoped_lock subscription_lock {subscription_mutex_};
    global_subscription_ = global;
    subscribed_topics_ = std::move(topic_subscriptions);
}

void MetricsManager::registerMetric(std::shared_ptr<Metric> metric, bool dynamic) {
    const auto name = std::string(metric->name());

    std::unique_lock metrics_lock {metrics_mutex_};
    const auto [it, inserted] = metrics_.insert_or_assign(name, std::make_pair(std::move(metric), dynamic));
    metrics_lock.unlock();
    ManagerLocator::getSinkManager().sendMetricNotification();

    if(!inserted) {
        // Erase from timed metrics map in case previously registered as timed metric
        std::unique_lock timed_metrics_lock {timed_metrics_mutex_};
        timed_metrics_.erase(name);
        timed_metrics_lock.unlock();
        LOG(logger_, DEBUG) << "Replaced already registered metric " << name;
    }

    LOG(logger_, DEBUG) << "Successfully registered metric " << name;
}

void MetricsManager::registerTimedMetric(std::shared_ptr<TimedMetric> metric, bool dynamic) {
    const auto name = std::string(metric->name());

    // Add to metrics map
    std::unique_lock metrics_lock {metrics_mutex_};
    const auto [it, inserted] = metrics_.insert_or_assign(name, std::make_pair(metric, dynamic));
    metrics_lock.unlock();
    ManagerLocator::getSinkManager().sendMetricNotification();

    if(!inserted) {
        LOG(logger_, DEBUG) << "Replaced already registered metric " << name;
    }

    // Now also add to timed metrics map
    std::unique_lock timed_metrics_lock {timed_metrics_mutex_};
    timed_metrics_.insert_or_assign(name, std::make_pair(TimedMetricEntry(std::move(metric)), dynamic));
    timed_metrics_lock.unlock();

    LOG(logger_, DEBUG) << "Successfully registered timed metric " << name;

    // Trigger loop to send timed metric immediately
    cv_.notify_one();
}

void MetricsManager::unregisterMetric(std::string_view name) {
    std::unique_lock metrics_lock {metrics_mutex_};
    const auto it = metrics_.find(name);
    if(it != metrics_.cend()) {
        metrics_.erase(it);
    }
    metrics_lock.unlock();
    ManagerLocator::getSinkManager().sendMetricNotification();

    std::unique_lock timed_metrics_lock {timed_metrics_mutex_};
    const auto it_timed = timed_metrics_.find(name);
    if(it_timed != timed_metrics_.cend()) {
        timed_metrics_.erase(it_timed);
    }
    timed_metrics_lock.unlock();
}

void MetricsManager::unregisterAllMetrics() {
    std::unique_lock metrics_lock {metrics_mutex_};
    metrics_.clear();
    metrics_lock.unlock();
    ManagerLocator::getSinkManager().sendMetricNotification();

    std::unique_lock timed_metrics_lock {timed_metrics_mutex_};
    timed_metrics_.clear();
    timed_metrics_lock.unlock();
}

void MetricsManager::unregisterDynamicMetrics() {
    std::unique_lock metrics_lock {metrics_mutex_};
    std::erase_if(metrics_, [](const auto& item) { return item.second.second; });
    metrics_lock.unlock();
    ManagerLocator::getSinkManager().sendMetricNotification();

    std::unique_lock timed_metrics_lock {timed_metrics_mutex_};
    std::erase_if(timed_metrics_, [](const auto& item) { return item.second.second; });
    timed_metrics_lock.unlock();
}

std::map<std::string, std::string> MetricsManager::getMetricsDescriptions() const {
    std::map<std::string, std::string> metrics_descriptions {};
    const std::scoped_lock metrics_lock {metrics_mutex_};
    std::ranges::for_each(metrics_,
                          [&](const auto& p) { metrics_descriptions.emplace(p.first, p.second.first->description()); });
    return metrics_descriptions;
}

void MetricsManager::run(const std::stop_token& stop_token) {
    LOG(logger_, TRACE) << "Started metric dispatch thread";

    // Notify condition variable when stop is requested
    const std::stop_callback stop_callback {stop_token, [&]() { cv_.notify_one(); }};

    auto wakeup = std::chrono::steady_clock::now() + 1s;

    while(!stop_token.stop_requested()) {
        std::unique_lock triggered_queue_lock {triggered_queue_mutex_};
        // Wait until condition variable is notified or timeout is reached
        cv_.wait_until(triggered_queue_lock, wakeup);

        // Send any triggered metrics in the queue
        while(!triggered_queue_.empty()) {
            auto [name, value] = std::move(triggered_queue_.front());
            triggered_queue_.pop();
            LOG(logger_, TRACE) << "Looking for queued metric " << name;
            const std::scoped_lock metrics_lock {metrics_mutex_};
            const auto metric_it = metrics_.find(name);
            if(metric_it != metrics_.cend()) {
                LOG(logger_, TRACE) << "Sending metric " << name << ": " << value.to_string() << " ["
                                    << metric_it->second.first->unit() << "]";
                ManagerLocator::getSinkManager().sendCMDPMetric({metric_it->second.first, std::move(value)});
            } else {
                LOG(logger_, WARNING) << "Metric " << name << " is not registered";
            }
        }
        triggered_queue_lock.unlock();

        // Set next wakeup to 1s from now
        const auto now = std::chrono::steady_clock::now();
        wakeup = now + 1s;

        // Check timed metrics
        const std::scoped_lock timed_metrics_lock {timed_metrics_mutex_};
        for(auto& [name, timed_metric] : timed_metrics_) {
            // If last time sent larger than interval and allowed and there is a subscription -> send metric
            if(timed_metric.first.timeoutReached() && shouldStat(name)) {
                auto value = timed_metric.first->currentValue();
                if(value.has_value()) {
                    LOG(logger_, TRACE) << "Sending metric " << timed_metric.first->name() << ": "
                                        << value.value().to_string() << " [" << timed_metric.first->unit() << "]";
                    ManagerLocator::getSinkManager().sendCMDPMetric(
                        {timed_metric.first.getMetric(), std::move(value.value())});
                    timed_metric.first.resetTimer();
                } else {
                    LOG(logger_, TRACE) << "Not sending metric " << timed_metric.first->name() << ": no value";
                }
            }
            // Update time point until we have to wait (if not in the past)
            const auto next_trigger = timed_metric.first.nextTrigger();
            if(next_trigger - now > std::chrono::steady_clock::duration::zero()) {
                wakeup = std::min(wakeup, next_trigger);
            }
        }
    }
}
