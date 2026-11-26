#pragma once

// A single client connection.
//
// The connection owns its socket descriptor and applies the configured
// read/write timeout to the underlying socket so a stalled peer can never
// pin a worker thread forever.

#include <chrono>
#include <string>

#include "engine/compat.h"

namespace engine {

class Connection {
public:
    Connection(int socket_fd, const std::string& client_ip);
    ~Connection();

    Connection(const Connection&) = delete;
    Connection& operator=(const Connection&) = delete;

    // Read up to `size` bytes. Returns >0 on success, 0 on peer close and
    // -1 on error (use lastSocketError() to inspect the reason).
    ssize_t read(char* buffer, size_t size);

    // Write up to `size` bytes. Returns the number of bytes written or -1.
    ssize_t write(const char* buffer, size_t size);

    // Write the whole buffer, retrying on partial writes.
    bool writeAll(const std::string& data);

    // Close the socket (idempotent).
    void close();

    // Interrupt a blocked read/write without closing the descriptor.
    void shutdown();

    bool isOpen() const;
    int socketFd() const { return socket_fd_; }
    std::string getClientIp() const { return client_ip_; }
    std::chrono::milliseconds getDuration() const;

    // Store the timeout and apply it to the socket (SO_RCVTIMEO/SO_SNDTIMEO).
    void setTimeout(std::chrono::milliseconds timeout);
    std::chrono::milliseconds getTimeout() const { return timeout_; }

    // Disable Nagle's algorithm (lower latency for small request/response).
    void setNoDelay(bool enabled);

private:
    int socket_fd_;
    std::string client_ip_;
    std::chrono::steady_clock::time_point connect_time_;
    std::chrono::milliseconds timeout_;
};

}  // namespace engine
