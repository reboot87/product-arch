#include "engine/server.h"

#include "engine/authenticator.h"
#include "engine/compat.h"
#include "engine/config.h"
#include "engine/connection.h"
#include "engine/connection_pool.h"
#include "engine/health_checker.h"
#include "engine/http_parser.h"
#include "engine/input_validator.h"
#include "engine/json.h"
#include "engine/logger.h"
#include "engine/metrics.h"
#include "engine/rate_limiter.h"
#include "engine/script_manager.h"
#include "engine/service_registry.h"
#include "engine/thread_pool.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <ctime>
#include <iomanip>
#include <sstream>

#ifdef _WIN32
#include <windows.h>
#else
#include <dirent.h>
#endif

namespace engine {

namespace {

const char* kPrometheusContentType = "text/plain; version=0.0.4; charset=utf-8";
const char* kJsonContentType = "application/json; charset=utf-8";

bool hasPrefix(const std::string& value, const std::string& prefix) {
    return value.size() >= prefix.size() && value.compare(0, prefix.size(), prefix) == 0;
}

std::string trim(const std::string& value) {
    size_t begin = value.find_first_not_of(" \t\r\n");
    if (begin == std::string::npos) {
        return std::string();
    }
    size_t end = value.find_last_not_of(" \t\r\n");
    return value.substr(begin, end - begin + 1);
}

// Local-time timestamp used by the request trace (ISO-8601-like, with
// milliseconds so a concurrent burst shows interleaved rows).
std::string traceTimestamp() {
    std::chrono::system_clock::time_point now = std::chrono::system_clock::now();
    std::time_t t = std::chrono::system_clock::to_time_t(now);
    long long ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                       now.time_since_epoch()).count() % 1000;
    std::tm local;
#ifdef _WIN32
    localtime_s(&local, &t);
#else
    localtime_r(&t, &local);
#endif
    std::ostringstream out;
    out << std::put_time(&local, "%Y-%m-%d %H:%M:%S") << '.'
        << std::setfill('0') << std::setw(3) << ms;
    return out.str();
}

}  // namespace

Server::Server(const std::string& host, int port, int max_connections, int thread_pool_size)
    : host_(host.empty() ? "0.0.0.0" : host),
      port_(port),
      max_connections_(max_connections < 1 ? 1 : max_connections),
      thread_pool_size_(thread_pool_size < 1 ? 1 : thread_pool_size),
      running_(false),
      ready_(false),
      draining_(false),
      server_fd_(-1),
      accepted_(0),
      rejected_(0),
      served_(0),
      served_connections_(0),
      write_failures_(0),
      in_flight_(0),
      peak_in_flight_(0),
      start_time_(std::chrono::steady_clock::now()) {
    // Components are created in the constructor so the object is fully wired
    // before start() is called and the destructor always has something to tear
    // down.
    Config config = Config::defaults();
    config.host = host_;
    config.port = port_;
    config.max_connections = max_connections_;
    config.thread_pool_size = thread_pool_size_;

    script_directory_ = config.script_directory;

    metrics_ = std::unique_ptr<Metrics>(new Metrics());
    rate_limiter_ = std::unique_ptr<RateLimiter>(
        new RateLimiter(config.rate_limit_per_second, config.rate_limit_burst));
    authenticator_ = std::unique_ptr<Authenticator>(new Authenticator());
    if (!config.jwt_secret.empty()) {
        authenticator_->setSecret(config.jwt_secret);
    }
    if (!config.api_key.empty()) {
        authenticator_->addAPIKey(config.api_key);
    }
    auth_required_ = config.enable_auth;
    circuit_breaker_ = std::unique_ptr<CircuitBreaker>(new CircuitBreaker(
        config.circuit_failure_threshold,
        config.circuit_success_threshold,
        std::chrono::milliseconds(config.circuit_open_ms)));
    connection_pool_ = std::unique_ptr<ConnectionPool>(
        new ConnectionPool(static_cast<size_t>(max_connections_)));
    thread_pool_ = std::unique_ptr<ThreadPool>(
        new ThreadPool(static_cast<size_t>(thread_pool_size_), 4096));
    script_manager_ = std::unique_ptr<ScriptManager>(new ScriptManager());
    service_registry_ = std::unique_ptr<ServiceRegistry>(new ServiceRegistry());
    health_checker_ = std::unique_ptr<HealthChecker>(
        new HealthChecker(std::chrono::milliseconds(5000)));
    trace_buffer_ = std::unique_ptr<TraceBuffer>(new TraceBuffer(100));
}

Server::~Server() {
    stop();
}

void Server::setConfig(const Config& config) {
    if (running_) {
        Logger::warning("setConfig called while running; changes need a restart");
        return;
    }
    host_ = config.host.empty() ? host_ : config.host;
    port_ = config.port;
    max_connections_ = config.max_connections < 1 ? 1 : config.max_connections;
    thread_pool_size_ = config.thread_pool_size < 1 ? 1 : config.thread_pool_size;
    script_directory_ = config.script_directory;

    Logger::setLevelFromString(config.log_level);

    if (!config.jwt_secret.empty()) {
        authenticator_->setSecret(config.jwt_secret);
    }
    if (!config.api_key.empty()) {
        authenticator_->addAPIKey(config.api_key);
    }
    auth_required_ = config.enable_auth;

    // Wire every configured limit into the live components. Skipping this
    // silently turned configuration files into decoration: the rate limiter,
    // circuit breaker and queue kept their constructor defaults no matter what
    // the operator wrote in engine_config.json.
    //
    // Recreate rather than mutate so a config change before start() always
    // takes effect, including pool sizes.
    size_t queue_capacity =
        config.queue_capacity > 0 ? static_cast<size_t>(config.queue_capacity) : 1024u;
    thread_pool_ = std::unique_ptr<ThreadPool>(
        new ThreadPool(static_cast<size_t>(thread_pool_size_), queue_capacity));
    connection_pool_ = std::unique_ptr<ConnectionPool>(
        new ConnectionPool(static_cast<size_t>(max_connections_)));
    rate_limiter_ = std::unique_ptr<RateLimiter>(new RateLimiter(
        config.rate_limit_per_second, config.rate_limit_burst));
    circuit_breaker_ = std::unique_ptr<CircuitBreaker>(new CircuitBreaker(
        config.circuit_failure_threshold,
        config.circuit_success_threshold,
        std::chrono::milliseconds(config.circuit_open_ms)));

    // Load business scripts from the configured directory. A missing directory
    // is not fatal: the engine still serves its operational endpoints.
    if (!script_directory_.empty()) {
        loadScriptsFromDirectory();
    }
}

