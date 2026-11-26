#include "engine/health_checker.h"

#include "engine/logger.h"

namespace engine {

HealthChecker::HealthChecker(std::chrono::milliseconds interval)
    : running_(false), healthy_(true), interval_(interval) {}

HealthChecker::~HealthChecker() {
    stop();
}

void HealthChecker::setProbe(Probe probe) {
    std::lock_guard<std::mutex> lock(probe_mutex_);
    probe_ = probe;
}

void HealthChecker::start() {
    if (running_.exchange(true)) {
        return;
    }
    healthy_ = true;
    check_thread_ = std::thread(&HealthChecker::checkLoop, this);
    Logger::info("health checker started");
}

void HealthChecker::stop() {
    if (!running_.exchange(false)) {
        if (check_thread_.joinable()) {
            check_thread_.join();
        }
        return;
    }
    if (check_thread_.joinable()) {
        check_thread_.join();
    }
    Logger::info("health checker stopped");
}

bool HealthChecker::isHealthy() const {
    return healthy_;
}

bool HealthChecker::isRunning() const {
    return running_;
}

std::chrono::milliseconds HealthChecker::interval() const {
    return interval_;
}

void HealthChecker::checkLoop() {
    while (running_) {
        bool ok = false;
        {
            std::lock_guard<std::mutex> lock(probe_mutex_);
            if (probe_) {
                ok = probe_();
            } else {
                ok = true;
            }
        }
        healthy_ = ok;

        // Sleep in small slices so stop() returns promptly.
        std::chrono::milliseconds waited(0);
        while (running_ && waited < interval_) {
            std::chrono::milliseconds slice =
                interval_ - waited > std::chrono::milliseconds(100)
                    ? std::chrono::milliseconds(100)
                    : interval_ - waited;
            std::this_thread::sleep_for(slice);
            waited += slice;
        }
    }
}

}  // namespace engine