#pragma once

// Structured JSON logger.
//
// Every log line is a single JSON object so it can be shipped directly to
// Elasticsearch / Loki / CloudWatch without a parsing agent:
//   {"ts":"2026-01-01T12:00:00.123","level":"INFO","msg":"server started"}
//
// Level names are provided through a function instead of enumerators: MSVC's
// <combaseapi.h> defines an ERROR macro, so an enumerator named ERROR cannot
// be used as a name.

#include <map>
#include <mutex>
#include <string>

namespace engine {

// The Windows SDK (via <windows.h>, pulled in by <winsock2.h>) defines ERROR
// as a macro, so LogLevel must not have an ERROR enumerator. The names below
// are deliberately uppercase to stay clear of the Windows macro namespace.
enum class LogLevel { DEBUG, INFO, WARNING, ERR };
constexpr LogLevel LOG_LEVEL_DEBUG = LogLevel::DEBUG;
constexpr LogLevel LOG_LEVEL_INFO = LogLevel::INFO;
constexpr LogLevel LOG_LEVEL_WARNING = LogLevel::WARNING;
constexpr LogLevel LOG_LEVEL_ERR = LogLevel::ERR;

// "debug" | "info" | "warn" | "error"
const char* logLevelName(LogLevel level);

class Logger {
public:
    // Configure the minimum level that is emitted (default INFO).
    static void setLevel(LogLevel level);
    static LogLevel level();
    // "debug" / "info" / "warning" / "error"; unknown values keep the level.
    static void setLevelFromString(const std::string& name);
    static std::string levelToString(LogLevel level);

    static void debug(const std::string& message);
    static void info(const std::string& message);
    static void warning(const std::string& message);
    static void error(const std::string& message);

    // Emit a message with additional structured fields.
    static void log(LogLevel level,
                    const std::string& message,
                    const std::map<std::string, std::string>& fields);

    // Flush the underlying stream.
    static void flush();

private:
    static void write(LogLevel level,
                      const std::string& message,
                      const std::map<std::string, std::string>& fields);

    static std::mutex log_mutex_;
    static LogLevel level_;
};

}  // namespace engine