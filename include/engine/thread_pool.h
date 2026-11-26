#pragma once

// Bounded thread pool.
//
// Design constraints enforced here:
//   * no detached threads - every worker is joined in the destructor;
//   * bounded queue - when the queue is full the producer is rejected so the
//     system applies backpressure instead of growing without limit;
//   * exception safe - a throwing task never kills the worker thread;
//   * observable - queue depth, active count and rejection count are exposed.

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <functional>
#include <mutex>
#include <queue>
#include <thread>
#include <vector>

namespace engine {

using Task = std::function<void()>;

class ThreadPool {
public:
    // `max_queue_size` of 0 means an unbounded queue (not recommended).
    explicit ThreadPool(size_t num_threads = std::thread::hardware_concurrency(),
                        size_t max_queue_size = 1024);
    ~ThreadPool();

    ThreadPool(const ThreadPool&) = delete;
    ThreadPool& operator=(const ThreadPool&) = delete;

    // Submit a task. Returns false when the pool is stopping or the queue is
    // full (backpressure). A rejected task is never executed.
    bool enqueue(Task task);

    // Block until every accepted task has finished.
    void waitForCompletion();

    // Stop accepting new work. When `drain` is true the queued tasks are
    // executed first, otherwise they are discarded.
    void shutdown(bool drain = true);

    size_t size() const;            // number of worker threads
    size_t queueSize() const;       // tasks waiting in the queue
    size_t activeCount() const;     // tasks currently executing
    uint64_t rejectedCount() const; // tasks refused because of backpressure
    bool isShutdown() const;

private:
    void workerThread();

    std::vector<std::thread> workers_;
    std::queue<Task> tasks_;
    mutable std::mutex queue_mutex_;
    std::condition_variable condition_;      // workers wait here
    std::condition_variable completion_cv_;  // waitForCompletion waits here

    bool stop_requested_;
    bool drain_pending_;
    size_t max_queue_size_;
    size_t active_tasks_;
    uint64_t rejected_tasks_;
};

}  // namespace engine