void Server::loadScriptsFromDirectory() {
    if (!script_manager_ || script_directory_.empty()) {
        return;
    }

#ifdef _WIN32
    std::string pattern = script_directory_ + "\\*.py";
    WIN32_FIND_DATAA find_data;
    HANDLE handle = ::FindFirstFileA(pattern.c_str(), &find_data);
    if (handle == INVALID_HANDLE_VALUE) {
        Logger::info("no scripts found in " + script_directory_);
        return;
    }
    int loaded = 0;
    do {
        if (!(find_data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) {
            std::string path = script_directory_ + "\\" + find_data.cFileName;
            if (script_manager_->loadScript("handler", path)) {
                ++loaded;
                Logger::info("loaded script: " + path);
            } else {
                Logger::warning("failed to load script: " + path);
            }
        }
    } while (::FindNextFileA(handle, &find_data));
    ::FindClose(handle);
    Logger::info("loaded " + std::to_string(loaded) + " script(s)");
#else
    DIR* dir = ::opendir(script_directory_.c_str());
    if (dir == nullptr) {
        Logger::info("no scripts directory at " + script_directory_);
        return;
    }
    int loaded = 0;
    struct dirent* entry;
    while ((entry = ::readdir(dir)) != nullptr) {
        std::string name = entry->d_name;
        if (name.size() > 3 && name.substr(name.size() - 3) == ".py") {
            std::string path = script_directory_ + "/" + name;
            if (script_manager_->loadScript("handler", path)) {
                ++loaded;
                Logger::info("loaded script: " + path);
            } else {
                Logger::warning("failed to load script: " + path);
            }
        }
    }
    ::closedir(dir);
    Logger::info("loaded " + std::to_string(loaded) + " script(s)");
#endif
}

bool Server::start() {
    if (running_) {
        Logger::warning("server already running");
        return true;
    }

    // Resolve the listen address.
    struct addrinfo hints;
    std::memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_flags = AI_PASSIVE;

    std::ostringstream port_text;
    port_text << port_;

    struct addrinfo* result = nullptr;
    int rc = ::getaddrinfo(host_.c_str(), port_text.str().c_str(), &hints, &result);
    if (rc != 0 || result == nullptr) {
        Logger::error("cannot resolve listen address: " + host_);
        return false;
    }

    int fd = ::socket(result->ai_family, result->ai_socktype, result->ai_protocol);
    if (fd < 0) {
        Logger::error("socket() failed: " + std::to_string(lastSocketError()));
        ::freeaddrinfo(result);
        return false;
    }

    int reuse = 1;
    ::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR,
                 reinterpret_cast<const char*>(&reuse), sizeof(reuse));

    if (::bind(fd, result->ai_addr, static_cast<socklen_t>(result->ai_addrlen)) != 0) {
        Logger::error("bind() failed on port " + std::to_string(port_) +
                      ": " + std::to_string(lastSocketError()));
        closeSocket(fd);
        ::freeaddrinfo(result);
        return false;
    }
    ::freeaddrinfo(result);

    if (::listen(fd, SOMAXCONN) != 0) {
        Logger::error("listen() failed: " + std::to_string(lastSocketError()));
        closeSocket(fd);
        return false;
    }

    server_fd_ = fd;

    // Apply a listen deadline so the acceptor wakes up during shutdown even
    // when no client is connecting (POSIX needs this; Windows unblocks on
    // close, but the timeout is harmless there).
#ifdef _WIN32
    DWORD accept_timeout_ms = 500;
    ::setsockopt(server_fd_, SOL_SOCKET, SO_RCVTIMEO,
                 reinterpret_cast<const char*>(&accept_timeout_ms), sizeof(accept_timeout_ms));
#else
    struct timeval accept_timeout;
    accept_timeout.tv_sec = 0;
    accept_timeout.tv_usec = 500 * 1000;
    ::setsockopt(server_fd_, SOL_SOCKET, SO_RCVTIMEO, &accept_timeout, sizeof(accept_timeout));
#endif

    Logger::setLevelFromString("info");

    running_ = true;
    draining_ = false;

    // Health probe: the server is healthy while it is accepting connections.
    health_checker_->setProbe([this]() { return running_.load() && !draining_.load(); });
    health_checker_->start();

    acceptor_ = std::thread(&Server::acceptLoop, this);

    // The listen socket is live and the acceptor is running: mark readiness.
    // (Before this fix ready_ was never set true, so /debug/vars reported
    // ready=false forever while /ready already returned 200.)
    ready_ = true;

    Logger::info("server listening on " + host_ + ":" + std::to_string(port_));
    return true;
}

void Server::stop() {
    bool was_running = running_.exchange(false);
    draining_ = true;
    ready_ = false;

    if (!was_running && server_fd_ == -1) {
        // Nothing was ever started; still make sure components are down.
        if (health_checker_) {
            health_checker_->stop();
        }
        if (thread_pool_) {
            thread_pool_->shutdown(false);
        }
        return;
    }

    // 1. Stop accepting new connections. Closing the socket wakes a blocked
    //    accept() immediately on both platforms.
    if (server_fd_ != -1) {
        closeSocket(server_fd_);
        server_fd_ = -1;
    }

    if (acceptor_.joinable()) {
        acceptor_.join();
    }

    // 2. Stop the health loop.
    if (health_checker_) {
        health_checker_->stop();
    }

    // 3. Drain in-flight work with a deadline so a stuck client cannot block
    //    shutdown forever.
    if (thread_pool_) {
        const std::chrono::milliseconds deadline(5000);
        std::chrono::milliseconds waited(0);
        const std::chrono::milliseconds slice(100);
        while (waited < deadline) {
            if (thread_pool_->queueSize() == 0 && thread_pool_->activeCount() == 0) {
                break;
            }
            std::this_thread::sleep_for(slice);
            waited += slice;
        }
        if (thread_pool_->queueSize() > 0 || thread_pool_->activeCount() > 0) {
            Logger::warning("shutdown deadline reached with work still in flight");
        }
        thread_pool_->shutdown(false);
    }

    draining_ = false;
    Logger::info("server stopped");
}

void Server::wait() {
    if (acceptor_.joinable()) {
        acceptor_.join();
    }
}

bool Server::isRunning() const {
    return running_;
}

bool Server::isHealthy() const {
    if (!running_) {
        return false;
    }
    return true;
}

bool Server::ready() const {
    if (!running_ || draining_) {
        return false;
    }
    return connection_pool_ != nullptr && thread_pool_ != nullptr;
}

std::string Server::getMetrics() const {
    return metrics_ ? metrics_->getMetrics() : std::string();
}

std::string Server::stats() const {
    std::ostringstream out;
    out << "accepted=" << accepted_.load()
        << " served=" << served_.load()
        << " handlers=" << served_connections_.load()
        << " write_failures=" << write_failures_.load()
        << " rejected=" << rejected_.load()
        << " active=" << (connection_pool_ ? connection_pool_->size() : 0)
        << " queue=" << (thread_pool_ ? thread_pool_->queueSize() : 0)
        << " circuit=" << (circuit_breaker_ ? circuit_breaker_->stateName() : "unknown");
    return out.str();
}

