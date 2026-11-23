/**
 * @file
 * @brief SCPI communication over a TCP socket
 *
 * @copyright Copyright (c) 2026 DESY and the Constellation authors.
 * This software is distributed under the terms of the EUPL-1.2 License, copied verbatim in the file "LICENSE.md".
 * SPDX-License-Identifier: EUPL-1.2
 */

#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include <asio/io_context.hpp>
#include <asio/ip/tcp.hpp>
#include <asio/streambuf.hpp>

/**
 * @brief SCPI connection to an instrument over a raw TCP socket
 */
class SCPILink {
public:
    SCPILink();

    /**
     * @brief Connect to instrument, closing a previous connection
     *
     * @param host Host name or IP address
     * @param port TCP port
     * @param timeout Timeout for connecting and for all socket operations
     */
    void connect(const std::string& host, std::uint16_t port, std::chrono::milliseconds timeout);

    /** Close the connection, discarding any buffered data */
    void disconnect();

    /** Send a command without response */
    void send(std::string_view command);

    /** Send a query and return its response without the terminator */
    std::string query(std::string_view command);

    /** Send a query and parse its response as number */
    template <typename T> T queryNumber(std::string_view command);

    /** Read and clear all entries of the error queue (`:SYSTem:ERRor? STRing`), empty if there were no errors */
    std::vector<std::string> queryErrors();

    /** Send a query and return the data of the definite-length block (`#<N><length><data>`) it responds with */
    std::vector<std::uint8_t> queryBlock(std::string_view command);

private:
    /**
     * @brief Run an asynchronous socket operation with timeout
     *
     * @param what Description of the operation for error messages
     * @param call Function starting the asynchronous operation with the given completion handler
     * @return Number of bytes transferred
     */
    template <typename F> std::size_t run(std::string_view what, F&& call);

    /** Read until the read buffer holds at least the given number of bytes */
    void fill_buffer(std::string_view command, std::size_t bytes);

    /** Take the given number of bytes from the front of the read buffer */
    std::string take_from_buffer(std::size_t bytes);

private:
    asio::io_context io_context_;
    asio::ip::tcp::socket socket_;
    asio::streambuf read_buffer_;
    std::chrono::milliseconds timeout_ {1000};
};
