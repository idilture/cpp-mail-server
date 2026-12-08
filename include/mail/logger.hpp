#pragma once

#include <atomic>
#include <fstream>
#include <mutex>
#include <sstream>
#include <string>

namespace mail {
enum class LogLevel { Debug = 0, Info = 1, Warn = 2, Error = 3, Off = 4 };

LogLevel parseLogLevel(const std::string& text);

class Logger {
public:
    static Logger& instance();
    void setLevel(LogLevel level) { level_ = static_cast<int>(level); }
    LogLevel level() const { return static_cast<LogLevel>(level_.load()); }
    bool enabled(LogLevel level) const { return static_cast<int>(level) >= level_.load(); }
    bool setFile(const std::string& path);
    void setConsole(bool enabled) { console_ = enabled; }
    void write(LogLevel level, const std::string& component, const std::string& message);

private:
    Logger() = default;
    std::mutex mutex_;
    std::ofstream file_;
    std::atomic<int> level_{static_cast<int>(LogLevel::Info)};
    std::atomic<bool> console_{true};
};

}

#define MAIL_LOG(lvl, component, expr) \
    do { \
        if (::mail::Logger::instance().enabled(::mail::LogLevel::lvl)) { \
            std::ostringstream mail_log_os_; \
            mail_log_os_ << expr; \
            ::mail::Logger::instance().write(::mail::LogLevel::lvl, component, \
                                             mail_log_os_.str()); \
        } \
    } while (0)
