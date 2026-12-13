/**
 * @file
 * @brief Implementation of SCPI communication over a TCP socket
 *
 * @copyright Copyright (c) 2026 DESY and the Constellation authors.
 * This software is distributed under the terms of the EUPL-1.2 License, copied verbatim in the file "LICENSE.md".
 * SPDX-License-Identifier: EUPL-1.2
 */

#include "SCPILink.hpp"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include <asio/buffer.hpp>
#include <asio/buffers_iterator.hpp>
#include <asio/connect.hpp>
#include <asio/error_code.hpp>
#include <asio/ip/resolver_base.hpp>
#include <asio/read_until.hpp>
#include <asio/write.hpp>

#include "constellation/core/log/log.hpp"
#include "constellation/core/utils/string.hpp"
#include "constellation/satellite/exceptions.hpp"

using namespace constellation::satellite;
using namespace constellation::utils;

SCPILink::SCPILink() : socket_(io_context_) {}

template <typename F> std::size_t SCPILink::run(std::string_view what, F&& call) {
    std::optional<asio::error_code> error {};
    std::size_t transferred {};
    std::forward<F>(call)([&](const asio::error_code& ec, std::size_t bytes) {
        error = ec;
        transferred = bytes;
    });

    // Run until the operation completed or the timeout expired
    io_context_.restart();
    io_context_.run_for(timeout_);

    if(!error.has_value()) {
        // Cancel the operation
        socket_.cancel();
        io_context_.restart();
        io_context_.run();
        disconnect();
        throw CommunicationError("Timeout while trying to " + std::string(what));
    }
    if(error.value()) {
        disconnect();
        throw CommunicationError("Failed to " + std::string(what) + ": " + error->message());
    }
    return transferred;
}

void SCPILink::connect(const std::string& host, std::uint16_t port, std::chrono::milliseconds timeout) {
    disconnect();
    timeout_ = timeout;

    asio::ip::tcp::resolver resolver {io_context_};
    asio::error_code resolve_error {};
    const auto endpoints =
        resolver.resolve(host, std::to_string(port), asio::ip::resolver_base::numeric_service, resolve_error);
    if(resolve_error) {
        throw CommunicationError("Failed to resolve " + quote(host) + ": " + resolve_error.message());
    }

    LOG(INFO) << "Connecting to " << host << ":" << port;
    run("connect to " + host + ":" + std::to_string(port), [&](auto handler) {
        asio::async_connect(
            socket_, endpoints, [handler](const asio::error_code& ec, const auto& /*endpoint*/) { handler(ec, 0); });
    });

    socket_.set_option(asio::ip::tcp::no_delay(true));
}

void SCPILink::disconnect() {
    read_buffer_.consume(read_buffer_.size());
    asio::error_code error {};
    socket_.close(error); // NOLINT(bugprone-unused-return-value)
}

void SCPILink::send(std::string_view command) {
    if(!socket_.is_open()) {
        throw CommunicationError("Cannot send " + quote(command) + ": not connected");
    }
    LOG(TRACE) << "Sending " << command;

    // Append newline termination if not present
    std::string message {command};
    if(!message.ends_with('\n')) {
        message += '\n';
    }
    run("send " + quote(command),
        [&](auto handler) { asio::async_write(socket_, asio::buffer(message), std::move(handler)); });
}

std::string SCPILink::query(std::string_view command) {
    send(command);

    const auto length = run("receive response to " + quote(command),
                            [&](auto handler) { asio::async_read_until(socket_, read_buffer_, '\n', std::move(handler)); });
    auto response = take_from_buffer(length);

    while(!response.empty() && (response.back() == '\n' || response.back() == '\r')) {
        response.pop_back();
    }
    return response;
}

template <typename T> T SCPILink::queryNumber(std::string_view command) {
    const auto response = query(command);
    std::string_view value {response};
    if(value.starts_with('+')) {
        value.remove_prefix(1);
    }
    T result {};
    const auto [ptr, ec] = std::from_chars(value.data(), value.data() + value.size(), result);
    if(ec != std::errc() || ptr != value.data() + value.size()) {
        throw CommunicationError("Invalid response " + quote(response) + " to query " + quote(command));
    }
    return result;
}

template int SCPILink::queryNumber<int>(std::string_view command);
template std::size_t SCPILink::queryNumber<std::size_t>(std::string_view command);

std::vector<std::string> SCPILink::queryErrors() {
    // Bound the loop in case the instrument keeps reporting errors
    constexpr std::size_t MAX_ERRORS = 64;

    std::vector<std::string> errors {};
    for(std::size_t i = 0; i < MAX_ERRORS; ++i) {
        // Response: <code>,"<message>", code 0 when the queue is empty
        const auto response = query(":SYSTem:ERRor? STRing");
        std::string_view value {response};
        if(value.starts_with('+')) {
            value.remove_prefix(1);
        }
        int code {};
        const auto [ptr, ec] = std::from_chars(value.data(), value.data() + value.size(), code);
        if(ec != std::errc()) {
            throw CommunicationError("Invalid response " + quote(response) + " to query " + ":SYSTem:ERRor?"_quote);
        }
        if(code == 0) {
            break;
        }
        errors.emplace_back(response);
    }
    return errors;
}

std::vector<std::uint8_t> SCPILink::queryBlock(std::string_view command) {
    send(command);

    const auto invalid = [&](std::string_view reason) {
        disconnect();
        return CommunicationError(std::string(reason) + " in response to " + quote(command));
    };

    // Definite-length block: #<N><length with N digits><data><NL>
    fill_buffer(command, 2);
    const auto header = take_from_buffer(2);
    if(header[0] != '#' || header[1] < '1' || header[1] > '9') {
        throw invalid("Invalid block header " + quote(header));
    }
    const auto digits = static_cast<std::size_t>(header[1] - '0');

    fill_buffer(command, digits);
    const auto length_str = take_from_buffer(digits);
    std::size_t length {};
    const auto [ptr, ec] = std::from_chars(length_str.data(), length_str.data() + length_str.size(), length);
    if(ec != std::errc() || ptr != length_str.data() + length_str.size()) {
        throw invalid("Invalid block length " + quote(length_str));
    }

    fill_buffer(command, length + 1);
    const auto begin = asio::buffers_begin(read_buffer_.data());
    std::vector<std::uint8_t> data {begin, begin + static_cast<std::ptrdiff_t>(length)};
    read_buffer_.consume(length);

    if(take_from_buffer(1) != "\n") {
        throw invalid("Missing terminator after block");
    }
    return data;
}

void SCPILink::fill_buffer(std::string_view command, std::size_t bytes) {
    // Upper limit for a single read into the buffer
    constexpr std::size_t READ_CHUNK_SIZE {1024UL * 1024UL};

    // Each read completes as soon as any data arrived, so the timeout applies to periods without data rather than to the
    // transfer of a whole chunk. Instruments can send large responses slowly, e.g. when interpolating during the transfer.
    while(read_buffer_.size() < bytes) {
        const auto buffer = read_buffer_.prepare(std::min(bytes - read_buffer_.size(), READ_CHUNK_SIZE));
        const auto received = run("receive response to " + quote(command),
                                  [&](auto handler) { socket_.async_read_some(buffer, std::move(handler)); });
        read_buffer_.commit(received);
    }
}

std::string SCPILink::take_from_buffer(std::size_t bytes) {
    const auto begin = asio::buffers_begin(read_buffer_.data());
    std::string result {begin, begin + static_cast<std::ptrdiff_t>(bytes)};
    read_buffer_.consume(bytes);
    return result;
}
