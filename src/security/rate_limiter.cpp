#include "engine/rate_limiter.h"

#include "engine/logger.h"

namespace engine {

RateLimiter::RateLimiter(int max_requests_per_second, int burst_size)
    : max_requests_per_second_(max_requests_per_second < 1 ? 1 : max_requests_per_second),
      burst_size_(burst_size < 1 ? 1 : burst_size),
      last_sweep_(std::chrono::steady_clock::now()),
      rejected_(0) {
    // The bucket map is filled lazily on the first request per client.
}

RateLimiter::~RateLimiter() {}

bool RateLimiter::allowRequest(const std::string& client_ip) {
    std::lock_guard<std::mutex> lock(limiter_mutex_);

    std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now();

    // Opportunistic cleanup keeps the map bounded without a background thread.
    if ((clients_.size() > 1024) && now - last_sweep_ > std::chrono::seconds(30)) {
        for (std::map<std::string, Bucket>::iterator it = clients_.begin(); it != clients_.end();) {
            if (now - it->second.last_request > std::chrono::seconds(120)) {
                it = clients_.erase(it);
            } else {
                ++it;
            }
        }
        last_sweep_ = now;
    }

    Bucket& bucket = clients_[client_ip];
    if (bucket.last_request.time_since_epoch().count() == 0) {
        bucket.tokens = static_cast<double>(burst_size_);
        bucket.last_request = now;
    }

    // Refill based on elapsed time (continuous, not per-second buckets).
    std::chrono::duration<double> elapsed =
        now - bucket.last_request;
    double refill = elapsed.count() * static_cast<double>(max_requests_per_second_);
    bucket.tokens += refill;
    if (bucket.tokens > static_cast<double>(burst_size_)) {
        bucket.tokens = static_cast<double>(burst_size_);
    }
    bucket.last_request = now;

    if (bucket.tokens < 1.0) {
        ++rejected_;
        return false;
    }

    bucket.tokens -= 1.0;
    return true;
}

size_t RateLimiter::trackedClients() const {
    std::lock_guard<std::mutex> lock(limiter_mutex_);
    return clients_.size();
}

uint64_t RateLimiter::rejectedCount() const {
    std::lock_guard<std::mutex> lock(limiter_mutex_);
    return rejected_;
}

}  // namespace engine