#pragma once

#include <string>

namespace bw {

enum class LogLevel {
    Debug,
    Info,
    Warn,
    Error,
};

class Logger {
public:
    static void Init(const std::wstring& logFilePath);
    static void Shutdown();
    static void Write(LogLevel level, const char* fmt, ...);
};

} // namespace bw

#define BW_LOG_DEBUG(...) ::bw::Logger::Write(::bw::LogLevel::Debug, __VA_ARGS__)
#define BW_LOG_INFO(...)  ::bw::Logger::Write(::bw::LogLevel::Info,  __VA_ARGS__)
#define BW_LOG_WARN(...)  ::bw::Logger::Write(::bw::LogLevel::Warn,  __VA_ARGS__)
#define BW_LOG_ERROR(...) ::bw::Logger::Write(::bw::LogLevel::Error, __VA_ARGS__)
