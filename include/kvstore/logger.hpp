#pragma once

#include "kvstore/config.hpp"

#include <mutex>
#include <string>

namespace kvstore {

class Logger {
public:
    static Logger& instance();

    void set_level(LogLevel level);
    LogLevel level() const;

    void log(LogLevel lvl, const std::string& msg);
    void debug(const std::string& msg);
    void info(const std::string& msg);
    void warn(const std::string& msg);
    void error(const std::string& msg);

private:
    Logger() = default;
    mutable std::mutex mu_;
    LogLevel level_ = LogLevel::Info;
};

}  // namespace kvstore
