#include "engine/logger.h"
#include "engine/json.h"

#include <chrono>
#include <iomanip>
#include <iostream>
#include <sstream>

namespace engine {

std::mutex Logger::log_mutex_;
LogLevel Logger::level_ = LogLevel::INFO;

namespace {

std::string timestamp() {
    using namespace std::chrono;
    system_clock::time_point now = system_clock::now();
    std::time_t seconds = system_clock::to_time_t(now);
    long long millis = static_cast<long long>(
        duration_cast<milliseconds>(now.time_since_epoch()).count() % 1000);

    std::tm tm_value;
#ifdef _WIN32
    localtime_s(&tm_value, &seconds);
#else
    localtime_r(&seconds, &tm_value);
#endif

    std::ostringstream ss;
    ss << std::put_time(&tm_value, "%Y-%m-%dT%H:%M:%S");
    ss << '.' << std::setfill('0') << std::setw(3) << millis;
    return ss.str();
}

}  // namespace

void Logger::setLevel(LogLevel level) {
    std::lock_guard<std::mutex> lock(log_mutex_);
    level_ = level;
}

LogLevel Logger::level() {
    std::lock_guard<std::mutex> lock(log_mutex_);
    return level_;
}

void Logger::setLevelFromString(const std::string& name) {
    LogLevel parsed = LogLevel::INFO;
    if (name == "debug" || name == "DEBUG" || name == "Debug") {
        parsed = LogLevel::DEBUG;
    } else if (name == "info" || name == "INFO" || name == "Info") {
        parsed = LogLevel::INFO;
    } else if (name == "warning" || name == "warn" || name == "WARN" || name == "WARNING") {
        parsed = LogLevel::WARNING;
    } else if (name == "error" || name == "ERROR" || name == "Error") {
        parsed = LogLevel::ERR;
    } else {
        return;
    }
    setLevel(parsed);
}

const char* logLevelName(LogLevel level) {
    switch (level) {
        case LogLevel::DEBUG: return "debug";
        case LogLevel::INFO: return "info";
        case LogLevel::WARNING: return "warn";
        case LogLevel::ERR: return "error";
    }
    return "info";
}

std::string Logger::levelToString(LogLevel level) {
    const char* name = logLevelName(level);
    std::string upper;
    upper.reserve(8);
    for (const char* c = name; *c != '\0'; ++c) {
        char ch = *c;
        if (ch >= 'a' && ch <= 'z') {
            ch = static_cast<char>(ch - 'a' + 'A');
        }
        upper.push_back(ch);
    }
    return upper;
}

void Logger::debug(const std::string& message) {
    log(LogLevel::DEBUG, message, std::map<std::string, std::string>());
}

void Logger::info(const std::string& message) {
    log(LogLevel::INFO, message, std::map<std::string, std::string>());
}

void Logger::warning(const std::string& message) {
    log(LogLevel::WARNING, message, std::map<std::string, std::string>());
}

void Logger::error(const std::string& message) {
    log(LogLevel::ERR, message, std::map<std::string, std::string>());
}

void Logger::log(LogLevel level,
                 const std::string& message,
                 const std::map<std::string, std::string>& fields) {
    write(level, message, fields);
}

void Logger::write(LogLevel level,
                   const std::string& message,
                   const std::map<std::string, std::string>& fields) {
    std::lock_guard<std::mutex> lock(log_mutex_);
    if (level < level_) {
        return;
    }

    std::ostringstream line;
    line << "{\"ts\":\"" << timestamp() << "\","
         << "\"level\":\"" << levelToString(level) << "\","
         << "\"msg\":\"" << json::escapeString(message) << "\"";

    for (std::map<std::string, std::string>::const_iterator it = fields.begin();
         it != fields.end(); ++it) {
        line << ",\"" << json::escapeString(it->first) << "\":\""
             << json::escapeString(it->second) << "\"";
    }
    line << "}";

    std::cout << line.str() << std::endl;
}

void Logger::flush() {
    std::lock_guard<std::mutex> lock(log_mutex_);
    std::cout.flush();
}

}  // namespace engine