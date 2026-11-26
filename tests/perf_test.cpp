// Concurrency / latency benchmark for the production engine.
//
// Verifies the engine under real concurrent load and captures the SERVER-SIDE
// in-flight gauge (the same counters the /debug/dashboard displays) so the
// concurrency effect is observable, not just claimed.
//
// Notes:
//   * Winsock must be initialised (WSAStartup) or every socket call fails
//     silently with WSAENOTINITIALISED - that bug hid in the first revision.
//   * The engine serves one request per connection (Connection: close style),
//     so the client reconnects for every request. Latency therefore includes a
//     full loopback TCP handshake, which is the honest end-to-end number.
//
// Usage: engine_perf [port] [threads] [requests_per_thread]

#include "engine/compat.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <iomanip>
#include <iostream>
#include <numeric>
#include <string>
#include <thread>
#include <vector>

namespace {

struct Snapshot {
    long long in_flight = 0;
    long long peak_in_flight = 0;
    long long served = 0;
    long long rejected = 0;
    long long queue_depth = 0;
};

// Minimal blocking HTTP client (one request per connection).
class Client {
public:
    Client(std::string host, int port) : host_(std::move(host)), port_(port) {}
    ~Client() { close(); }

    // Returns HTTP status, or -1 on transport failure.
    int get(const std::string& path, std::string* body) {
        close();
        struct addrinfo hints;
        std::memset(&hints, 0, sizeof(hints));
        hints.ai_family = AF_INET;
        hints.ai_socktype = SOCK_STREAM;
        std::string port_text = std::to_string(port_);
        struct addrinfo* res = nullptr;
        if (::getaddrinfo(host_.c_str(), port_text.c_str(), &hints, &res) != 0) return -1;

        fd_ = static_cast<int>(::socket(res->ai_family, res->ai_socktype, res->ai_protocol));
        if (fd_ < 0) {
            ::freeaddrinfo(res);
            return -1;
        }
        // Generous timeout: a stalled server must not hang the benchmark.
        struct timeval tv;
        tv.tv_sec = 10;
        tv.tv_usec = 0;
        ::setsockopt(fd_, SOL_SOCKET, SO_RCVTIMEO,
                     reinterpret_cast<const char*>(&tv), sizeof(tv));
        ::setsockopt(fd_, SOL_SOCKET, SO_SNDTIMEO,
                     reinterpret_cast<const char*>(&tv), sizeof(tv));

        int rc = ::connect(fd_, res->ai_addr, static_cast<socklen_t>(res->ai_addrlen));
        ::freeaddrinfo(res);
        if (rc != 0) {
            close();
            return -1;
        }

        std::string req = "GET " + path +
                          " HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n";
        size_t sent = 0;
        while (sent < req.size()) {
            int n = ::send(fd_, req.data() + sent, static_cast<int>(req.size() - sent), 0);
            if (n <= 0) {
                close();
                return -1;
            }
            sent += static_cast<size_t>(n);
        }

        std::string raw;
        char buf[4096];
        for (;;) {
            int n = ::recv(fd_, buf, sizeof(buf), 0);
            if (n <= 0) break;
            raw.append(buf, static_cast<size_t>(n));
        }
        close();

        size_t head = raw.find("\r\n\r\n");
        if (head == std::string::npos) return -1;
        if (body != nullptr) *body = raw.substr(head + 4);
        if (raw.size() < 12 || raw.compare(0, 5, "HTTP/") != 0) return -1;
        size_t sp1 = raw.find(' ');
        if (sp1 == std::string::npos) return -1;
        return std::atoi(raw.c_str() + sp1 + 1);
    }

private:
    void close() {
        if (fd_ >= 0) {
            engine::closeSocket(fd_);
            fd_ = -1;
        }
    }

