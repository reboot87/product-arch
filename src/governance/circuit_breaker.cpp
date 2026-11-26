#include "engine/circuit_breaker.h"

#include <utility>

namespace engine {

CircuitBreaker::CircuitBreaker(int failure_threshold,
                               int success_threshold,
                               std::chrono::milliseconds open_duration)
    : failure_threshold_(failure_threshold < 1 ? 1 : failure_threshold),
      success_threshold_(success_threshold < 1 ? 1 : success_threshold),
      open_duration_(open_duration),
      state_(CircuitState::Closed),
      consecutive_failures_(0),
      consecutive_successes_(0),
      total_successes_(0),
      total_failures_(0),
      rejected_calls_(0) {}

bool CircuitBreaker::allowRequest() {
    std::lock_guard<std::mutex> lock(mutex_);

    if (state_ == CircuitState::Closed) {
        return true;
    }

    if (state_ == CircuitState::Open) {
        if (opened_at_ + open_duration_ <= std::chrono::steady_clock::now()) {
            // Cooldown elapsed: allow a single probe through.
            state_ = CircuitState::HalfOpen;
            consecutive_successes_ = 0;
            return true;
        }
        ++rejected_calls_;
        return false;
    }

    // HalfOpen: one probe at a time, bounded by the success threshold.
    if (consecutive_successes_ < success_threshold_) {
        return true;
    }
    ++rejected_calls_;
    return false;
}

void CircuitBreaker::recordSuccess() {
    std::lock_guard<std::mutex> lock(mutex_);
    ++total_successes_;
    consecutive_failures_ = 0;

    if (state_ == CircuitState::HalfOpen) {
        ++consecutive_successes_;
        if (consecutive_successes_ >= success_threshold_) {
            state_ = CircuitState::Closed;
            consecutive_successes_ = 0;
        }
    }
}

void CircuitBreaker::recordFailure() {
    std::lock_guard<std::mutex> lock(mutex_);
    ++total_failures_;
    consecutive_successes_ = 0;

    if (state_ == CircuitState::HalfOpen) {
        state_ = CircuitState::Open;
        opened_at_ = std::chrono::steady_clock::now();
        return;
    }

    ++consecutive_failures_;
    if (consecutive_failures_ >= failure_threshold_) {
        state_ = CircuitState::Open;
        opened_at_ = std::chrono::steady_clock::now();
    }
}

CircuitState CircuitBreaker::state() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return state_;
}

std::string CircuitBreaker::stateName() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return stateName(state_);
}

std::string CircuitBreaker::stateName(CircuitState state) {
    switch (state) {
        case CircuitState::Closed: return "closed";
        case CircuitState::Open: return "open";
        case CircuitState::HalfOpen: return "half_open";
    }
    return "unknown";
}

uint64_t CircuitBreaker::totalSuccesses() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return total_successes_;
}

uint64_t CircuitBreaker::totalFailures() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return total_failures_;
}

uint64_t CircuitBreaker::rejectedCalls() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return rejected_calls_;
}

void CircuitBreaker::reset() {
    std::lock_guard<std::mutex> lock(mutex_);
    state_ = CircuitState::Closed;
    consecutive_failures_ = 0;
    consecutive_successes_ = 0;
}

}  // namespace engine