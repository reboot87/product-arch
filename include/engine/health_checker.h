#pragma once

// Periodic health probing.
//
// The checker owns no reference to the server: it calls an optional probe
// callback supplied by the owner. This removes the circular dependency that
// previously made Server::isHealthy() recurse into HealthChecker::isHealthy()
// and terminate the stack.

#include <atomic>
#include <chrono>
#include <functional>
#include <mutex>
#include <thread>

namespace engine {

class HealthChecker {
public:
    using Probe = std::function<bool()>;

    explicit HealthChecker(std::chrono::milliseconds interval = std::chrono::milliseconds(5000));
    ~HealthChecker();

    HealthChecker(const HealthChecker&) = delete;
    HealthChecker& operator=(const HealthChecker&) = delete;

    // Install the probe used by the background loop. Must be called before
    // start().
    void setProbe(Probe probe);

    void start();
    void stop();

    bool isHealthy() const;
    bool isRunning() const;
    std::chrono::milliseconds interval() const;

private:
    void checkLoop();

    mutable std::mutex probe_mutex_;
    Probe probe_;
    std::atomic<bool> running_;
    std::atomic<bool> healthy_;
    std::chrono::milliseconds interval_;
    std::thread check_thread_;
};

}  // namespace engine
