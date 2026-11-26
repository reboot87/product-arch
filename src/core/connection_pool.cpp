#include "engine/connection_pool.h"

#include "engine/connection.h"
#include "engine/logger.h"

#include <utility>

namespace engine {

ConnectionPool::ConnectionPool(size_t max_connections)
    : max_connections_(max_connections < 1 ? 1 : max_connections),
      current_connections_(0),
      rejected_connections_(0) {}

ConnectionPool::~ConnectionPool() {
    std::lock_guard<std::mutex> lock(pool_mutex_);
    // Nothing to drain: connections are owned by their worker tasks.
}

std::shared_ptr<Connection> ConnectionPool::acquire(int socket_fd,
                                                    const std::string& client_ip,
                                                    std::chrono::milliseconds timeout) {
    std::unique_lock<std::mutex> lock(pool_mutex_);

    if (current_connections_ >= max_connections_) {
        if (!pool_condition_.wait_for(lock, timeout, [this]() {
                return current_connections_ < max_connections_;
            })) {
            ++rejected_connections_;
            return std::shared_ptr<Connection>();
        }
    }

    ++current_connections_;
    std::shared_ptr<Connection> connection = std::make_shared<Connection>(socket_fd, client_ip);
    return connection;
}

void ConnectionPool::release(std::shared_ptr<Connection> conn) {
    if (!conn) {
        return;
    }
    {
        std::lock_guard<std::mutex> lock(pool_mutex_);
        if (current_connections_ > 0) {
            --current_connections_;
        }
    }
    if (conn->isOpen()) {
        conn->close();
    }
    pool_condition_.notify_one();
}

size_t ConnectionPool::size() const {
    std::lock_guard<std::mutex> lock(pool_mutex_);
    return current_connections_;
}

size_t ConnectionPool::maxSize() const {
    std::lock_guard<std::mutex> lock(pool_mutex_);
    return max_connections_;
}

size_t ConnectionPool::available() const {
    std::lock_guard<std::mutex> lock(pool_mutex_);
    if (current_connections_ >= max_connections_) {
        return 0;
    }
    return max_connections_ - current_connections_;
}

uint64_t ConnectionPool::rejectedCount() const {
    std::lock_guard<std::mutex> lock(pool_mutex_);
    return rejected_connections_;
}

}  // namespace engine