void Server::acceptLoop() {
    while (running_) {
        struct sockaddr_in client_addr;
        socklen_t client_len = sizeof(client_addr);

        int client_socket = ::accept(server_fd_,
                                     reinterpret_cast<struct sockaddr*>(&client_addr),
                                     &client_len);

        if (client_socket < 0) {
            int err = lastSocketError();
            if (!running_) {
                break;  // shutdown closed the socket
            }
            if (isRecoverableSocketError(err)) {
                continue;  // EINTR / timeout: retry
            }
            Logger::error("accept failed: " + std::to_string(err));
            continue;
        }

        ++accepted_;

        char client_ip[INET_ADDRSTRLEN + 1];
        client_ip[0] = '\0';
        if (inet_ntop(AF_INET, &client_addr.sin_addr, client_ip, INET_ADDRSTRLEN) == nullptr) {
            std::strcpy(client_ip, "unknown");
        }

        // Admission control: the pool enforces the concurrency cap and applies
        // backpressure when the limit is reached. A short wait smooths out
        // bursts without letting a flood pile up.
        std::shared_ptr<Connection> connection = connection_pool_->acquire(
            client_socket, client_ip, std::chrono::milliseconds(50));

        if (!connection) {
            ++rejected_;
            metrics_->incrementCounter("engine_connections_rejected_total");
            Logger::warning("connection rejected: pool at capacity");
            static const char kBusy[] =
                "HTTP/1.1 503 Service Unavailable\r\n"
                "Content-Type: text/plain; charset=utf-8\r\n"
                "Connection: close\r\n"
                "Content-Length: 19\r\n\r\n"
                "server busy, retry";
            ::send(client_socket, kBusy, sizeof(kBusy) - 1, 0);
            closeSocket(client_socket);
            continue;
        }

        // The task owns the connection: it must be returned to the pool even
        // when the handler throws.
        bool queued = thread_pool_->enqueue([this, connection]() {
            try {
                handleConnection(connection);
            } catch (const std::exception& e) {
                Logger::error(std::string("connection handler failed: ") + e.what());
            } catch (...) {
                Logger::error("connection handler failed with an unknown exception");
            }
            connection_pool_->release(connection);
        });

        if (!queued) {
            // Backpressure: pool is saturated, reject instead of queueing.
            ++rejected_;
            metrics_->incrementCounter("engine_tasks_rejected_total");
            connection_pool_->release(connection);
            static const char kPoolBusy[] =
                "HTTP/1.1 503 Service Unavailable\r\n"
                "Connection: close\r\n"
                "Content-Length: 0\r\n\r\n";
            ::send(client_socket, kPoolBusy, sizeof(kPoolBusy) - 1, 0);
            engine::closeSocket(client_socket);
        }
    }
}

void Server::handleConnection(std::shared_ptr<Connection> connection) {
    if (!connection) {
        return;
    }
    ++served_connections_;

    // Live concurrency gauge: incremented for the whole handler lifetime so
    // /debug/vars and the dashboard can show how many requests are being
    // processed at this exact moment (and the peak ever observed).
    ++in_flight_;
    {
        long long cur = in_flight_.load();
        long long peak = peak_in_flight_.load();
        while (cur > peak &&
               !peak_in_flight_.compare_exchange_weak(peak, cur)) {
        }
    }
    struct InFlightGuard {
        std::atomic<long long>* counter;
        ~InFlightGuard() { --(*counter); }
    } in_flight_guard{&in_flight_};

    connection->setNoDelay(true);
    connection->setTimeout(std::chrono::milliseconds(30000));

    std::string buffer;
    char chunk[4096];

    while (buffer.size() < kMaxRequestHeadBytes) {
        ssize_t bytes = connection->read(chunk, sizeof(chunk));
        if (bytes < 0) {
            int err = lastSocketError();
            if (buffer.empty() && isTimeoutSocketError(err)) {
                return;
            }
            Logger::warning("read error (" + std::to_string(bytes) + ") errno=" +
                            std::to_string(err) + " after " +
                            std::to_string(buffer.size()) + " bytes");
            if (buffer.empty()) {
                return;
            }
            break;
        }
        if (bytes == 0) {
            if (buffer.empty()) {
                return;
            }
            break;
        }
        buffer.append(chunk, static_cast<size_t>(bytes));

        size_t head_end = buffer.find("\r\n\r\n");
        if (head_end != std::string::npos) {
            size_t header_length = head_end + 4;
            size_t content_length = 0;
            size_t content_length_pos = buffer.find("content-length:");
            if (content_length_pos == std::string::npos) {
                content_length_pos = buffer.find("Content-Length:");
            }
            if (content_length_pos != std::string::npos) {
                size_t line_end = buffer.find("\r\n", content_length_pos);
                if (line_end != std::string::npos) {
                    content_length = static_cast<size_t>(std::strtoul(
                        buffer.c_str() + content_length_pos + 15, nullptr, 10));
                }
            }
            if (content_length > kMaxBodyBytes) {
                HttpResponse response =
                    HttpResponse::make(413, "Payload Too Large", "body too large");
                connection->writeAll(HttpParser::buildResponse(response));
                return;
            }
            if (buffer.size() >= header_length + content_length) {
                break;
            }
            continue;
        }
        if (buffer.size() >= kMaxRequestHeadBytes) {
            HttpResponse response = HttpResponse::make(
                431, "Request Header Fields Too Large", "headers too large");
            connection->writeAll(HttpParser::buildResponse(response));
            return;
        }
    }

    if (buffer.empty()) {
        Logger::debug("connection closed before request head arrived");
        return;
    }

    HttpRequest request;
    std::string parse_error;
    if (!HttpParser::parse(buffer, request, parse_error)) {
        Logger::warning("request parse failed: " + parse_error);
        HttpResponse response = HttpResponse::make(400, "Bad Request", parse_error);
        connection->writeAll(HttpParser::buildResponse(response));
        return;
    }

    request.client_ip = connection->getClientIp();
    request.request_id = generateRequestId();

    // Security validation.
    std::string validation_reason;
    auto trace_start = std::chrono::steady_clock::now();
    if (!InputValidator::validateRequest(request, &validation_reason)) {
        metrics_->incrementCounter("engine_requests_rejected_total");
        HttpResponse response = HttpResponse::make(400, "Bad Request", validation_reason);
        connection->writeAll(HttpParser::buildResponse(response));
        
        RequestTrace trace;
        trace.requestId = request.request_id;
        trace.clientIp = request.client_ip;
        trace.method = request.method;
        trace.path = request.path;
        trace.requestBody = request.body;
        trace.responseBody = validation_reason;
        trace.status = 400;
        trace.durationMs = std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now() - trace_start).count();
        trace.timestamp = traceTimestamp(); 
        trace_buffer_->push(trace);
        
        return;
    }

    if (!rate_limiter_->allowRequest(request.client_ip)) {
        metrics_->incrementCounter("engine_requests_rate_limited_total");
        HttpResponse response = HttpResponse::make(
            429, "Too Many Requests", "rate limit exceeded");
        response.headers["Retry-After"] = "1";
        connection->writeAll(HttpParser::buildResponse(response));
        
        RequestTrace trace;
        trace.requestId = request.request_id;
        trace.clientIp = request.client_ip;
        trace.method = request.method;
        trace.path = request.path;
        trace.requestBody = request.body;
        trace.responseBody = "rate limit exceeded";
        trace.status = 429;
        trace.durationMs = 0.1; // Fast reject
        trace.timestamp = traceTimestamp();
        trace_buffer_->push(trace);
        
        return;
    }

    std::string trace_id = request.request_id;
    std::string client_ip = request.client_ip;
    std::string method = request.method;
    std::string path = request.path;
    std::string req_body = request.body;

    double duration_ms = 0.0;
    HttpResponse response = dispatch(request, &duration_ms);

    // Record the successful dispatch in the trace buffer.
    RequestTrace trace;
    trace.requestId = trace_id;
    trace.clientIp = client_ip;
    trace.method = method;
    trace.path = path;
    trace.requestBody = req_body;
    trace.responseBody = response.body.substr(0, 1024); // Limit size
    trace.status = response.status_code;
    trace.durationMs = duration_ms;
    trace.timestamp = traceTimestamp();
    trace_buffer_->push(trace);

    response.request_id = request.request_id;
    response.duration_ms = duration_ms;
    response.headers["X-Request-Id"] = request.request_id;

    std::string wire = HttpParser::buildResponse(response);
    if (!connection->writeAll(wire)) {
        ++write_failures_;
        metrics_->incrementCounter("engine_responses_failed_total");
        return;
    }

    ++served_;
}

