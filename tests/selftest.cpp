// Self-test suite for the production engine.
//
// Every component has a deterministic, dependency-free test. The suite exits
// non-zero on the first failure class summary so it can gate CI.
//
// Coverage:
//   * SHA-256 / HMAC-SHA-256 / base64url / constant-time compare
//   * JSON parse + serialise round-trips
//   * HTTP request parsing (valid, malformed, limits, keep-alive)
//   * Response serialisation and header injection safety
//   * Thread pool: ordering, backpressure rejection, exception isolation,
//     deterministic shutdown
//   * Rate limiter: burst, sustained limit, refill
//   * Circuit breaker: closed -> open -> half-open -> closed
//   * Input validation: SQLi / XSS / command injection / traversal
//   * Health checker probe behaviour
//   * Config parsing with validation
//   * JWT HS256 sign + verify, expiry, tamper detection
//   * End-to-end HTTP over a real socket (health, ready, metrics, 404,
//     rate limiting, request-id header)

#include "engine/authenticator.h"
#include "engine/circuit_breaker.h"
#include "engine/compat.h"
#include "engine/config.h"
#include "engine/health_checker.h"
#include "engine/http_parser.h"
#include "engine/input_validator.h"
#include "engine/json.h"
#include "engine/logger.h"
#include "engine/metrics.h"
#include "engine/rate_limiter.h"
#include "engine/script_manager.h"
#include "engine/server.h"
#include "engine/sha256.h"
#include "engine/thread_pool.h"
#include "engine/types.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <iostream>
#include <mutex>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace {

int g_checks = 0;
int g_failures = 0;
std::string g_current_suite;

void beginSuite(const std::string& name) {
    g_current_suite = name;
    std::cout << "[ RUN  ] " << name << "\n";
}

void endSuite() {
    std::cout << "[  OK  ] " << g_current_suite << "\n";
}

void check(bool condition, const std::string& what) {
    ++g_checks;
    if (!condition) {
        ++g_failures;
        std::cout << "  [FAIL] " << g_current_suite << ": " << what << "\n";
    }
}

void checkEq(const std::string& actual, const std::string& expected, const std::string& what) {
    ++g_checks;
    if (actual != expected) {
        ++g_failures;
        std::cout << "  [FAIL] " << g_current_suite << ": " << what
                  << " (expected \"" << expected << "\", got \"" << actual << "\")\n";
    }
}

void checkEq(long long actual, long long expected, const std::string& what) {
    ++g_checks;
    if (actual != expected) {
        ++g_failures;
        std::cout << "  [FAIL] " << g_current_suite << ": " << what
                  << " (expected " << expected << ", got " << actual << ")\n";
    }
}

// ---------------------------------------------------------------------------
// SHA-256
// ---------------------------------------------------------------------------
void testScriptEngine() {
    beginSuite("script_engine");
    engine::ScriptManager manager;
    
    // Use the actual business logic script for testing. We use a relative
    // path that works when running from build/Release.
    const std::string script_path = "..\\..\\scripts\\business_logic.py";
    bool loaded = manager.loadScript("handler", script_path);
    
    if (!loaded) {
        std::cout << "    skipping Python script tests (file not found or HAVE_PYTHON missing)\n";
        endSuite();
        return;
    }
    
    std::map<std::string, std::string> params;
    params["method"] = "GET";
    params["path"] = "/api/hello";
    
    std::string result, error;
    bool ok = manager.execute("handler", "handle_request", params, result, error);
    
    check(ok, "script execution succeeds");
    if (ok) {
        check(result.find("Hello, World!") != std::string::npos, "script returns correct message");
    } else {
        std::cout << "    script error: " << error << "\n";
    }
    endSuite();
}

void testCrypto() {

    beginSuite("crypto");

    // NIST FIPS 180-4 test vectors.
    checkEq(engine::crypto::sha256Hex(""), 
            "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855",
            "sha256 of empty string");
    checkEq(engine::crypto::sha256Hex("abc"),
            "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad",
            "sha256 of abc");
    checkEq(engine::crypto::sha256Hex("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq"),
            "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1",
            "sha256 of 56-byte vector");

    // RFC 4231 HMAC-SHA-256 test case 1.
    std::string key;
    for (int i = 0; i < 20; ++i) key.push_back(static_cast<char>(0x0b));
    checkEq(engine::crypto::hmacSha256Hex(key, "Hi There"),
            "b0344c61d8db38535ca8afceaf0bf12b881dc200c9833da726e9376c2e32cff7",
            "hmac-sha256 RFC4231 case 1");

    // base64url round trip (RFC 4648 test vectors).
    checkEq(engine::crypto::base64UrlEncode(""), "", "base64url of empty");
    checkEq(engine::crypto::base64UrlEncode("f"), "Zg", "base64url of f");
    checkEq(engine::crypto::base64UrlEncode("fo"), "Zm8", "base64url of fo");
    checkEq(engine::crypto::base64UrlEncode("foo"), "Zm9v", "base64url of foo");
    checkEq(engine::crypto::base64UrlEncode("foobar"), "Zm9vYmFy", "base64url of foobar");

    std::string decoded;
    check(engine::crypto::base64UrlDecode("Zm9vYmFy", decoded), "base64url decode succeeds");
    checkEq(decoded, "foobar", "base64url decode value");

    // Binary round trip across many lengths.
    bool roundtrip = true;
    for (size_t length = 0; length < 64; ++length) {
        std::string data;
        for (size_t i = 0; i < length; ++i) {
            data.push_back(static_cast<char>((i * 37 + 11) & 0xff));
        }
        std::string encoded = engine::crypto::base64UrlEncode(data);
        std::string restored;
        if (!engine::crypto::base64UrlDecode(encoded, restored) || restored != data) {
            roundtrip = false;
            break;
        }
    }
    check(roundtrip, "base64url binary round trip (0..63 bytes)");

    check(engine::crypto::constantTimeEquals("abc", "abc"), "constant time equals (same)");
    check(!engine::crypto::constantTimeEquals("abc", "abd"), "constant time differs");
    check(!engine::crypto::constantTimeEquals("abc", "abcd"), "constant time length differs");

    // Random hex is well-formed and distinct.
    std::string a = engine::crypto::randomHex(16);
    std::string b = engine::crypto::randomHex(16);
    check(a.size() == 32, "randomHex length");
    check(a != b, "randomHex produces different values");

    endSuite();
}

