#include "engine/metrics.h"

#include <sstream>

namespace engine {

namespace {
std::string formatNumber(double value) {
    std::ostringstream ss;
    ss.precision(6);
    ss << value;
    return ss.str();
}
}  // namespace

Metrics::Metrics()
    : total_requests_(0), error_count_(0) {}

Metrics::~Metrics() {}

void Metrics::recordRequest(const std::string& method,
                            const std::string& route,
                            int status_code,
                            double duration_ms) {
    std::lock_guard<std::mutex> lock(metrics_mutex_);

    std::ostringstream key;
    key << method << '|' << route << '|' << status_code;
    request_counts_[key.str()] += 1.0;

    std::ostringstream latency_key;
    latency_key << method << '|' << route;
    std::string lk = latency_key.str();

    latency_sum_[lk] += duration_ms;
    latency_count_[lk] += 1.0;
    if (duration_ms > latency_max_[lk]) {
        latency_max_[lk] = duration_ms;
    }

    ++total_requests_;
    if (status_code >= 500) {
        ++error_count_;
    }
}

void Metrics::recordRequest(const std::string& method, int status_code) {
    recordRequest(method, "-", status_code, 0.0);
}

void Metrics::incrementCounter(const std::string& name, double delta) {
    std::lock_guard<std::mutex> lock(metrics_mutex_);
    counters_[name] += delta;
}

void Metrics::setGauge(const std::string& name, double value) {
    std::lock_guard<std::mutex> lock(metrics_mutex_);
    gauges_[name] = value;
}

void Metrics::setActiveConnections(double value) {
    setGauge("engine_active_connections", value);
}

void Metrics::setQueueDepth(double value) {
    setGauge("engine_thread_pool_queue_depth", value);
}

void Metrics::setCircuitState(const std::string& state) {
    // Exposed as a labelled gauge value so Prometheus can graph state changes.
    double value = 0.0;
    if (state == "half_open") {
        value = 1.0;
    } else if (state == "open") {
        value = 2.0;
    }
    setGauge("engine_circuit_breaker_state", value);
}

std::string Metrics::getMetrics() const {
    std::lock_guard<std::mutex> lock(metrics_mutex_);

    std::ostringstream out;
    out << "# HELP engine_http_requests_total Total HTTP requests handled.\n";
    out << "# TYPE engine_http_requests_total counter\n";
    for (std::map<std::string, double>::const_iterator it = request_counts_.begin();
         it != request_counts_.end(); ++it) {
        const std::string& key = it->first;
        size_t first = key.find('|');
        size_t second = key.find('|', first + 1);
        std::string method = key.substr(0, first);
        std::string route = key.substr(first + 1, second - first - 1);
        std::string status = key.substr(second + 1);
        out << "engine_http_requests_total{method=\"" << method
            << "\",route=\"" << route << "\",status=\"" << status << "\"} "
            << formatNumber(it->second) << "\n";
    }

    out << "# HELP engine_http_request_duration_ms HTTP request latency in milliseconds.\n";
    out << "# TYPE engine_http_request_duration_ms summary\n";
    for (std::map<std::string, double>::const_iterator it = latency_count_.begin();
         it != latency_count_.end(); ++it) {
        const std::string& key = it->first;
        size_t split = key.find('|');
        std::string method = key.substr(0, split);
        std::string route = key.substr(split + 1);
        double count = it->second;
        double sum = 0.0;
        double max_value = 0.0;
        std::map<std::string, double>::const_iterator sum_it = latency_sum_.find(key);
        if (sum_it != latency_sum_.end()) {
            sum = sum_it->second;
        }
        std::map<std::string, double>::const_iterator max_it = latency_max_.find(key);
        if (max_it != latency_max_.end()) {
            max_value = max_it->second;
        }
        double average = count > 0.0 ? sum / count : 0.0;
        out << "engine_http_request_duration_ms_sum{method=\"" << method
            << "\",route=\"" << route << "\"} " << formatNumber(sum) << "\n";
        out << "engine_http_request_duration_ms_count{method=\"" << method
            << "\",route=\"" << route << "\"} " << formatNumber(count) << "\n";
        out << "engine_http_request_duration_ms_avg{method=\"" << method
            << "\",route=\"" << route << "\"} " << formatNumber(average) << "\n";
        out << "engine_http_request_duration_ms_max{method=\"" << method
            << "\",route=\"" << route << "\"} " << formatNumber(max_value) << "\n";
    }

    out << "# HELP engine_counters Generic engine counters.\n";
    out << "# TYPE engine_counters counter\n";
    for (std::map<std::string, double>::const_iterator it = counters_.begin();
         it != counters_.end(); ++it) {
        out << "engine_counters{name=\"" << it->first << "\"} "
            << formatNumber(it->second) << "\n";
    }

    out << "# HELP engine_gauges Generic engine gauges.\n";
    out << "# TYPE engine_gauges gauge\n";
    for (std::map<std::string, double>::const_iterator it = gauges_.begin();
         it != gauges_.end(); ++it) {
        out << "engine_gauges{name=\"" << it->first << "\"} "
            << formatNumber(it->second) << "\n";
    }

    out << "# HELP engine_requests_total Total requests since start.\n";
    out << "# TYPE engine_requests_total counter\n";
    out << "engine_requests_total " << total_requests_.load() << "\n";

    out << "# HELP engine_errors_total Requests that returned 5xx.\n";
    out << "# TYPE engine_errors_total counter\n";
    out << "engine_errors_total " << error_count_.load() << "\n";

    return out.str();
}

uint64_t Metrics::totalRequests() const {
    return total_requests_;
}

uint64_t Metrics::errorCount() const {
    return error_count_;
}

}  // namespace engine