HttpResponse Server::dispatch(const HttpRequest& request, double* duration_ms) {
    std::chrono::steady_clock::time_point started = std::chrono::steady_clock::now();

    // Authentication gate. Operational endpoints (/health, /ready, /metrics)
    // are handled by route() but must also be reachable when auth is enabled,
    // so they are checked first.
    static const char* const kPublicPaths[] = {
        "/health", "/ready", "/metrics", "/stats",
        "/debug/trace", "/debug/vars", "/debug/dashboard"};
    bool is_public = false;
    for (size_t i = 0; i < sizeof(kPublicPaths) / sizeof(kPublicPaths[0]); ++i) {
        if (request.path == kPublicPaths[i]) {
            is_public = true;
            break;
        }
    }

    HttpResponse response;
    if (auth_required_ && !is_public) {
        std::string token;
        if (request.hasHeader("authorization")) {
            std::string header = request.header("authorization");
            if (hasPrefix(header, "Bearer ")) {
                token = trim(header.substr(7));
            }
        }
        if (token.empty()) {
            token = request.header("x-api-key");
        }

        bool ok = false;
        if (!token.empty()) {
            ok = (token.size() > 10 && authenticator_->validateAPIKey(token)) ||
                 authenticator_->validateJWT(token);
        }
        if (!ok) {
            response = HttpResponse::make(
                401, "Unauthorized", "missing or invalid credentials");
            response.headers["WWW-Authenticate"] = "Bearer";
        } else {
            response = route(request);
        }
    } else {
        response = route(request);
    }

    std::chrono::steady_clock::time_point finished = std::chrono::steady_clock::now();
    double elapsed = std::chrono::duration_cast<std::chrono::microseconds>(finished - started)
                         .count() / 1000.0;
    if (duration_ms != nullptr) {
        *duration_ms = elapsed;
    }

    if (metrics_) {
        metrics_->recordRequest(
            request.method, HttpParser::normalizeRoute(request.path), response.status_code, elapsed);
        metrics_->setActiveConnections(static_cast<double>(connection_pool_->size()));
        metrics_->setQueueDepth(static_cast<double>(thread_pool_->queueSize()));
        metrics_->setCircuitState(circuit_breaker_->stateName());
    }
    return response;
}

HttpResponse Server::route(const HttpRequest& request) {
    const std::string& path = request.path;

    // ---- Operational endpoints (always available, never authenticated) ----
    if (path == "/health") {
        HttpResponse response = HttpResponse::make(
            200, "OK", isHealthy() ? "OK" : "unhealthy", "text/plain; charset=utf-8");
        response.headers["Cache-Control"] = "no-store";
        return response;
    }

    if (path == "/ready") {
        bool ok = ready();
        HttpResponse response = HttpResponse::make(
            ok ? 200 : 503,
            ok ? "OK" : "Service Unavailable",
            ok ? "ready" : "not ready",
            "text/plain; charset=utf-8");
        response.headers["Cache-Control"] = "no-store";
        return response;
    }

    if (path == "/metrics") {
        if (!metrics_) {
            return HttpResponse::make(503, "Service Unavailable", "metrics disabled");
        }
        HttpResponse response =
            HttpResponse::make(200, "OK", metrics_->getMetrics(), kPrometheusContentType);
        response.headers["Cache-Control"] = "no-store";
        return response;
    }

    if (path == "/debug/trace") {
        return HttpResponse::make(200, "OK", getTraceJson(), kJsonContentType);
    }
    if (path == "/debug/vars") {
        return HttpResponse::make(200, "OK", getVarsJson(), kJsonContentType);
    }
    if (path == "/debug/dashboard") {
        return HttpResponse::make(200, "OK", getDashboardHtml(), "text/html; charset=utf-8");
    }

    if (path == "/stats") {

        HttpResponse response = HttpResponse::make(
            200, "OK", stats(), kJsonContentType);
        response.headers["Cache-Control"] = "no-store";
        return response;
    }

    // ---- Script-driven business routes ----
    // The script layer owns /api/* only; everything else falls through to the
    // engine's native 404 so a missing script can never turn 404 into 200.
    if (hasPrefix(path, "/api/") && !script_directory_.empty() &&
        script_manager_->hasScript("handler")) {
        std::map<std::string, std::string> params;
        params["method"] = request.method;
        params["path"] = path;
        params["query"] = request.query;
        params["body"] = request.body;
        params["client_ip"] = request.client_ip;
        params["request_id"] = request.request_id;
        for (std::map<std::string, std::string>::const_iterator it = request.headers.begin();
             it != request.headers.end(); ++it) {
            params["header_" + it->first] = it->second;
        }

        std::string result;
        std::string error;
        if (script_manager_->execute("handler", "handle_request", params, result, error)) {
            if (!result.empty() && result[0] == '{') {
                // Scripts return a JSON document: honour its status if present.
                engine::json::Value parsed;
                std::string json_error;
                if (engine::json::Value::parse(result, parsed, json_error) && parsed.isObject()) {
                    long long status = parsed.get("status").asInt(200);
                    std::string body;
                    if (parsed.find("body") != nullptr) {
                        body = parsed.get("body").asString();
                    } else {
                        // No explicit "body": respond with the script object minus
                        // the internal "status" field, so routing metadata never
                        // leaks into the payload.
                        json::Value payload;
                        std::vector<std::string> fields = parsed.keys();
                        for (size_t i = 0; i < fields.size(); ++i) {
                            if (fields[i] == "status") continue;
                            payload.set(fields[i], parsed.get(fields[i]));
                        }
                        body = payload.dump();
                    }
                    // Leave status_message empty so buildResponse derives the
                    // correct reason phrase (e.g. 404 -> "Not Found") instead of
                    // hard-coding "OK" for every script result.
                    HttpResponse response = HttpResponse::make(
                        static_cast<int>(status), "", body, kJsonContentType);
                    response.headers["X-Engine"] = "script";
                    return response;
                }
            }
            HttpResponse response = HttpResponse::make(200, "OK", result, kJsonContentType);
            response.headers["X-Engine"] = "script";
            return response;
        }

        metrics_->incrementCounter("engine_script_errors_total");
        Logger::warning("script handler failed: " + error);
        return HttpResponse::make(500, "Internal Server Error",
                                  "script error: " + error);
    }

    return HttpResponse::make(404, "Not Found", "resource not found");
}

