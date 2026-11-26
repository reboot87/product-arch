#pragma once

// Per-client token bucket rate limiter.
//
// The bucket refills continuously at `max_requests_per_second` up to
// `burst_size`. Compared with a fixed one-second window this avoids the
// boundary burst problem (2x the limit across a window edge) and is cheap
// enough to run on every request.

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <map>
#include <mutex>
#include <string>

namespace engine {

class RateLimiter {
public:
    RateLimiter(int max_requests_per_second, int burst_size);
    ~RateLimiter();

    RateLimiter(const RateLimiter&) = delete;
    RateLimiter& operator=(const RateLimiter&) = delete;

    // True when the client may proceed.
    bool allowRequest(const std::string& client_ip);

    size_t trackedClients() const;
    uint64_t rejectedCount() const;

private:
    struct Bucket {
        double tokens;
        std::chrono::steady_clock::time_point last_request;
    };

    int max_requests_per_second_;
    int burst_size_;

    mutable std::mutex limiter_mutex_;
    std::map<std::string, Bucket> clients_;
    std::chrono::steady_clock::time_point last_sweep_;
    uint64_t rejected_;
};

}  // namespace engine