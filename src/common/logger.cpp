#include "mail/logger.hpp"

#include <chrono>
#include <cstdio>
#include <ctime>
#include <iostream>

#include "mail/strings.hpp"

namespace mail {
LogLevel parseLogLevel(const std::string& text) {
    std::string t = toLower(trim(text));
    if (t == "debug") return LogLevel::Debug;
    if (t == "warn" || t == "warning") return LogLevel::Warn;
    if (t == "error") return LogLevel::Error;
    if (t == "off" || t == "none") return LogLevel::Off;
    return LogLevel::Info;
}

Logger& Logger::instance() {
    static Logger logger;
    return logger;
}

bool Logger::setFile(const std::string& path) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (file_.is_open()) file_.close();
    if (path.empty()) return true;
    file_.open(path, std::ios::app);
    return file_.is_open();
}

void Logger::write(LogLevel level, const std::string& component, const std::string& message) {
    using namespace std::chrono;
    auto now = system_clock::now();
    std::time_t t = system_clock::to_time_t(now);
    long ms = static_cast<long>(duration_cast<milliseconds>(now.time_since_epoch()).count() % 1000);
    std::tm tm{};
    localtime_r(&t, &tm);
    char stamp[32];
    std::strftime(stamp, sizeof stamp, "%Y-%m-%d %H:%M:%S", &tm);

    static const char* names[] = {"DEBUG", "INFO ", "WARN ", "ERROR"};
    char prefix[96];
    std::snprintf(prefix, sizeof prefix, "%s.%03ld [%s] [%s] ", stamp, ms,
                  names[static_cast<int>(level) & 3], component.c_str());

    std::lock_guard<std::mutex> lock(mutex_);
    if (console_) std::cerr << prefix << message << '\n';
    if (file_.is_open()) {
        file_ << prefix << message << '\n';
        file_.flush();
    }

}

}