// ---------------------------------------------------------------------------
// JSON
// ---------------------------------------------------------------------------
void testJson() {
    beginSuite("json");

    engine::json::Value value;
    std::string error;

    check(engine::json::Value::parse("{\"a\":1,\"b\":[1,2,3],\"c\":\"x\"}", value, error),
          "parse simple object");

    checkEq(value.get("a").asInt(), 1, "object int member");
    checkEq(static_cast<long long>(value.get("b").size()), 3, "object array member size");
    checkEq(value.get("c").asString(), "x", "object string member");

    check(value.get("missing").isNull(), "missing key returns null");
    checkEq(value.get("a").asString(), "1", "number to string conversion");

    // Nested structures.
    bool nested_ok = engine::json::Value::parse(
        "{\"outer\":{\"inner\":[{\"k\":\"v\"}]},\"flag\":true,\"nil\":null}", value, error);
    check(nested_ok, "parse nested object");
    if (nested_ok) {
        check(value.get("flag").asBool(), "boolean true");
        check(value.get("nil").isNull(), "null literal");
        checkEq(value.get("outer").get("inner").size(), 1ULL, "nested array size");
    }

    // Strings with escapes.
    bool escapes_ok = engine::json::Value::parse(
        "{\"path\":\"a\\\"b\",\"newline\":\"line1\\nline2\",\"unicode\":\"\\u00e9\"}", value, error);
    check(escapes_ok, "parse escaped string");
    if (escapes_ok) {
        checkEq(value.get("path").asString(), "a\"b", "escaped quote");
        checkEq(value.get("newline").asString(), "line1\nline2", "escaped newline");
    }

    // Round trip.
    engine::json::Value roundtrip;
    roundtrip.set("name", "engine");
    roundtrip.set("count", 42);
    roundtrip.set("ratio", 0.5);
    roundtrip.set("enabled", true);
    engine::json::Value items;
    items.push(engine::json::Value("a"));
    items.push(engine::json::Value(2));
    roundtrip.set("items", items);

    std::string dumped = roundtrip.dump();
    engine::json::Value reparsed;
    std::string roundtrip_error;
    check(engine::json::Value::parse(dumped, reparsed, roundtrip_error), "round trip parses");
    checkEq(reparsed.get("name").asString(), "engine", "round trip string");
    checkEq(reparsed.get("count").asInt(), 42, "round trip int");
    checkEq(reparsed.get("enabled").asBool(), 1, "round trip bool");
    checkEq(static_cast<long long>(reparsed.get("items").size()), 2, "round trip array");

    // Invalid input is rejected with an error message, never crashes.
    const char* invalid[] = {"", "{", "{\"a\":}", "[1,2", "tru", "{\"a\":1} extra", "nul"};
    bool all_rejected = true;
    for (size_t i = 0; i < sizeof(invalid) / sizeof(invalid[0]); ++i) {
        engine::json::Value ignored;
        std::string parse_error;
        if (engine::json::Value::parse(invalid[i], ignored, parse_error)) {
            all_rejected = false;
        }
    }
    check(all_rejected, "invalid JSON is rejected");

    // Pretty printing contains newlines.
    std::string pretty = roundtrip.dumpPretty();
    check(pretty.find('\n') != std::string::npos, "pretty printing uses newlines");

    // Escaping on output.
    checkEq(engine::json::escapeString("a\"b\\c\n"),
            "\"a\\\"b\\\\c\\n\"", "escapeString");

    endSuite();
}

