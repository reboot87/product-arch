#pragma once

// Prometheus-compatible metrics collector.
//
// All counters are exposed in the Prometheus text exposition format so the
// endpoint can be scraped directly by Prometheus without an exporter agent.

#include <atomic>
#include <map>
#include <mutex>
#include <string>

namespace engine {

class Metrics {
public:
    Metrics();
    ~Metrics();

    // Record a finished HTTP request. `route` is a normalised path template
    // (for example "/api/items/:id") to keep label cardinality bounded.
    void recordRequest(const std::string& method,
                       const std::string& route,
                       int status_code,
                       double duration_ms);

    // Compatibility overload used by older call sites.
    void recordRequest(const std::string& method, int status_code);

    // Generic counter increment (used for rejects, errors, ...).
    void incrementCounter(const std::string& name, double delta = 1.0);

    // Generic gauge assignment.
    void setGauge(const std::string& name, double value);

    // Well-known gauges maintained by the server.
    void setActiveConnections(double value);
    void setQueueDepth(double value);
    void setCircuitState(const std::string& state);

    // Prometheus text exposition of every metric.
    std::string getMetrics() const;

    uint64_t totalRequests() const;
    uint64_t errorCount() const;

private:
    mutable std::mutex metrics_mutex_;

    // label-set -> value
    std::map<std::string, double> request_counts_;       // method|route|status
    std::map<std::string, double> latency_sum_;          // method|route
    std::map<std::string, double> latency_count_;        // method|route
    std::map<std::string, double> latency_max_;          // method|route
    std::map<std::string, double> counters_;             // name
    std::map<std::string, double> gauges_;               // name

    std::atomic<uint64_t> total_requests_;
    std::atomic<uint64_t> error_count_;
};

}  // namespace engine