bool Server::authenticate(const HttpRequest& request, HttpResponse* response) {
    (void)request;
    if (response != nullptr) {
        *response = HttpResponse::make(401, "Unauthorized", "unauthenticated");
    }
    return false;
}

HttpResponse Server::errorResponse(int status, const std::string& message) {
    return HttpResponse::make(status, "Error", message);
}

// ---- Real-time observability ----------------------------------------------
std::string Server::getTraceJson() const {
    std::vector<RequestTrace> traces = trace_buffer_->snapshot();
    json::Value root;              // starts Null; push() turns it into an Array
    // snapshot returns oldest-first; show newest first for a live tail.
    for (std::vector<RequestTrace>::const_reverse_iterator it = traces.rbegin();
         it != traces.rend(); ++it) {
        json::Value item;
        item.set("id", it->requestId);
        item.set("client", it->clientIp);
        item.set("method", it->method);
        item.set("path", it->path);
        item.set("status", static_cast<int>(it->status));
        item.set("duration_ms", it->durationMs);
        item.set("timestamp", it->timestamp);
        item.set("request_body", it->requestBody);
        item.set("response_body", it->responseBody);
        root.push(item);
    }
    return root.dump();
}

std::string Server::getVarsJson() const {
    json::Value root;
    root.set("running", running_.load());
    root.set("ready", ready_.load());
    root.set("host", host_);
    root.set("port", port_);
    root.set("active_connections",
             static_cast<double>(connection_pool_ ? connection_pool_->size() : 0));
    root.set("max_connections", static_cast<double>(max_connections_));
    root.set("pool_available",
             static_cast<double>(connection_pool_ ? connection_pool_->available() : 0));
    root.set("pool_rejected",
             static_cast<double>(connection_pool_ ? connection_pool_->rejectedCount() : 0));
    root.set("thread_pool_size", static_cast<double>(thread_pool_size_));
    root.set("queue_depth",
             static_cast<double>(thread_pool_ ? thread_pool_->queueSize() : 0));
    root.set("queue_rejected",
             static_cast<double>(thread_pool_ ? thread_pool_->rejectedCount() : 0));
    root.set("accepted", static_cast<double>(accepted_.load()));
    root.set("served", static_cast<double>(served_.load()));
    root.set("handlers", static_cast<double>(served_connections_.load()));
    root.set("rejected", static_cast<double>(rejected_.load()));
    root.set("write_failures", static_cast<double>(write_failures_.load()));
    root.set("in_flight", static_cast<double>(in_flight_.load()));
    root.set("peak_in_flight", static_cast<double>(peak_in_flight_.load()));
    root.set("circuit_state",
             circuit_breaker_ ? circuit_breaker_->stateName() : std::string("unknown"));
    root.set("rate_tracked_clients",
             rate_limiter_ ? static_cast<double>(rate_limiter_->trackedClients()) : 0.0);
    root.set("rate_rejected",
             rate_limiter_ ? static_cast<double>(rate_limiter_->rejectedCount()) : 0.0);
    root.set("auth_required", auth_required_);
    root.set("scripts_loaded",
             script_manager_ ? static_cast<double>(script_manager_->scriptNames().size()) : 0.0);
    root.set("script_directory", script_directory_);
    root.set("health_ok", isHealthy());
    root.set("uptime_s",
             static_cast<double>(std::chrono::duration_cast<std::chrono::seconds>(
                                     std::chrono::steady_clock::now() - start_time_)
                                     .count()));
    return root.dump();
}

