#pragma once

// Connection accounting / admission control.
//
// The pool does not recycle sockets (an inbound TCP connection is bound to a
// peer and cannot be reused), but it does enforce the maximum number of
// concurrent connections and provides backpressure: callers wait for a free
// slot with a timeout instead of creating unbounded state.

#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <memory>
#include <mutex>

#include "engine/compat.h"

namespace engine {

class Connection;

class ConnectionPool {
public:
    explicit ConnectionPool(size_t max_connections = 10000);
    ~ConnectionPool();

    ConnectionPool(const ConnectionPool&) = delete;
    ConnectionPool& operator=(const ConnectionPool&) = delete;

    // Acquire a slot for a newly accepted socket. Waits up to `timeout` for a
    // free slot. Returns nullptr when the limit is reached or the wait timed
    // out, in which case the caller must reject the connection.
    std::shared_ptr<Connection> acquire(int socket_fd,
                                        const std::string& client_ip,
                                        std::chrono::milliseconds timeout);

    // Release a slot. The connection is closed when it is still open.
    void release(std::shared_ptr<Connection> conn);

    size_t size() const;        // live connections
    size_t maxSize() const;     // configured maximum
    size_t available() const;   // remaining slots
    uint64_t rejectedCount() const;

private:
    mutable std::mutex pool_mutex_;
    std::condition_variable pool_condition_;
    size_t max_connections_;
    size_t current_connections_;
    uint64_t rejected_connections_;
};

}  // namespace engine
