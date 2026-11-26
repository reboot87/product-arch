#include "engine/thread_pool.h"

#include "engine/logger.h"

namespace engine {

ThreadPool::ThreadPool(size_t num_threads, size_t max_queue_size)
    : stop_requested_(false),
      drain_pending_(false),
      max_queue_size_(max_queue_size),
      active_tasks_(0),
      rejected_tasks_(0) {
    if (num_threads == 0) {
        num_threads = 1;
    }
    workers_.reserve(num_threads);
    for (size_t i = 0; i < num_threads; ++i) {
        workers_.push_back(std::thread(&ThreadPool::workerThread, this));
    }
}

ThreadPool::~ThreadPool() {
    shutdown(true);
}

bool ThreadPool::enqueue(Task task) {
    {
        std::lock_guard<std::mutex> lock(queue_mutex_);
        if (stop_requested_) {
            ++rejected_tasks_;
            return false;
        }
        if (max_queue_size_ > 0 && tasks_.size() >= max_queue_size_) {
            // Backpressure: refuse the work instead of growing without bound.
            ++rejected_tasks_;
            return false;
        }
        tasks_.push(std::move(task));
    }
    condition_.notify_one();
    return true;
}

void ThreadPool::waitForCompletion() {
    std::unique_lock<std::mutex> lock(queue_mutex_);
    completion_cv_.wait(lock, [this]() {
        return tasks_.empty() && active_tasks_ == 0;
    });
    // Release the mutex before returning so the next caller is not blocked by
    // the previous holder.
}

void ThreadPool::shutdown(bool drain) {
    {
        std::lock_guard<std::mutex> lock(queue_mutex_);
        if (stop_requested_) {
            return;
        }
        stop_requested_ = true;
        drain_pending_ = drain;
        if (!drain) {
            std::queue<Task> empty;
            tasks_.swap(empty);
        }
    }
    condition_.notify_all();

    for (size_t i = 0; i < workers_.size(); ++i) {
        if (workers_[i].joinable()) {
            workers_[i].join();
        }
    }
    workers_.clear();
}

size_t ThreadPool::size() const {
    return workers_.size();
}

size_t ThreadPool::queueSize() const {
    std::lock_guard<std::mutex> lock(queue_mutex_);
    return tasks_.size();
}

size_t ThreadPool::activeCount() const {
    std::lock_guard<std::mutex> lock(queue_mutex_);
    return active_tasks_;
}

uint64_t ThreadPool::rejectedCount() const {
    std::lock_guard<std::mutex> lock(queue_mutex_);
    return rejected_tasks_;
}

bool ThreadPool::isShutdown() const {
    std::lock_guard<std::mutex> lock(queue_mutex_);
    return stop_requested_;
}

void ThreadPool::workerThread() {
    while (true) {
        Task task;
        {
            std::unique_lock<std::mutex> lock(queue_mutex_);
            condition_.wait(lock, [this]() {
                return stop_requested_ || !tasks_.empty();
            });

            // On shutdown, keep draining while tasks remain; only exit when
            // the queue is empty.
            if (!tasks_.empty() && (drain_pending_ || !stop_requested_)) {
                task = std::move(tasks_.front());
                tasks_.pop();
                ++active_tasks_;
            } else if (tasks_.empty()) {
                return;
            } else {
                // Draining disabled but work remains: discard it.
                std::queue<Task> empty;
                tasks_.swap(empty);
                return;
            }
        }

        try {
            task();
        } catch (const std::exception& e) {
            // A throwing task must never kill the worker thread.
            Logger::error(std::string("task threw std::exception: ") + e.what());
        } catch (...) {
            Logger::error("task threw an unknown exception");
        }

        {
            std::lock_guard<std::mutex> lock(queue_mutex_);
            --active_tasks_;
        }
        completion_cv_.notify_all();
    }
}

}  // namespace engine