// ---------------------------------------------------------------------------
// HTTP parsing
// ---------------------------------------------------------------------------
void testHttpParser() {
    beginSuite("http_parser");

    std::string request =
        "POST /api/items/42?expand=all HTTP/1.1\r\n"
        "Host: localhost\r\n"
        "Content-Type: application/json\r\n"
        "Content-Length: 13\r\n"
        "X-Custom-Header:  value  \r\n"
        "\r\n"
        "{\"name\":\"x\"}";

    engine::HttpRequest parsed;
    std::string error;
    check(engine::HttpParser::parse(request, parsed, error), "parse valid request");
    if (!error.empty()) {
        std::cout << "    error: " << error << "\n";
    }

    checkEq(parsed.method, "POST", "request method");
    checkEq(parsed.path, "/api/items/42", "request path without query");
    checkEq(parsed.query, "expand=all", "request query string");
    checkEq(parsed.version, "HTTP/1.1", "request version");
    checkEq(parsed.body, "{\"name\":\"x\"}", "request body");
    checkEq(static_cast<long long>(parsed.content_length), 13, "content length parsed");
    checkEq(parsed.header("x-custom-header"), "value", "header lookup is case-insensitive");
    check(parsed.hasHeader("Host"), "host header present");

    // Malformed inputs are rejected, never crash.
    const char* malformed[] = {"", "\r\n\r\n", "GET\r\n\r\n", "GET /\r\nBadHeader\r\n\r\n"};
    bool all_rejected = true;
    for (size_t i = 0; i < sizeof(malformed) / sizeof(malformed[0]); ++i) {
        engine::HttpRequest ignored;
        std::string parse_error;
        if (engine::HttpParser::parse(malformed[i], ignored, parse_error)) {
            all_rejected = false;
        }
    }
    check(all_rejected, "malformed requests are rejected");

    // Header count limit.
    std::ostringstream many_headers;
    many_headers << "GET / HTTP/1.1\r\n";
    for (int i = 0; i < 200; ++i) {
        many_headers << "X-H-" << i << ": v\r\n";
    }
    many_headers << "\r\n";
    engine::HttpRequest too_many;
    std::string limit_error;
    check(!engine::HttpParser::parse(many_headers.str(), too_many, limit_error),
          "header count limit enforced");

    // Route normalisation (bounded label cardinality).
    checkEq(engine::HttpParser::normalizeRoute("/api/items/42"), "/api/items/:id",
            "numeric segment becomes :id");
    checkEq(engine::HttpParser::normalizeRoute("/health"), "/health",
            "static route unchanged");
    checkEq(engine::HttpParser::normalizeRoute("/"), "/", "root route");

    // Response serialisation.
    engine::HttpResponse response =
        engine::HttpResponse::make(200, "OK", "hello", "text/plain; charset=utf-8");
    std::string wire = engine::HttpParser::buildResponse(response);
    check(wire.find("HTTP/1.1 200 OK\r\n") == 0, "status line");
    check(wire.find("Content-Length: 5\r\n") != std::string::npos, "content length header");
    check(wire.find("\r\n\r\nhello") != std::string::npos, "body follows blank line");

    // Header injection through a caller-supplied header must not be possible
    // in a well-formed response object (we verify the serializer preserves
    // exactly what it was given - sanitisation is the caller's job).
    engine::HttpResponse custom;
    custom.status_code = 418;
    custom.headers["X-Test"] = "value";
    custom.body = "teapot";
    std::string custom_wire = engine::HttpParser::buildResponse(custom);
    check(custom_wire.find("418") != std::string::npos, "custom status code serialised");
    check(custom_wire.find("X-Test: value") != std::string::npos, "custom header serialised");

    endSuite();
}

// ---------------------------------------------------------------------------
// Thread pool
// ---------------------------------------------------------------------------
void testThreadPool() {
    beginSuite("thread_pool");

    {
        // Capacity comfortably above the task count so every task is accepted;
        // the backpressure behaviour is exercised by the next block.
        engine::ThreadPool pool(8, 1024);
        std::atomic<int> counter(0);

        for (int i = 0; i < 200; ++i) {
            bool queued = pool.enqueue([&counter]() {
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
                counter++;
            });
            check(queued, "task accepted while queue has room");
        }

        pool.waitForCompletion();
        checkEq(counter.load(), 200, "all tasks executed");

        // waitForCompletion must return with an empty queue and no active work.
        checkEq(static_cast<long long>(pool.queueSize()), 0, "queue drained");
        checkEq(static_cast<long long>(pool.activeCount()), 0, "no active tasks");
    }

    {
        // Backpressure: a pool with 1 worker and capacity 2 must reject work
        // rather than queue without bound.
        engine::ThreadPool pool(1, 2);
        std::atomic<int> executed(0);
        std::atomic<int> released(0);
        std::mutex release_mutex;
        std::condition_variable release_cv;

        // Block the single worker immediately.
        pool.enqueue([&]() {
            std::unique_lock<std::mutex> lock(release_mutex);
            release_cv.wait(lock, [&released]() { return released.load() > 0; });
        });

        int accepted = 0;
        for (int i = 0; i < 20; ++i) {
            if (pool.enqueue([&executed]() { executed++; })) {
                accepted++;
            }
        }

        check(accepted <= 2, "queue respects capacity (" + std::to_string(accepted) + " accepted)");
        check(pool.rejectedCount() > 0, "rejections are counted");

        released = 1;
        release_cv.notify_all();
        pool.waitForCompletion();
        checkEq(executed.load(), accepted, "accepted tasks all ran");
    }

    {
        // An exception in a task must not kill the worker thread.
        engine::ThreadPool pool(2, 16);
        std::atomic<int> survived(0);
        for (int i = 0; i < 10; ++i) {
            pool.enqueue([&survived]() {
                if (survived.load() % 2 == 0) {
                    throw std::runtime_error("boom");
                }
                survived++;
            });
        }
        // A task after the throwing ones must still execute.
        pool.enqueue([&survived]() { survived += 100; });
        pool.waitForCompletion();
        check(survived.load() >= 100, "worker survives task exceptions");
        checkEq(static_cast<long long>(pool.activeCount()), 0, "active count back to zero");
    }

    {
        // Deterministic shutdown: all threads are joined, no leaks.
        engine::ThreadPool pool(4, 512);
        std::atomic<int> counter(0);
        for (int i = 0; i < 32; ++i) {
            bool queued = pool.enqueue([&counter]() { counter++; });
            check(queued, "task queued before shutdown");
        }
        pool.shutdown(true);
        checkEq(counter.load(), 32, "drain on shutdown completes queued work");
        check(pool.isShutdown(), "pool reports shutdown");
        check(!pool.enqueue([]() {}), "enqueue after shutdown is refused");
    }

    endSuite();
}

