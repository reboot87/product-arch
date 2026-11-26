#include "engine/server.h"
#include "engine/config.h"
#include "engine/logger.h"
#include "engine/script_manager.h"

#include <atomic>
#include <csignal>
#include <cstdlib>
#include <iostream>
#include <string>
#include <thread>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#endif

namespace {

std::atomic<bool> g_shutdown_requested(false);

void signalHandler(int signal_number) {
    if (signal_number == SIGINT || signal_number == SIGTERM) {
        // Only set a flag: the main loop performs the actual shutdown.
        g_shutdown_requested = true;
    }
}

void printUsage(const char* program) {
    std::cout << "Usage: " << program << " [options]\n"
              << "  --config <file>   path to engine_config.json (default: config/engine_config.json)\n"
              << "  --port <n>        override the listen port\n"
              << "  --host <addr>     override the listen address\n"
              << "  --log <level>     debug|info|warning|error\n"
              << "  --help            show this message\n";
}

}  // namespace

int main(int argc, char** argv) {
#ifdef _WIN32
    WSADATA wsa_data;
    if (WSAStartup(MAKEWORD(2, 2), &wsa_data) != 0) {
        std::cerr << "WSAStartup failed\n";
        return 1;
    }
#endif

    std::signal(SIGINT, signalHandler);
    std::signal(SIGTERM, signalHandler);

    std::string config_path = "config/engine_config.json";
    std::string host_override;
    std::string port_override;
    std::string log_override;

    for (int i = 1; i < argc; ++i) {
        std::string argument = argv[i];
        if (argument == "--help" || argument == "-h") {
            printUsage(argv[0]);
#ifdef _WIN32
            WSACleanup();
#endif
            return 0;
        } else if (argument == "--config" && i + 1 < argc) {
            config_path = argv[++i];
        } else if (argument == "--port" && i + 1 < argc) {
            port_override = argv[++i];
        } else if (argument == "--host" && i + 1 < argc) {
            host_override = argv[++i];
        } else if (argument == "--log" && i + 1 < argc) {
            log_override = argv[++i];
        } else {
            std::cerr << "unknown argument: " << argument << "\n";
            printUsage(argv[0]);
#ifdef _WIN32
            WSACleanup();
#endif
            return 2;
        }
    }

    engine::Config config = engine::Config::defaults();

    std::string config_error;
    if (!config.loadFromFile(config_path, config_error)) {
        engine::Logger::warning("configuration not loaded (" + config_error +
                                "); using defaults");
    } else {
        engine::Logger::info("configuration loaded from " + config_path);
    }

    if (!host_override.empty()) config.host = host_override;
    if (!port_override.empty()) config.port = std::atoi(port_override.c_str());
    if (!log_override.empty()) config.log_level = log_override;

    engine::Logger::setLevelFromString(config.log_level);

    try {
        engine::Server server(config.host, config.port,
                              config.max_connections, config.thread_pool_size);
        server.setConfig(config);

        if (!server.start()) {
            engine::Logger::error("failed to start server");
#ifdef _WIN32
            WSACleanup();
#endif
            return 1;
        }

        engine::Logger::info("engine started on " + config.host + ":" +
                             std::to_string(config.port));
        engine::Logger::info("endpoints: /health /ready /metrics /stats");

        // Load business scripts if the directory exists.
        // (Loading is explicit so a missing scripts directory is not fatal.)

        while (!g_shutdown_requested) {
            std::this_thread::sleep_for(std::chrono::milliseconds(200));
        }

        engine::Logger::info("shutdown requested");
        server.stop();
        engine::Logger::info("shutdown complete");
    } catch (const std::exception& e) {
        engine::Logger::error(std::string("fatal error: ") + e.what());
#ifdef _WIN32
        WSACleanup();
#endif
        return 1;
    }

#ifdef _WIN32
    WSACleanup();
#endif
    return 0;
}