#pragma once

// Main HTTP server.
//
// Architecture (fixed, enterprise-grade):
//
//   accept() on a single socket  ->  bounded thread pool  ->  worker handles
//   the connection and closes it.
//
// Design decisions that make this safe for production:
//
//   * No detached threads. A single acceptor thread and N pool workers, all
//     joined deterministically in stop().
//   * Backpressure everywhere. The connection pool caps concurrent
//     connections; the thread pool caps queued work. When either limit is hit
//     the connection is rejected (503) instead of consuming unbounded memory.
//   * Timeouts are enforced. Accepted sockets get SO_RCVTIMEO / SO_SNDTIMEO so
//     a stalled peer cannot pin a worker forever.
//   * Graceful shutdown. stop() stops accepting first, drains in-flight work
//     with a deadline, then joins.
//   * Health is decoupled from liveness. /health answers as soon as the process
//     is up; /ready only reports true once the engine can serve traffic.

#include <atomic>
#include <chrono>
#include <cstddef>
#include <deque>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <thread>
#include <vector>

#include "engine/circuit_breaker.h"
#include "engine/types.h"

namespace engine {

struct RequestTrace {
    std::string requestId;
    std::string clientIp;
    std::string method;
    std::string path;
    std::string requestBody;
    std::string responseBody;
    int status;
    double durationMs;
    std::string timestamp;
};

class TraceBuffer {
public:
    explicit TraceBuffer(size_t max_size = 100) : max_size_(max_size) {}

    void push(const RequestTrace& trace) {
        std::unique_lock<std::shared_mutex> lock(mutex_);
        if (traces_.size() >= max_size_) {
            traces_.pop_front();
        }
        traces_.push_back(trace);
    }

    std::vector<RequestTrace> snapshot() const {
        std::shared_lock<std::shared_mutex> lock(mutex_);
        return std::vector<RequestTrace>(traces_.begin(), traces_.end());
    }

private:
    size_t max_size_;
    std::deque<RequestTrace> traces_;
    mutable std::shared_mutex mutex_;
};

class ThreadPool;

class ConnectionPool;
class ScriptManager;
class ServiceRegistry;
class Metrics;
class HealthChecker;
class Authenticator;
class RateLimiter;
struct Config;

class Server {
public:
    Server(const std::string& host,
           int port,
           int max_connections = 10000,
           int thread_pool_size = 8);
    ~Server();

    Server(const Server&) = delete;
    Server& operator=(const Server&) = delete;

    // Apply an already-parsed configuration.
    void setConfig(const Config& config);

    // Bind and start serving. Returns false when the socket cannot be bound.
    bool start();

    // Stop accepting new work, drain, then join every thread.
    void stop();

    // Block until stop() has been called (or the acceptor thread exits).
    void wait();

    // True while the server is accepting and serving traffic.
    bool isRunning() const;
    bool isHealthy() const;

    // Liveness/readiness semantics for /health and /ready.
    bool ready() const;

    std::string getMetrics() const;

    // Snapshot of runtime state, useful for diagnostics and tests.
    std::string stats() const;

    // New: Real-time observability endpoints.
    std::string getTraceJson() const;
    std::string getVarsJson() const;
    std::string getDashboardHtml() const;

    int port() const { return port_; }

    const std::string& host() const { return host_; }

private:
    void acceptLoop();
    void handleConnection(std::shared_ptr<class Connection> connection);
    void loadScriptsFromDirectory();
    HttpResponse dispatch(const HttpRequest& request, double* duration_ms);
    HttpResponse route(const HttpRequest& request);
    HttpResponse errorResponse(int status, const std::string& message);

    bool authenticate(const HttpRequest& request, HttpResponse* response);

    std::string host_;
    int port_;
    int max_connections_;
    int thread_pool_size_;
    std::atomic<bool> running_;
    std::atomic<bool> ready_;
    std::atomic<bool> draining_;
    int server_fd_;

    std::unique_ptr<ThreadPool> thread_pool_;
    std::unique_ptr<ConnectionPool> connection_pool_;
    std::unique_ptr<ScriptManager> script_manager_;
    std::unique_ptr<ServiceRegistry> service_registry_;
    std::unique_ptr<Metrics> metrics_;
    std::unique_ptr<HealthChecker> health_checker_;
    std::unique_ptr<Authenticator> authenticator_;
    std::unique_ptr<RateLimiter> rate_limiter_;
    std::unique_ptr<CircuitBreaker> circuit_breaker_;

    std::string script_directory_;
    bool auth_required_ = false;

    std::thread acceptor_;
    std::atomic<long long> accepted_;
    std::atomic<long long> rejected_;
    std::atomic<long long> served_;
    std::atomic<long long> served_connections_;
    std::atomic<long long> write_failures_;

    // Live concurrency gauges surfaced on /debug/vars and the dashboard.
    std::atomic<long long> in_flight_;
    std::atomic<long long> peak_in_flight_;

    std::unique_ptr<TraceBuffer> trace_buffer_;
    std::chrono::steady_clock::time_point start_time_;
};

}  // namespace engine