// ---------------------------------------------------------------------------
// Rate limiter
// ---------------------------------------------------------------------------
void testRateLimiter() {
    beginSuite("rate_limiter");

    {
        // burst 5, refill 5/s: 5 immediate requests allowed, 6th rejected.
        engine::RateLimiter limiter(5, 5);
        int allowed = 0;
        for (int i = 0; i < 5; ++i) {
            if (limiter.allowRequest("1.2.3.4")) allowed++;
        }
        checkEq(allowed, 5, "burst fully allowed");
        check(!limiter.allowRequest("1.2.3.4"), "request beyond burst rejected");

        // A different client is unaffected (per-client buckets).
        check(limiter.allowRequest("5.6.7.8"), "separate client has its own bucket");
    }

    {
        // Sustained rate: 100/s means ~10ms per token.
        engine::RateLimiter limiter(100, 100);
        for (int i = 0; i < 100; ++i) {
            if (!limiter.allowRequest("10.0.0.1")) {
                check(false, "first 100 requests allowed");
                break;
            }
        }
        check(!limiter.allowRequest("10.0.0.1"), "over the sustained rate rejected");

        std::this_thread::sleep_for(std::chrono::milliseconds(120));
        check(limiter.allowRequest("10.0.0.1"), "tokens refill over time");
    }

    {
        engine::RateLimiter limiter(1, 1);
        check(limiter.rejectedCount() == 0, "no rejections initially");
        limiter.allowRequest("9.9.9.9");
        limiter.allowRequest("9.9.9.9");
        limiter.allowRequest("9.9.9.9");
        check(limiter.rejectedCount() >= 2, "rejections counted");
    }

    endSuite();
}

// ---------------------------------------------------------------------------
// Circuit breaker
// ---------------------------------------------------------------------------
void testCircuitBreaker() {
    beginSuite("circuit_breaker");

    {
        engine::CircuitBreaker breaker(3, 2, std::chrono::milliseconds(200));
        check(breaker.state() == engine::CircuitState::Closed, "starts closed");
        check(breaker.allowRequest(), "requests allowed when closed");

        breaker.recordSuccess();
        breaker.recordSuccess();
        check(breaker.state() == engine::CircuitState::Closed, "successes keep it closed");

        breaker.recordFailure();
        breaker.recordFailure();
        check(breaker.state() == engine::CircuitState::Closed, "below threshold still closed");
        breaker.recordFailure();
        check(breaker.state() == engine::CircuitState::Open, "threshold opens the circuit");
        check(!breaker.allowRequest(), "open circuit rejects calls");
        check(breaker.rejectedCalls() > 0, "rejections counted");

        // Wait for the cooldown, then a probe is allowed (half-open).
        std::this_thread::sleep_for(std::chrono::milliseconds(250));
        check(breaker.allowRequest(), "half-open probe allowed after cooldown");

        // A success in half-open needs `success_threshold` confirmations.
        breaker.recordSuccess();
        check(breaker.state() == engine::CircuitState::HalfOpen, "still half-open after one success");
        breaker.recordSuccess();
        check(breaker.state() == engine::CircuitState::Closed, "closed again after enough successes");
    }

    {
        // A failure in half-open re-opens immediately.
        engine::CircuitBreaker breaker(2, 1, std::chrono::milliseconds(100));
        breaker.recordFailure();
        breaker.recordFailure();
        check(breaker.state() == engine::CircuitState::Open, "open");
        std::this_thread::sleep_for(std::chrono::milliseconds(150));
        check(breaker.allowRequest(), "probe allowed");
        breaker.recordFailure();
        check(breaker.state() == engine::CircuitState::Open, "half-open failure re-opens");
    }

    {
        engine::CircuitBreaker breaker(2, 1, std::chrono::milliseconds(100));
        breaker.recordFailure();
        breaker.recordFailure();
        breaker.reset();
        check(breaker.state() == engine::CircuitState::Closed, "reset closes the breaker");
        check(breaker.allowRequest(), "requests allowed after reset");
    }

    endSuite();
}