    std::string host_;
    int port_;
    int fd_ = -1;
};

long long jsonLong(const std::string& text, const std::string& key) {
    size_t at = text.find("\"" + key + "\":");
    if (at == std::string::npos) return -1;
    at += key.size() + 3;
    return std::strtoll(text.c_str() + at, nullptr, 10);
}

// Sample the server-side gauges shown on /debug/dashboard.
bool sampleServer(int port, Snapshot* out) {
    Client c("127.0.0.1", port);
    std::string body;
    if (c.get("/debug/vars", &body) != 200) return false;
    out->in_flight = jsonLong(body, "in_flight");
    out->peak_in_flight = jsonLong(body, "peak_in_flight");
    out->served = jsonLong(body, "served");
    out->rejected = jsonLong(body, "rejected");
    out->queue_depth = jsonLong(body, "queue_depth");
    return true;
}

struct Result {
    double avg_us = 0, p50_us = 0, p95_us = 0, p99_us = 0;
    double qps = 0;
    int ok = 0, shed = 0, failed = 0;
    Snapshot server_peak;
};

Result run(int port, const std::string& path, int threads, int reqs) {
    Result out;
    std::vector<std::vector<double>> latencies(threads);
    std::atomic<int> ok{0}, shed{0}, failed{0};
    std::atomic<bool> go{false};
    Snapshot peak_before;
    bool have_before = sampleServer(port, &peak_before);

    std::vector<std::thread> workers;
    for (int i = 0; i < threads; ++i) {
        workers.emplace_back([&, i]() {
            Client client("127.0.0.1", port);
            while (!go.load()) std::this_thread::yield();
            for (int r = 0; r < reqs; ++r) {
                auto t0 = std::chrono::steady_clock::now();
                std::string body;
                int status = client.get(path, &body);
                auto t1 = std::chrono::steady_clock::now();
                if (status < 0) {
                    failed++;
                    continue;
                }
                latencies[i].push_back(
                    std::chrono::duration<double, std::micro>(t1 - t0).count());
                if (status == 503 || status == 429) shed++;
                else if (status >= 200 && status < 400) ok++;
                else failed++;
            }
        });
    }

    // Poll server gauges during the run: this is what the dashboard shows.
    Snapshot live_peak;
    if (have_before) live_peak = peak_before;
    std::atomic<bool> running{true};
    std::thread sampler([&, port]() {
        while (running.load()) {
            Snapshot s;
            if (sampleServer(port, &s)) {
                if (s.in_flight > live_peak.in_flight) live_peak.in_flight = s.in_flight;
                if (s.queue_depth > live_peak.queue_depth)
                    live_peak.queue_depth = s.queue_depth;
                live_peak.served = s.served;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
    });

    auto t0 = std::chrono::steady_clock::now();
    go = true;
    for (auto& w : workers) w.join();
    auto t1 = std::chrono::steady_clock::now();
    running = false;
    sampler.join();

    std::vector<double> all;
    for (auto& v : latencies) all.insert(all.end(), v.begin(), v.end());
    out.ok = ok.load();
    out.shed = shed.load();
    out.failed = failed.load();
    out.server_peak = live_peak;

    if (all.empty()) return out;
    std::sort(all.begin(), all.end());
    out.avg_us = std::accumulate(all.begin(), all.end(), 0.0) / all.size();
    out.p50_us = all[all.size() * 50 / 100];
    out.p99_us = all[all.size() * 99 / 100];
    out.p95_us = all[all.size() * 95 / 100];
    double secs = std::chrono::duration<double>(t1 - t0).count();
    out.qps = secs > 0 ? static_cast<double>(all.size()) / secs : 0;
    return out;
}

}  // namespace

int main(int argc, char** argv) {
#ifdef _WIN32
    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
        std::cerr << "WSAStartup failed\n";
        return 1;
    }
#endif

    int port = argc > 1 ? std::atoi(argv[1]) : 8080;
    int threads = argc > 2 ? std::atoi(argv[2]) : 32;
    int reqs = argc > 3 ? std::atoi(argv[3]) : 200;

    std::cout << "Production Engine concurrency benchmark\n"
              << "port=" << port << " threads=" << threads
              << " reqs/thread=" << reqs
              << " total=" << threads * reqs << "\n"
              << "(server gauges sampled live from /debug/vars - the same\n"
              << " counters rendered by /debug/dashboard)\n\n";

    std::cout << std::fixed << std::setprecision(2);
    std::cout << std::left << std::setw(14) << "endpoint"
              << std::right << std::setw(9) << "avg us"
              << std::setw(9) << "p50 us"
              << std::setw(9) << "p95 us"
              << std::setw(9) << "p99 us"
              << std::setw(10) << "qps"
              << std::setw(8) << "2xx"
              << std::setw(8) << "shed"
              << std::setw(8) << "fail"
              << std::setw(11) << "srv infl" << "\n";
    std::cout << std::string(96, '-') << "\n";

    const char* paths[] = {"/health", "/api/hello"};
    int total_failed = 0;
    for (const char* p : paths) {
        Result r = run(port, p, threads, reqs);
        total_failed += r.failed;
        std::cout << std::left << std::setw(14) << p
                  << std::right << std::setw(9) << r.avg_us
                  << std::setw(9) << r.p50_us
                  << std::setw(9) << r.p95_us
                  << std::setw(9) << r.p99_us
                  << std::setw(10) << r.qps
                  << std::setw(8) << r.ok
                  << std::setw(8) << r.shed
                  << std::setw(8) << r.failed
                  << std::setw(9) << r.server_peak.in_flight
                  << "/" << r.server_peak.queue_depth << "\n";
    }

    std::cout << "\n"
              << (total_failed == 0 ? "PASS: every request got a definitive HTTP status\n"
                                    : "FAIL: transport failures observed\n");

#ifdef _WIN32
    WSACleanup();
#endif
    return total_failed == 0 ? 0 : 1;
}