std::string Server::getDashboardHtml() const {
    // MSVC 14.16 rejects any single string literal larger than 16 KB
    // (C2026 "string too large") - far below the documented 65,535 limit.
    // The console page is ~21 KB, so it is split into adjacent literals,
    // which the compiler concatenates at zero runtime cost.
    static const char* kHtml = R"UI(<!DOCTYPE html>
<html lang="en">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>Production Engine - Ops Console</title>
<style>
  :root{
    --bg:#0a0e16; --panel:#111826; --panel2:#151d2e; --deep:#0b1120;
    --line:#223047; --line2:#2b3b57;
    --fg:#e8eef7; --dim:#8494ad; --faint:#5a6a85;
    --ok:#34d399; --warn:#fbbf24; --bad:#f87171;
    --accent:#60a5fa; --accent2:#38bdf8; --orange:#fb923c;
  }
  *{box-sizing:border-box}
  html,body{margin:0}
  body{
    color:var(--fg);
    font:14px/1.55 "Segoe UI",system-ui,-apple-system,sans-serif;
    background:radial-gradient(1100px 480px at 75% -10%, rgba(56,86,150,.25), transparent 60%), var(--bg);
  }
  ::-webkit-scrollbar{width:10px;height:10px}
  ::-webkit-scrollbar-thumb{background:#223047;border-radius:5px}
  ::-webkit-scrollbar-track{background:transparent}

  header{position:sticky;top:0;z-index:10;
    background:rgba(13,18,32,.82);backdrop-filter:blur(8px);
    border-bottom:1px solid var(--line)}
  .hwrap{max-width:1280px;margin:0 auto;padding:12px 22px;
    display:flex;align-items:center;gap:14px;flex-wrap:wrap}
  .brand{font-size:15.5px;font-weight:700;display:flex;align-items:center}
  .logo{width:16px;height:16px;border-radius:5px;margin-right:9px;
    background:linear-gradient(135deg,var(--accent2),#818cf8);
    box-shadow:0 0 12px rgba(96,165,250,.5)}
  .tag{font-size:10.5px;color:var(--faint);border:1px solid var(--line2);
    padding:2px 8px;border-radius:12px;text-transform:uppercase;
    letter-spacing:.08em;margin-left:8px;font-weight:600}
  .pill{display:inline-flex;align-items:center;gap:7px;padding:4px 12px;
    border-radius:20px;font-size:12.5px;font-weight:600;border:1px solid var(--line2)}
  .pill .dot{width:8px;height:8px;border-radius:50%;background:var(--faint)}
  .pill.ok{color:var(--ok);border-color:rgba(52,211,153,.4);background:rgba(52,211,153,.07)}
  .pill.ok .dot{background:var(--ok);animation:pulse 2s infinite}
  .pill.warn{color:var(--warn);border-color:rgba(251,191,36,.4);background:rgba(251,191,36,.07)}
  .pill.warn .dot{background:var(--warn)}
  .pill.bad{color:var(--bad);border-color:rgba(248,113,113,.4);background:rgba(248,113,113,.07)}
  .pill.bad .dot{background:var(--bad)}
  @keyframes pulse{
    0%{box-shadow:0 0 0 0 rgba(52,211,153,.45)}
    70%{box-shadow:0 0 0 7px rgba(52,211,153,0)}
    100%{box-shadow:0 0 0 0 rgba(52,211,153,0)}}
  .chip{font-size:12px;color:var(--dim);border:1px solid var(--line);
    padding:3px 10px;border-radius:8px}
  .spacer{flex:1}
  button{background:var(--panel2);border:1px solid var(--line2);color:var(--fg);
    border-radius:8px;padding:5px 13px;font-size:12.5px;cursor:pointer;font-family:inherit}
  button:hover{border-color:var(--accent)}
  button.on{color:var(--warn);border-color:var(--warn)}
  #updated{font-size:12px;color:var(--faint)}

  main{max-width:1280px;margin:0 auto;padding:18px 22px 8px;
    display:flex;flex-direction:column;gap:14px}
  #sections{display:flex;flex-direction:column;gap:14px}
  .panel{background:linear-gradient(180deg,var(--panel),var(--panel2));
    border:1px solid var(--line);border-radius:12px;padding:14px 16px}

  .hero{display:grid;grid-template-columns:300px 1fr;gap:14px}
  .heroCard{background:linear-gradient(180deg,var(--panel),var(--panel2));
    border:1px solid var(--line);border-radius:12px;padding:16px 18px}
  .label{font-size:10.5px;color:var(--dim);text-transform:uppercase;
    letter-spacing:.07em;font-weight:600}
  .big{font-size:38px;font-weight:700;line-height:1.15;margin:6px 0 2px;
    font-variant-numeric:tabular-nums}
  .unit{font-size:14px;color:var(--dim);font-weight:600}
  #heroInflight{transition:border-color .3s,box-shadow .3s}
  #heroInflight.active{border-color:rgba(96,165,250,.55);
    box-shadow:0 0 26px rgba(96,165,250,.16), inset 0 0 34px rgba(96,165,250,.05)}
  #heroInflight.active .big{color:var(--accent)}
  .loadbar{height:6px;background:#182338;border-radius:4px;margin:10px 0 8px;overflow:hidden}
  #inflightBar{height:100%;width:0;border-radius:4px;transition:width .4s;
    background:linear-gradient(90deg,var(--accent2),var(--accent))}
  .sub{font-size:12px;color:var(--dim)}
  .sub b{color:var(--fg)}
  #chart{min-height:200px}
  #chart svg{display:block;width:100%;height:auto}
  .chartEmpty{display:flex;align-items:center;justify-content:center;height:200px;font-size:12.5px}
  .chartHead{display:flex;justify-content:space-between;align-items:flex-start;gap:12px}
  .legend{font-size:11.5px;color:var(--dim);display:flex;gap:14px;margin-top:6px;white-space:nowrap}
  .sw{display:inline-block;width:14px;height:3px;border-radius:2px;margin-right:5px;vertical-align:middle}
  .sw.qps{background:var(--accent)} .sw.infl{background:var(--orange)}
  .grid{stroke:#1b2740;stroke-width:1}
  .lbl{fill:var(--faint);font-size:10px;font-family:Consolas,monospace}
  .qline{fill:none;stroke:var(--accent);stroke-width:2;stroke-linejoin:round}
  .fline{fill:none;stroke:var(--orange);stroke-width:1.6;stroke-dasharray:4 3}

  .group h3{margin:0 0 10px;font-size:12px;color:var(--dim);font-weight:600;
    text-transform:uppercase;letter-spacing:.08em}
  .cards{display:grid;grid-template-columns:repeat(auto-fill,minmax(160px,1fr));gap:10px}
  .card{background:var(--deep);border:1px solid var(--line);border-radius:10px;
    padding:11px 13px;transition:border-color .2s}
  .card:hover{border-color:var(--line2)}
  .value{font-size:19px;font-weight:600;margin-top:3px;font-variant-numeric:tabular-nums;
    word-break:break-all}
  .v-ok{color:var(--ok)} .v-warn{color:var(--warn)} .v-bad{color:var(--bad)}
  .v-accent{color:var(--accent)}
  .smallDir{font-size:12px;font-weight:500;color:var(--dim)}

  .panelHead{display:flex;align-items:center;gap:12px;flex-wrap:wrap;margin-bottom:10px}
  h2{margin:0;font-size:13px;color:var(--dim);font-weight:600;
    text-transform:uppercase;letter-spacing:.08em}
  #filter{background:var(--deep);border:1px solid var(--line2);border-radius:8px;
    color:var(--fg);padding:5px 11px;font-size:12.5px;width:250px;font-family:inherit}
  #filter:focus{outline:none;border-color:var(--accent)}
  .small{font-size:12px}
  .dim{color:var(--dim)} .dim2{color:var(--faint)}
  .tableWrap{overflow-x:auto}
  table{width:100%;border-collapse:collapse;font-size:13px}
  th{text-align:left;color:var(--faint);font-size:11px;font-weight:600;
    text-transform:uppercase;letter-spacing:.06em;padding:8px 10px;
    border-bottom:1px solid var(--line)}
  td{padding:7px 10px;border-bottom:1px solid rgba(34,48,71,.55);vertical-align:middle}
  tbody tr:last-child td{border-bottom:none}
  tr.trow:hover{background:rgba(96,165,250,.06);cursor:pointer}
  tr.detail td{background:var(--deep);border-bottom:1px solid var(--line)}
  .mono{font-family:Consolas,"Cascadia Mono",monospace;font-size:12px}
  .idv{display:inline-block;max-width:120px;overflow:hidden;text-overflow:ellipsis;
    white-space:nowrap;vertical-align:middle}
  .path{display:inline-block;max-width:260px;overflow:hidden;text-overflow:ellipsis;
    white-space:nowrap;vertical-align:middle}
  .mchip{display:inline-block;padding:1px 8px;border-radius:20px;font-size:11px;
    font-weight:700;letter-spacing:.03em;background:rgba(132,148,173,.14);color:#a9b7cc}
  .m-GET{background:rgba(96,165,250,.14);color:#7cb8ff}
  .m-POST{background:rgba(52,211,153,.14);color:#5fe3b0}
  .m-PUT{background:rgba(251,191,36,.15);color:#ffd76a}
  .m-DELETE{background:rgba(248,113,113,.15);color:#ff9c9c}
  .m-PATCH{background:rgba(192,132,252,.15);color:#d5a8ff}
  .schip{display:inline-block;padding:1px 9px;border-radius:20px;font-size:12px;
    font-weight:700;font-variant-numeric:tabular-nums}
  .s2{background:rgba(52,211,153,.14);color:#4ade9d}
  .s4{background:rgba(251,191,36,.16);color:#ffd76a}
  .s5{background:rgba(248,113,113,.16);color:#ff9c9c}
  .lat{font-variant-numeric:tabular-nums}
  .latbar{display:block;width:70px;height:3px;background:#182338;border-radius:2px;margin-top:4px}
  .latbar i{display:block;height:100%;border-radius:2px}
  .l-ok{background:var(--ok)} .l-warn{background:var(--warn)} .l-bad{background:var(--bad)}
  .empty{text-align:center;padding:26px;color:var(--faint)}
  .dmeta{display:flex;gap:18px;flex-wrap:wrap;font-size:12.5px;margin-bottom:9px}
  .dmeta i{font-style:normal;color:var(--faint);margin-right:6px;text-transform:uppercase;
    font-size:10.5px;letter-spacing:.05em}
  .dgrid{display:grid;grid-template-columns:1fr 1fr;gap:12px}
  .dh{font-size:11px;color:var(--faint);text-transform:uppercase;letter-spacing:.06em;margin-bottom:4px}
  pre{background:#0a0f1a;border:1px solid var(--line);border-radius:8px;padding:10px;
    margin:0;overflow:auto;max-height:220px;font:12px/1.5 Consolas,monospace;
    white-space:pre-wrap;word-break:break-all;color:#c9d6ee}
  footer{text-align:center;padding:4px 0 24px}

  @media (max-width:880px){
    .hero{grid-template-columns:1fr}
    .dgrid{grid-template-columns:1fr}
    .path{max-width:160px}
  }
</style>
</head>
)UI"  // ---- part 2: page body + trace JS (~11 KB) ----
R"UI(
<body>
<header><div class="hwrap">
  <div class="brand"><span class="logo"></span>Production Engine<span class="tag">ops console</span></div>
  <span id="addr" class="chip mono">-</span>
  <span id="state" class="pill warn"><span class="dot"></span><span id="stateText">connecting</span></span>
  <div class="spacer"></div>
  <button id="btnPause">Pause</button>
  <button id="btnRefresh">Refresh</button>
  <span id="updated" class="small">-</span>
</div></header>

<main>
  <section class="hero">
    <div class="heroCard" id="heroInflight">
      <div class="label">In-flight requests</div>
      <div class="big" id="inflightNow">0</div>
      <div class="loadbar"><div id="inflightBar"></div></div>
      <div class="sub">peak <b id="inflightPeak">0</b> &middot; pool <b id="poolSize">0</b> threads</div>
    </div>
    <div class="heroCard">
      <div class="chartHead">
        <div>
          <div class="label">Throughput</div>
          <div class="big"><span id="qpsNum">0</span> <span class="unit">req/s</span></div>
        </div>
        <div class="legend">
          <span><i class="sw qps"></i>requests/s</span>
          <span><i class="sw infl"></i>in-flight</span>
        </div>
      </div>
      <div id="chart"><div class="chartEmpty">waiting for samples...</div></div>
    </div>
  </section>

  <div id="sections"></div>

  <section class="panel">
    <div class="panelHead">
      <h2>Live request trace</h2>
      <input id="filter" placeholder="filter: path / method / status" spellcheck="false">
      <span id="rowCount" class="dim small"></span>
    </div>
    <div class="tableWrap">
    <table>
      <thead><tr>
        <th>time</th><th>request id</th><th>client</th><th>method</th>
        <th>path</th><th>status</th><th>latency</th>
      </tr></thead>
      <tbody id="traces"><tr><td colspan="7" class="empty">no requests yet</td></tr></tbody>
    </table>
    </div>
  </section>

  <footer class="dim small">data: /debug/vars + /debug/trace &middot; auto-refresh 1s &middot; click a trace row for request/response bodies</footer>
</main>

<script>
// Entity-free escaping: literal &amp;/&lt;/&gt; sequences are built from
// char codes so no HTML-entity text ever appears in this source.
var LT = String.fromCharCode(60), GT = String.fromCharCode(62),
    AM = String.fromCharCode(38);
function esc(s) {
  return String(s == null ? "" : s)
    .split(AM).join(AM + "amp;")
    .split(LT).join(LT + "lt;")
    .split(GT).join(GT + "gt;");
}
function statusClass(c) { return c >= 500 ? "s5" : (c >= 400 ? "s4" : "s2"); }

var state = { openId: null, lastServed: 0, paused: false, filter: "",
              qps: [], infl: [], lastRows: null, MAX: 60, groups: [] };

function groupHtml(title, cards) {
  var h = '<section class="panel group"><h3>' + esc(title) + '</h3><div class="cards">';
  for (var i = 0; i < cards.length; i++) {
    var c = cards[i];
    h += '<div class="card"><div class="label">' + esc(c[0]) + '</div>' +
         '<div class="value ' + (c[2] || "") + '">' + esc(c[1]) + '</div></div>';
  }
  return h + '</div></section>';
}

function renderCards(v) {
  var up = v.uptime_s;
  var upTxt = up >= 86400 ? Math.floor(up / 86400) + "d " + Math.floor(up % 86400 / 3600) + "h"
            : up >= 3600 ? Math.floor(up / 3600) + "h " + Math.floor(up % 3600 / 60) + "m"
            : up >= 60 ? Math.floor(up / 60) + "m " + Math.floor(up % 60) + "s"
            : Math.round(up) + "s";

  // Hero: live concurrency gauge + load bar against the thread pool size.
  document.getElementById("inflightNow").textContent = v.in_flight;
  document.getElementById("inflightPeak").textContent = v.peak_in_flight;
  document.getElementById("poolSize").textContent = v.thread_pool_size;
  var lastQ = state.qps.length ? state.qps[state.qps.length - 1] : 0;
  document.getElementById("qpsNum").textContent = lastQ;

  var pool = Math.max(1, v.thread_pool_size);
  var pct = Math.min(100, v.in_flight * 100 / pool);
  var bar = document.getElementById("inflightBar");
  bar.style.width = pct + "%";
  bar.className = pct >= 100 ? "l-bad" : (pct >= 75 ? "l-warn" : "l-ok");
  var hero = document.getElementById("heroInflight");
  if (v.in_flight > 0) hero.classList.add("active"); else hero.classList.remove("active");

  // Header state pill.
  document.getElementById("addr").textContent = v.host + ":" + v.port;
  var st = document.getElementById("state"), stx = document.getElementById("stateText");
  st.className = "pill " + (!v.running ? "bad" : (v.ready && v.health_ok ? "ok" : "warn"));
  stx.textContent = !v.running ? "stopped"
                  : (v.ready ? (v.health_ok ? "serving" : "degraded") : "starting");

  // Anomaly cards surface anything that deserves attention.
  var warn = [];
  if (v.write_failures > 0) warn.push(["Write failures", v.write_failures, "v-bad"]);
  if (v.queue_rejected > 0) warn.push(["Queue rejected", v.queue_rejected, "v-bad"]);
  if (v.pool_rejected > 0) warn.push(["Pool rejected", v.pool_rejected, "v-bad"]);
  if (v.rejected > 0) warn.push(["Conn rejected", v.rejected, "v-warn"]);
  if (v.rate_rejected > 0) warn.push(["Rate-limited 429", v.rate_rejected, "v-warn"]);
  if (v.circuit_state !== "closed")
    warn.push(["Circuit", v.circuit_state, v.circuit_state === "open" ? "v-bad" : "v-warn"]);

  state.groups = [
    ["Runtime", [
      ["Health", v.health_ok ? "OK" : "unhealthy", v.health_ok ? "v-ok" : "v-bad"],
      ["Circuit breaker", v.circuit_state,
        v.circuit_state === "closed" ? "v-ok" : (v.circuit_state === "open" ? "v-bad" : "v-warn")],
      ["Scripts loaded", v.scripts_loaded, ""],
      ["Auth required", v.auth_required ? "yes" : "no", v.auth_required ? "v-warn" : "v-ok"],
      ["Tracked clients", v.rate_tracked_clients, ""]
    ]],
    ["Traffic", [
      ["Accepted", v.accepted, ""],
      ["Served", v.served, "v-ok"],
      ["Handlers run", v.handlers, ""],
      ["Active conns", v.active_connections + " / " + v.max_connections, ""],
      ["Peak in-flight", v.peak_in_flight, "v-accent"]
    ]],
    ["Capacity", [
      ["Thread pool", v.thread_pool_size + " threads", ""],
      ["Queue depth", v.queue_depth, v.queue_depth > 0 ? "v-warn" : "v-ok"],
      ["Queue rejected", v.queue_rejected, v.queue_rejected > 0 ? "v-bad" : "v-ok"],
      ["Pool available", v.pool_available, ""],
      ["Uptime", upTxt, ""]
    ]]
  ];
  var html = "";
  for (var g = 0; g < state.groups.length; g++)
    html += groupHtml(state.groups[g][0], state.groups[g][1]);
  if (warn.length > 0) html += groupHtml("Attention", warn);
  document.getElementById("sections").innerHTML = html;
}

// Dual-line chart: requests/s (solid) and in-flight (dashed), 60 samples.
function drawChart() {
  var el = document.getElementById("chart");
  var n = state.qps.length;
  if (n < 2) { el.innerHTML = '<div class="chartEmpty">collecting samples...</div>'; return; }
  var W = 800, H = 200, PL = 40, PR = 12, PT = 14, PB = 24;
  var iw = W - PL - PR, ih = H - PT - PB;
  var maxQ = 1, maxI = 1, i;
  for (i = 0; i < n; i++) {
    if (state.qps[i] > maxQ) maxQ = state.qps[i];
    if (state.infl[i] > maxI) maxI = state.infl[i];
  }
  var grid = "", labels = "", yTicks = 4;
  for (i = 0; i <= yTicks; i++) {
    var yy = PT + ih - ih * i / yTicks;
    grid += '<line class="grid" x1="' + PL + '" y1="' + yy + '" x2="' + (W - PR) + '" y2="' + yy + '"/>';
    labels += '<text class="lbl" x="' + (PL - 7) + '" y="' + (yy + 3) + '" text-anchor="end">' +
              Math.round(maxQ * i / yTicks) + '</text>';
  }
  labels += '<text class="lbl" x="' + PL + '" y="' + (H - 6) + '">' + n + ' samples</text>';
  function pts(arr, max) {
    var s = "";
    for (var k = 0; k < n; k++) {
      var x = PL + iw * k / (state.MAX - 1);
      var y = PT + ih - ih * arr[k] / max;
      s += x.toFixed(1) + "," + y.toFixed(1) + " ";
    }
    return s.trim();
  }
  el.innerHTML =
    '<svg viewBox="0 0 ' + W + ' ' + H + '" preserveAspectRatio="none">' +
    grid + labels +
    '<polyline class="qline" points="' + pts(state.qps, maxQ) + '"/>' +
    '<polyline class="fline" points="' + pts(state.infl, maxI) + '"/></svg>';
}

function renderTraces(rows) {
  state.lastRows = rows;
  var tbody = document.getElementById("traces");
  var f = state.filter.toLowerCase();
)UI"  // ---- part 3: remainder (~2 KB) ----
R"UI(
  var html = "", shown = 0;
  for (var i = 0; i < rows.length; i++) {
    var r = rows[i];
    if (f) {
      var hay = (r.path + " " + r.method + " " + r.status + " " + r.client + " " + r.id).toLowerCase();
      if (hay.indexOf(f) < 0) continue;
    }
    shown++;
    var lat = typeof r.duration_ms === "number" ? r.duration_ms : (parseFloat(r.duration_ms) || 0);
    var lcls = lat >= 100 ? "l-bad" : (lat >= 20 ? "l-warn" : "l-ok");
    html += '<tr class="trow" data-i="' + i + '">' +
      '<td class="mono dim small">' + esc(r.timestamp) + '</td>' +
      '<td class="mono"><span class="idv" title="' + esc(r.id) + '">' + esc(r.id) + '</span></td>' +
      '<td class="mono dim small">' + esc(r.client) + '</td>' +
      '<td><span class="mchip m-' + esc(r.method) + '">' + esc(r.method) + '</span></td>' +
      '<td class="mono"><span class="path" title="' + esc(r.path) + '">' + esc(r.path) + '</span></td>' +
      '<td><span class="schip ' + statusClass(r.status) + '">' + r.status + '</span></td>' +
      '<td><span class="lat">' + lat.toFixed(2) + ' ms</span>' +
      '<span class="latbar"><i class="' + lcls + '" style="width:' +
      Math.min(100, lat) + '%"></i></span></td></tr>';
    if (state.openId === r.id) {
      html += '<tr class="detail"><td colspan="7">' +
        '<div class="dmeta">' +
        '<span><i>id</i><span class="mono">' + esc(r.id) + '</span></span>' +
        '<span><i>client</i><span class="mono">' + esc(r.client) + '</span></span>' +
        '<span><i>route</i><span class="mono">' + esc(r.method) + ' ' + esc(r.path) + '</span></span>' +
        '<span><i>status</i><span class="schip ' + statusClass(r.status) + '">' + r.status + '</span></span>' +
        '<span><i>latency</i><span class="lat">' + lat.toFixed(2) + ' ms</span></span>' +
        '</div><div class="dgrid">' +
        '<div><div class="dh">request body</div><pre>' + esc(r.request_body) + '</pre></div>' +
        '<div><div class="dh">response body</div><pre>' + esc(r.response_body) + '</pre></div>' +
        '</div></td></tr>';
    }
  }
  tbody.innerHTML = shown === 0
    ? '<tr><td colspan="7" class="empty">' + (f ? "no rows match the filter" : "no requests yet") + '</td></tr>'
    : html;
  var els = tbody.querySelectorAll("tr.trow");
  for (var j = 0; j < els.length; j++) {
    els[j].addEventListener("click", function () {
      var idx = +this.getAttribute("data-i");
      state.openId = (state.openId === rows[idx].id) ? null : rows[idx].id;
      renderTraces(rows);
    });
  }
  document.getElementById("rowCount").textContent = shown + " / " + rows.length + " rows";
}

function refresh() {
  if (state.paused) return;
  fetch("/debug/vars").then(function (r) { return r.json(); }).then(function (v) {
    var q = Math.max(0, v.served - state.lastServed);   // 1s poll => req/s
    state.lastServed = v.served;
    state.qps.push(q);
    state.infl.push(v.in_flight);
    if (state.qps.length > state.MAX) { state.qps.shift(); state.infl.shift(); }
    renderCards(v);
    drawChart();
  }).catch(function () {});
  fetch("/debug/trace").then(function (r) { return r.json(); })
    .then(renderTraces).catch(function () {});
  document.getElementById("updated").textContent =
    "updated " + new Date().toLocaleTimeString();
}

document.getElementById("btnPause").addEventListener("click", function () {
  state.paused = !state.paused;
  this.textContent = state.paused ? "Resume" : "Pause";
  this.classList.toggle("on", state.paused);
});
document.getElementById("btnRefresh").addEventListener("click", refresh);
document.getElementById("filter").addEventListener("input", function () {
  state.filter = this.value.trim();
  if (state.lastRows) renderTraces(state.lastRows);
});

refresh();
setInterval(refresh, 1000);
</script>
</body>
</html>
)UI";
    return std::string(kHtml);
}

}  // namespace engine