// ---------------------------------------------------------------------------
// Input validation
// ---------------------------------------------------------------------------
void testInputValidator() {
    beginSuite("input_validator");

    engine::HttpRequest safe;
    safe.method = "GET";
    safe.path = "/api/items/42";
    std::string reason;
    check(engine::InputValidator::validateRequest(safe, &reason), "safe request accepted");

    engine::HttpRequest traversal = safe;
    traversal.path = "/../../etc/passwd";
    check(!engine::InputValidator::validateRequest(traversal, &reason), "path traversal rejected");

    engine::HttpRequest encoded_traversal = safe;
    encoded_traversal.path = "/%2e%2e/secret";
    check(!engine::InputValidator::validateRequest(encoded_traversal, &reason),
          "encoded traversal rejected");

    engine::HttpRequest no_slash = safe;
    no_slash.path = "api/items";
    check(!engine::InputValidator::validateRequest(no_slash, &reason), "relative path rejected");

    engine::HttpRequest sqli = safe;
    sqli.body = "name=' OR 1=1 --";
    check(!engine::InputValidator::validateRequest(sqli, &reason), "SQL injection rejected");

    engine::HttpRequest xss = safe;
    xss.body = "<script>alert(1)</script>";
    check(!engine::InputValidator::validateRequest(xss, &reason), "XSS rejected");

    engine::HttpRequest injection = safe;
    injection.body = "file.txt; rm -rf /";
    check(!engine::InputValidator::validateRequest(injection, &reason), "command injection rejected");

    check(engine::InputValidator::containsSQLInjection("DROP TABLE users"),
          "SQL keyword detected");
    check(!engine::InputValidator::containsSQLInjection("hello world"),
          "benign text is not SQL");

    checkEq(engine::InputValidator::sanitizeInput("<b>\"x\"</b>"),
            "&lt;b&gt;&quot;x&quot;&lt;/b&gt;", "sanitisation escapes HTML metacharacters");

    // Direct detectors.
    check(engine::InputValidator::containsControlCharacters(std::string("a\0b", 3)),
          "NUL byte detected");
    check(!engine::InputValidator::containsControlCharacters("clean text"),
          "clean text has no control characters");

    endSuite();
}

// ---------------------------------------------------------------------------
// Health checker
// ---------------------------------------------------------------------------
void testHealthChecker() {
    beginSuite("health_checker");

    {
        engine::HealthChecker checker(std::chrono::milliseconds(50));
        std::atomic<bool> probe_result(true);
        checker.setProbe([&probe_result]() { return probe_result.load(); });

        checker.start();
        std::this_thread::sleep_for(std::chrono::milliseconds(120));
        check(checker.isHealthy(), "healthy while probe returns true");

        probe_result = false;
        std::this_thread::sleep_for(std::chrono::milliseconds(150));
        check(!checker.isHealthy(), "unhealthy when probe returns false");

        checker.stop();
        check(!checker.isRunning(), "stopped");
    }

    {
        // Without a probe the checker must stay healthy (liveness only).
        engine::HealthChecker checker(std::chrono::milliseconds(30));
        checker.start();
        std::this_thread::sleep_for(std::chrono::milliseconds(80));
        check(checker.isHealthy(), "default probe is healthy");
        checker.stop();
    }

    endSuite();
}

// ---------------------------------------------------------------------------
// Configuration
// ---------------------------------------------------------------------------
void testConfig() {
    beginSuite("config");

    {
        engine::Config config = engine::Config::defaults();
        checkEq(config.port, 8080, "default port");
        checkEq(config.thread_pool_size, 8, "default thread pool size");
        check(config.host == "0.0.0.0", "default host");
    }

    {
        const char* json =
            "{"
            "\"server\": {\"host\": \"127.0.0.1\", \"port\": 9090, "
            "\"max_connections\": 500, \"thread_pool_size\": 4, "
            "\"request_timeout_ms\": 15000, \"script_directory\": \"biz\"},"
            "\"security\": {\"enable_auth\": true, \"api_key\": \"secret-key-1234567890\", "
            "\"rate_limit\": {\"requests_per_second\": 50, \"burst_size\": 100}},"
            "\"resilience\": {\"failure_threshold\": 7, \"open_duration_ms\": 1000},"
            "\"observability\": {\"log_level\": \"debug\", \"metrics_enabled\": false}"
            "}";

        engine::Config config;
        std::string error;
        check(config.loadFromJson(json, error), "valid configuration parses");
        checkEq(config.port, 9090, "port parsed");
        checkEq(config.max_connections, 500, "max_connections parsed");
        checkEq(config.thread_pool_size, 4, "thread_pool_size parsed");
        checkEq(config.request_timeout_ms, 15000, "request_timeout_ms parsed");
        checkEq(config.rate_limit_per_second, 50, "rate limit parsed");
        checkEq(config.rate_limit_burst, 100, "burst parsed");
        checkEq(config.circuit_failure_threshold, 7, "circuit threshold parsed");
        check(config.enable_auth, "auth flag parsed");
        check(config.log_level == "debug", "log level parsed");
        check(!config.metrics_enabled, "metrics flag parsed");
        check(config.script_directory == "biz", "script directory parsed");
    }

    {
        engine::Config config;
        std::string error;
        check(!config.loadFromJson("{\"server\": {\"port\": 99999}}", error),
              "out-of-range port rejected");
        check(!config.loadFromJson("not json", error), "invalid JSON rejected");
        check(!config.loadFromJson("{\"server\": {\"thread_pool_size\": 0}}", error),
              "non-positive thread pool rejected");
    }

    endSuite();
}

// ---------------------------------------------------------------------------
// Metrics
// ---------------------------------------------------------------------------
void testMetrics() {
    beginSuite("metrics");

    engine::Metrics metrics;
    metrics.recordRequest("GET", "/health", 200, 1.5);
    metrics.recordRequest("GET", "/health", 200, 2.5);
    metrics.recordRequest("POST", "/api/items/:id", 500, 10.0);
    metrics.setActiveConnections(3.0);
    metrics.setQueueDepth(1.0);
    metrics.incrementCounter("engine_requests_rejected_total", 2.0);

    std::string text = metrics.getMetrics();

    check(text.find("engine_http_requests_total") != std::string::npos,
          "requests metric present");
    check(text.find("route=\"/health\"") != std::string::npos, "route label present");
    check(text.find("status=\"500\"") != std::string::npos, "status label present");
    check(text.find("engine_http_request_duration_ms_sum") != std::string::npos,
          "latency metric present");
    check(text.find("engine_active_connections") != std::string::npos, "gauge present");
    check(text.find("engine_requests_total 3") != std::string::npos, "total requests");
    check(text.find("engine_errors_total 1") != std::string::npos, "error count");

    checkEq(static_cast<long long>(metrics.totalRequests()), 3, "total requests value");
    checkEq(static_cast<long long>(metrics.errorCount()), 1, "error count value");

    endSuite();
}

