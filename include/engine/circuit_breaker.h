#pragma once

#include <chrono>
#include <mutex>
#include <string>

namespace engine {

// Circuit breaker used to shield a failing dependency.
//
// State machine:
//   Closed    -> normal operation; failures are counted.
//   Open      -> calls are rejected immediately until the cooldown expires.
//   HalfOpen  -> a limited number of probe calls is allowed; a success closes
//                the breaker, a failure re-opens it.
enum class CircuitState { Closed, Open, HalfOpen };

class CircuitBreaker {
public:
    CircuitBreaker(int failure_threshold = 5,
                   int success_threshold = 2,
                   std::chrono::milliseconds open_duration = std::chrono::milliseconds(30000));

    // True when a call is currently allowed through.
    bool allowRequest();

    // Report a successful call.
    void recordSuccess();

    // Report a failed call.
    void recordFailure();

    CircuitState state() const;
    std::string stateName() const;
    // Static helper so callers can render a state without an instance.
    static std::string stateName(CircuitState state);

    // Counters, useful for metrics and for /ready diagnostics.
    uint64_t totalSuccesses() const;
    uint64_t totalFailures() const;
    uint64_t rejectedCalls() const;

    // Force the breaker back to the closed state.
    void reset();

private:
    int failure_threshold_;
    int success_threshold_;
    std::chrono::milliseconds open_duration_;

    mutable std::mutex mutex_;
    CircuitState state_;
    int consecutive_failures_;
    int consecutive_successes_;
    uint64_t total_successes_;
    uint64_t total_failures_;
    uint64_t rejected_calls_;
    std::chrono::steady_clock::time_point opened_at_;
};

}  // namespace engine
