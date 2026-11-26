#include "engine/config.h"

#include "engine/json.h"

#include <fstream>
#include <sstream>

namespace engine {

namespace {

int readInt(const engine::json::Value& object, const char* key, int fallback) {
    const engine::json::Value* value = object.find(key);
    if (value == nullptr) {
        return fallback;
    }
    return static_cast<int>(value->asInt(static_cast<long long>(fallback)));
}

bool readBool(const engine::json::Value& object, const char* key, bool fallback) {
    const engine::json::Value* value = object.find(key);
    if (value == nullptr) {
        return fallback;
    }
    return value->asBool(fallback);
}

std::string readString(const engine::json::Value& object, const char* key,
                       const std::string& fallback) {
    const engine::json::Value* value = object.find(key);
    if (value == nullptr) {
        return fallback;
    }
    return value->asString(fallback);
}

}  // namespace

Config Config::defaults() {
    Config config;
    return config;
}

bool Config::loadFromJson(const std::string& text, std::string& error) {
    engine::json::Value root;
    if (!engine::json::Value::parse(text, root, error)) {
        return false;
    }
    if (!root.isObject()) {
        error = "configuration root must be an object";
        return false;
    }

    const engine::json::Value* server = root.find("server");
    if (server != nullptr && server->isObject()) {
        host = readString(*server, "host", host);
        port = readInt(*server, "port", port);
        max_connections = readInt(*server, "max_connections", max_connections);
        thread_pool_size = readInt(*server, "thread_pool_size", thread_pool_size);
        request_timeout_ms = readInt(*server, "request_timeout_ms", request_timeout_ms);
        queue_capacity = readInt(*server, "queue_capacity", queue_capacity);
        script_directory = readString(*server, "script_directory", script_directory);
    }

    const engine::json::Value* security = root.find("security");
    if (security != nullptr && security->isObject()) {
        enable_auth = readBool(*security, "enable_auth", enable_auth);
        api_key = readString(*security, "api_key", api_key);
        jwt_secret = readString(*security, "jwt_secret", jwt_secret);

        // Flat keys (documented schema): security.rate_limit_per_second.
        rate_limit_per_second =
            readInt(*security, "rate_limit_per_second", rate_limit_per_second);
        rate_limit_burst = readInt(*security, "rate_limit_burst", rate_limit_burst);

        // Legacy nested object: security.rate_limit.{requests_per_second,burst_size}.
        const engine::json::Value* rate = security->find("rate_limit");
        if (rate != nullptr && rate->isObject()) {
            rate_limit_per_second =
                readInt(*rate, "requests_per_second", rate_limit_per_second);
            rate_limit_burst = readInt(*rate, "burst_size", rate_limit_burst);
            // Tolerate flat keys inside the nested object too.
            rate_limit_per_second =
                readInt(*rate, "rate_limit_per_second", rate_limit_per_second);
            rate_limit_burst = readInt(*rate, "rate_limit_burst", rate_limit_burst);
        }
    }

    const engine::json::Value* resilience = root.find("resilience");
    if (resilience != nullptr && resilience->isObject()) {
        // Documented schema keeps the "circuit_" prefix; the short aliases are
        // accepted as well so both spellings keep working.
        circuit_failure_threshold =
            readInt(*resilience, "circuit_failure_threshold", circuit_failure_threshold);
        circuit_failure_threshold =
            readInt(*resilience, "failure_threshold", circuit_failure_threshold);
        circuit_success_threshold =
            readInt(*resilience, "circuit_success_threshold", circuit_success_threshold);
        circuit_success_threshold =
            readInt(*resilience, "success_threshold", circuit_success_threshold);
        circuit_open_ms = readInt(*resilience, "circuit_open_ms", circuit_open_ms);
        circuit_open_ms = readInt(*resilience, "open_duration_ms", circuit_open_ms);
    }

    const engine::json::Value* observability = root.find("observability");
    if (observability != nullptr && observability->isObject()) {
        log_level = readString(*observability, "log_level", log_level);
        metrics_enabled = readBool(*observability, "metrics_enabled", metrics_enabled);
    }

    // Guard against nonsensical values that would break the runtime.
    if (port < 1 || port > 65535) {
        error = "port out of range";
        return false;
    }
    if (max_connections < 1) {
        error = "max_connections must be positive";
        return false;
    }
    if (thread_pool_size < 1) {
        error = "thread_pool_size must be positive";
        return false;
    }
    if (queue_capacity < 1) {
        error = "queue_capacity must be positive";
        return false;
    }
    if (request_timeout_ms < 1) {
        error = "request_timeout_ms must be positive";
        return false;
    }
    if (rate_limit_per_second < 1) {
        error = "rate_limit_per_second must be positive";
        return false;
    }
    if (rate_limit_burst < 1) {
        error = "rate_limit_burst must be positive";
        return false;
    }
    return true;
}

bool Config::loadFromFile(const std::string& path, std::string& error) {
    std::ifstream file(path.c_str());
    if (!file) {
        error = "cannot open configuration file: " + path;
        return false;
    }
    std::ostringstream buffer;
    buffer << file.rdbuf();
    return loadFromJson(buffer.str(), error);
}

}  // namespace engine