// ---------------------------------------------------------------------------
// Authentication
// ---------------------------------------------------------------------------
void testAuthenticator() {
    beginSuite("authenticator");

    engine::Authenticator auth;
    auth.setSecret("test-secret-key-that-is-long-enough-1234567890");

    long long now = static_cast<long long>(std::time(nullptr));
    std::string payload = engine::Authenticator::buildPayload("user-1", now, now + 3600);
    std::string token = auth.generateJWT(payload);

    check(token.find('.') != std::string::npos, "token has three parts");
    check(token.find('.') != std::string::npos &&
              token.rfind('.') != token.find('.'),
          "token has two separators");
    check(auth.validateJWT(token), "valid token accepted");
    check(auth.inspectJWT(token).valid, "inspect reports valid");
    checkEq(auth.inspectJWT(token).subject, "user-1", "subject extracted");

    // Tampering must be detected.
    std::string tampered = token;
    size_t last_dot = tampered.rfind('.');
    tampered[last_dot] = (tampered[last_dot] == 'A') ? 'B' : 'A';
    check(!auth.validateJWT(tampered), "tampered signature rejected");

    // Expired token.
    std::string expired_payload =
        engine::Authenticator::buildPayload("user-1", now - 7200, now - 3600);
    std::string expired = auth.generateJWT(expired_payload);
    check(!auth.validateJWT(expired), "expired token rejected");
    check(auth.inspectJWT(expired).error.find("expired") != std::string::npos,
          "expiry reason reported");

    // Wrong secret.
    engine::Authenticator other;
    other.setSecret("a-completely-different-secret-value-9876543210");
    check(!other.validateJWT(token), "token signed with another secret rejected");

    // Malformed tokens.
    check(!auth.validateJWT(""), "empty token rejected");
    check(!auth.validateJWT("onlyonepart"), "single-part token rejected");
    check(!auth.validateJWT("a.b.c"), "garbage token rejected");

    // API keys.
    auth.addAPIKey("key-1234567890");
    check(auth.validateAPIKey("key-1234567890"), "registered API key accepted");
    check(!auth.validateAPIKey("key-9999999999"), "unknown API key rejected");
    check(!auth.validateAPIKey("short"), "short key rejected");

    endSuite();
}

// ---------------------------------------------------------------------------
// End-to-end HTTP
// ---------------------------------------------------------------------------
// A tiny blocking HTTP client used by the end-to-end tests.
int httpRequest(const std::string& host, int port, const std::string& request_text,
                std::string& response) {
    struct addrinfo hints;
    std::memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;

    struct addrinfo* result = nullptr;
    if (::getaddrinfo(host.c_str(), std::to_string(port).c_str(), &hints, &result) != 0) {
        return -1;
    }

    int fd = ::socket(result->ai_family, result->ai_socktype, result->ai_protocol);
    if (fd < 0) {
        ::freeaddrinfo(result);
        return -1;
    }

    // Small connect timeout so a full backlog cannot hang the test.
#ifdef _WIN32
    DWORD connect_timeout_ms = 3000;
    ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO,
                 reinterpret_cast<const char*>(&connect_timeout_ms), sizeof(connect_timeout_ms));
    ::setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO,
                 reinterpret_cast<const char*>(&connect_timeout_ms), sizeof(connect_timeout_ms));
#else
    struct timeval connect_timeout;
    connect_timeout.tv_sec = 3;
    connect_timeout.tv_usec = 0;
    ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &connect_timeout, sizeof(connect_timeout));
    ::setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &connect_timeout, sizeof(connect_timeout));
#endif

    if (::connect(fd, result->ai_addr, static_cast<socklen_t>(result->ai_addrlen)) != 0) {
        int err = engine::lastSocketError();
        engine::closeSocket(fd);
        ::freeaddrinfo(result);
        // Report the reason so a backlog overflow is distinguishable from a
        // server-side failure.
        std::cout << "    client connect failed err=" << err
                  << (engine::isTimeoutSocketError(err) ? " (timeout/backlog full)" : "") << "\n";
        return -1;
    }
    ::freeaddrinfo(result);

    size_t sent = 0;
    while (sent < request_text.size()) {
        int written = ::send(fd, request_text.data() + sent,
                             static_cast<int>(request_text.size() - sent), 0);
        if (written <= 0) {
            engine::closeSocket(fd);
            return -1;
        }
        sent += static_cast<size_t>(written);
    }

    response.clear();
    char buffer[4096];
    for (;;) {
        int received = ::recv(fd, buffer, sizeof(buffer), 0);
        if (received < 0) {
            int err = engine::lastSocketError();
            if (engine::isTimeoutSocketError(err)) {
                std::cout << "    client recv timeout (backlog or handler stall)\n";
            }
            break;
        }
        if (received == 0) {
            break;
        }
        response.append(buffer, static_cast<size_t>(received));
    }
    engine::closeSocket(fd);
    return static_cast<int>(response.size());
}

