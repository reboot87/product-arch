#pragma once

// Configuration loading.
//
// Configuration is externalised (config/engine_config.json) so operators tune
// limits, ports and security without a rebuild. The parser is the in-tree JSON
// implementation, so there is no third-party dependency.

#include <string>

namespace engine {

struct Config {
    // server
    std::string host = "0.0.0.0";
    int port = 8080;
    int max_connections = 10000;
    int thread_pool_size = 8;
    int request_timeout_ms = 30000;
    int queue_capacity = 1024;
    std::string script_directory = "scripts";

    // security
    bool enable_auth = false;
    std::string api_key;
    std::string jwt_secret;
    int rate_limit_per_second = 100;
    int rate_limit_burst = 200;

    // resilience
    int circuit_failure_threshold = 5;
    int circuit_success_threshold = 2;
    int circuit_open_ms = 30000;

    // observability
    std::string log_level = "info";
    bool metrics_enabled = true;

    // Load from a JSON file. Returns false and fills `error` on failure.
    bool loadFromFile(const std::string& path, std::string& error);

    // Parse from an in-memory JSON document.
    bool loadFromJson(const std::string& text, std::string& error);

    // Defaults used when no configuration file is supplied.
    static Config defaults();
};

}  // namespace engine