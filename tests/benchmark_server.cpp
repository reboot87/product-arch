#include <benchmark/benchmark.h>
#include "engine/compat.h"
#include "engine/types.h"
#include "engine/http_parser.h"
#include <string>
#include <vector>
#include <iostream>

// A minimal HTTP client for benchmarking.
// It bypasses the server's Connection objects to measure only the server's
// request processing latency.
class BenchClient {
public:
    BenchClient(const std::string& host, int port) : host_(host), port_(port), fd_(-1) {}
    ~BenchClient() { close(); }

    bool connect() {
        struct addrinfo hints, *res;
        std::memset(&hints, 0, sizeof(hints));
        hints.ai_family = AF_INET;
        hints.ai_socktype = SOCK_STREAM;

        std::string port_text = std::to_string(port_);
        if (::getaddrinfo(host_.c_str(), port_text.c_str(), &hints, &res) != 0) return false;
        
        fd_ = ::socket(res->ai_family, res->ai_socktype, res->ai_protocol);
        if (fd_ < 0) {
            ::freeaddrinfo(res);
            return false;
        }
        if (::connect(fd_, res->ai_addr, (socklen_t)res->ai_addrlen) != 0) {
            ::close(fd_);
            fd_ = -1;
            ::freeaddrinfo(res);
            return false;
        }
        ::freeaddrinfo(res);
        return true;
    }

    void close() {
        if (fd_ >= 0) {
            ::close(fd_);
            fd_ = -1;
        }
    }

    bool sendRequest(const std::string& req) {
        if (fd_ < 0) return false;
        return ::send(fd_, req.data(), (int)req.size(), 0) > 0;
    }

    int receiveResponse(std::string& res) {
        if (fd_ < 0) return -1;
        char buf[4096];
        int n = ::recv(fd_, buf, sizeof(buf), 0);
        if (n > 0) res.append(buf, n);
        return n;
    }

private:
    std::string host_;
    int port_;
    int fd_;
};

// Benchmark for the /health endpoint (minimal processing)
static void BM_ServerHealth(benchmark::State& state) {
    std::string host = "127.0.0.1";
    int port = 8080;
    std::string request = "GET /health HTTP/1.1\r\nHost: localhost\r\nConnection: keep-alive\r\n\r\n";
    
    // Setup: one connection per thread to measure processing latency
    BenchClient client(host, port);
    if (!client.connect()) {
        state.SkipWithError("Could not connect to server. Is it running on 8080?");
        return;
    }

    for (auto _ : state) {
        if (!client.sendRequest(request)) {
            state.SkipWithError("Request send failed");
            break;
        }
        std::string response;
        // Read until we see the end of HTTP response
        while (true) {
            if (client.receiveResponse(response) <= 0) break;
            if (response.find("\r\n\r\n") != std::string::npos) break;
        }
    }
    
    state.SetItemsProcessed(state.iterations());
}

// Benchmark for the /api/hello script route (Python interpreter overhead)
static void BM_ServerScriptRoute(benchmark::State& state) {
    std::string host = "127.0.0.1";
    int port = 8080;
    std::string request = "GET /api/hello HTTP/1.1\r\nHost: localhost\r\nConnection: keep-alive\r\n\r\n";
    
    BenchClient client(host, port);
    if (!client.connect()) {
        state.SkipWithError("Could not connect to server. Is it running on 8080?");
        return;
    }

    for (auto _ : state) {
        if (!client.sendRequest(request)) {
            state.SkipWithError("Request send failed");
            break;
        }
        std::string response;
        while (true) {
            if (client.receiveResponse(response) <= 0) break;
            if (response.find("\r\n\r\n") != std::string::npos) break;
        }
    }
    
    state.SetItemsProcessed(state.iterations());
}

// Register benchmarks
BENCHMARK(BM_ServerHealth)->ThreadRange(1, 32)->Unit(benchmark::kMicrosecond);
BENCHMARK(BM_ServerScriptRoute)->ThreadRange(1, 32)->Unit(benchmark::kMicrosecond);

BENCHMARK_MAIN();