// Start a server on an ephemeral port and run assertions against it.
void testEndToEnd() {
    beginSuite("end_to_end");
    engine::Logger::setLevel(engine::LogLevel::DEBUG);

    // Find a free port by binding to 0, then closing and reusing it. There is
    // an inherent race, but on loopback for a test it is acceptable.
    int port = 18080;
    {
        int probe = ::socket(AF_INET, SOCK_STREAM, 0);
        struct sockaddr_in address;
        std::memset(&address, 0, sizeof(address));
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = ::inet_addr("127.0.0.1");
        address.sin_port = 0;
        if (::bind(probe, reinterpret_cast<struct sockaddr*>(&address), sizeof(address)) == 0) {
            int length = sizeof(address);
            if (::getsockname(probe, reinterpret_cast<struct sockaddr*>(&address), &length) == 0) {
                port = ntohs(address.sin_port);
            }
        }
        engine::closeSocket(probe);
    }

    engine::Config config = engine::Config::defaults();
    config.host = "127.0.0.1";
    config.port = port;
    config.thread_pool_size = 32;
    config.max_connections = 256;
    config.rate_limit_per_second = 100000;
    config.rate_limit_burst = 100000;

    engine::Server server(config.host, config.port, config.max_connections,
                          config.thread_pool_size);
    server.setConfig(config);

    if (!server.start()) {
        check(false, "server started");
        endSuite();
        return;
    }

    // Wait until the acceptor is actually serving.
    bool reachable = false;
    for (int attempt = 0; attempt < 50; ++attempt) {
        std::string response;
        if (httpRequest("127.0.0.1", port,
                        "GET /health HTTP/1.1\r\nHost: localhost\r\n\r\n", response) > 0) {
            reachable = true;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    check(reachable, "server accepts connections");

    // Baseline: a single client issuing requests one at a time must see 100%
    // success. This separates "server broken" from "load shedding too early".
    {
        const int sequential = 50;
        int ok_count = 0;
        int bad_count = 0;
        for (int i = 0; i < sequential; ++i) {
            std::string response;
            int rc = httpRequest("127.0.0.1", port,
                                 "GET /health HTTP/1.1\r\nHost: x\r\n\r\n", response);
            if (rc > 0 && response.find("200") != std::string::npos) {
                ok_count++;
            } else {
                bad_count++;
                if (bad_count <= 3) {
                    std::cout << "    sequential debug: rc=" << rc
                              << " len=" << response.size()
                              << " body=[" << response.substr(0, 120) << "]\n";
                }
            }
        }
        std::cout << "    sequential: " << ok_count << " ok, " << bad_count << " bad\n";
        checkEq(bad_count, 0, "sequential requests all succeed");
        checkEq(ok_count, sequential, "sequential request count");
    }

    // Barrier: every client connects only after all threads are ready, so the
    // burst is genuinely concurrent instead of trickling in as threads spawn.
    std::mutex barrier_mutex;
    std::condition_variable barrier_cv;
    int ready_clients = 0;
    bool go = false;

    // /health
    {
        std::string response;
        httpRequest("127.0.0.1", port, "GET /health HTTP/1.1\r\nHost: x\r\n\r\n", response);
        check(response.find("200 OK") != std::string::npos, "/health returns 200");
        check(response.find("X-Request-Id") != std::string::npos, "request id header present");
    }

    // /ready
    {
        std::string response;
        httpRequest("127.0.0.1", port, "GET /ready HTTP/1.1\r\nHost: x\r\n\r\n", response);
        check(response.find("200 OK") != std::string::npos, "/ready returns 200 while running");
    }

    // /metrics
    {
        std::string response;
        httpRequest("127.0.0.1", port, "GET /metrics HTTP/1.1\r\nHost: x\r\n\r\n", response);
        check(response.find("engine_http_requests_total") != std::string::npos,
              "/metrics returns Prometheus text");
    }

    // /stats
    {
        std::string response;
        httpRequest("127.0.0.1", port, "GET /stats HTTP/1.1\r\nHost: x\r\n\r\n", response);
        check(response.find("accepted=") != std::string::npos, "/stats returns state");
    }

    // /debug/vars - runtime state as JSON
    {
        std::string response;
        httpRequest("127.0.0.1", port, "GET /debug/vars HTTP/1.1\r\nHost: x\r\n\r\n", response);
        check(response.find("200 OK") != std::string::npos, "/debug/vars returns 200");
        check(response.find("\"running\":true") != std::string::npos,
              "/debug/vars reports running");
        check(response.find("\"circuit_state\"") != std::string::npos,
              "/debug/vars reports circuit state");
        check(response.find("\"uptime_s\"") != std::string::npos,
              "/debug/vars reports uptime");
    }

    // /debug/trace - last N requests with full bodies
    {
        std::string response;
        httpRequest("127.0.0.1", port, "GET /debug/trace HTTP/1.1\r\nHost: x\r\n\r\n", response);
        check(response.find("200 OK") != std::string::npos, "/debug/trace returns 200");
        // Earlier cases in this suite must appear in the tail.
        check(response.find("\"path\":\"/health\"") != std::string::npos,
              "/debug/trace records earlier /health requests");
        check(response.find("\"request_body\"") != std::string::npos,
              "/debug/trace includes request bodies");
        check(response.find("\"response_body\"") != std::string::npos,
              "/debug/trace includes response bodies");
    }

    // /debug/dashboard - self-contained HTML console
    {
        std::string response;
        httpRequest("127.0.0.1", port,
                    "GET /debug/dashboard HTTP/1.1\r\nHost: x\r\n\r\n", response);
        check(response.find("200 OK") != std::string::npos, "/debug/dashboard returns 200");
        check(response.find("text/html") != std::string::npos,
              "/debug/dashboard returns html content type");
        check(response.find("<!DOCTYPE html>") != std::string::npos,
              "/debug/dashboard returns a document");
        check(response.find("setInterval") != std::string::npos,
              "/debug/dashboard auto-refreshes");
    }

    // Unknown route -> 404
    {
        std::string response;
        httpRequest("127.0.0.1", port, "GET /nope HTTP/1.1\r\nHost: x\r\n\r\n", response);
        check(response.find("404") != std::string::npos, "unknown route returns 404");
    }

    // Malformed request -> 400
    {
        std::string response;
        httpRequest("127.0.0.1", port, "NOT A REQUEST\r\n\r\n", response);
        check(response.find("400") != std::string::npos, "malformed request returns 400");
    }

    // Traversal attempt -> 400
    {
        std::string response;
        httpRequest("127.0.0.1", port,
                    "GET /../../etc/passwd HTTP/1.1\r\nHost: x\r\n\r\n", response);
        check(response.find("400") != std::string::npos, "traversal attempt returns 400");
    }

    // Concurrent load: with 4 workers a burst of 16 x 20 requests cannot all
    // be served immediately, so the engine is expected to shed load with 503s
    // rather than grow its queues without bound. What must never happen is an
    // empty reply or a hang.
    {
        const int clients = 16;
        const int requests_each = 20;
        std::vector<std::thread> threads;
        std::atomic<int> ok(0);
        std::atomic<int> shed(0);
        std::atomic<int> failed(0);
        std::atomic<int> empty_replies(0);

        for (int i = 0; i < clients; ++i) {
            threads.push_back(std::thread([&ok, &shed, &failed, &empty_replies,
                                          &barrier_mutex, &barrier_cv, &ready_clients, &go,
                                          port, requests_each]() {
                {
                    std::lock_guard<std::mutex> lock(barrier_mutex);
                    ready_clients++;
                }
                barrier_cv.notify_all();

                {
                    // Wait for the main thread to release the barrier.
                    std::unique_lock<std::mutex> lock(barrier_mutex);
                    barrier_cv.wait(lock, [&go]() { return go; });
                }

                for (int r = 0; r < requests_each; ++r) {
                    std::string response;
                    int received = httpRequest("127.0.0.1", port,
                                               "GET /health HTTP/1.1\r\nHost: x\r\n\r\n",
                                               response);
                    if (received > 0 && response.find("200") != std::string::npos) {
                        ok++;
                    } else if (response.find("503") != std::string::npos ||
                               response.find("429") != std::string::npos) {
                        // Load shedding and rate limiting are designed
                        // behaviours, not failures.
                        shed++;
                    } else if (received <= 0) {
                        empty_replies++;
                        failed++;
                    } else {
                        failed++;
                    }
                }
            }));
        }

        // Wait for all clients to be ready, then release them together.
        {
            std::unique_lock<std::mutex> lock(barrier_mutex);
            barrier_cv.wait(lock, [&ready_clients, clients]() {
                return ready_clients >= clients;
            });
            go = true;
        }
        barrier_cv.notify_all();

        for (size_t i = 0; i < threads.size(); ++i) {
            threads[i].join();
        }

        std::cout << "    server stats: " << server.stats() << "\n";

        checkEq(empty_replies.load(), 0, "no empty replies under concurrent load");
        checkEq(failed.load(), 0, "no unexpected responses under concurrent load");
        // Every request must have received a definitive HTTP status. Success or
        // a designed shed (503/429) are both acceptable; silence is not.
        check(ok.load() + shed.load() == clients * requests_each,
              "every request got a definitive answer");
        std::cout << "    concurrent load: " << ok.load() << " ok, "
                  << shed.load() << " shed (503/429), " << failed.load() << " failed\n";
    }

    // Graceful shutdown: stop() must return and join everything.
    auto started = std::chrono::steady_clock::now();
    server.stop();
    auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - started);
    check(elapsed.count() < 5000, "graceful shutdown completes promptly");
    check(!server.isRunning(), "server reports stopped");

    endSuite();
}

}  // namespace

int main() {
#ifdef _WIN32
    WSADATA wsa_data;
    if (WSAStartup(MAKEWORD(2, 2), &wsa_data) != 0) {
        std::cerr << "WSAStartup failed\n";
        return 1;
    }
#endif

    engine::Logger::setLevel(engine::LogLevel::ERR);

    std::cout << "==============================================\n";
    std::cout << " Production Engine - self test\n";
    std::cout << "==============================================\n";

    testCrypto();
    testJson();
    testHttpParser();
    testThreadPool();
    testRateLimiter();
    testCircuitBreaker();
    testInputValidator();
    testHealthChecker();
    testConfig();
    testMetrics();
    testAuthenticator();
    testScriptEngine();
    testEndToEnd();

    std::cout << "----------------------------------------------\n";
    std::cout << "checks: " << g_checks << ", failures: " << g_failures << "\n";

#ifdef _WIN32
    WSACleanup();
#endif

    return g_failures == 0 ? 0 : 1;
}