#include "common/bw_logger.h"

#include <windows.h>

#include <cstdarg>
#include <cstdio>
#include <mutex>

namespace bw {

namespace {
std::mutex g_logMutex;
FILE* g_logFile = nullptr;

const char* LevelTag(LogLevel level) {
    switch (level) {
        case LogLevel::Debug: return "DEBUG";
        case LogLevel::Info:  return "INFO ";
        case LogLevel::Warn:  return "WARN ";
        case LogLevel::Error: return "ERROR";
    }
    return "INFO ";
}
} // namespace

void Logger::Init(const std::wstring& logFilePath) {
    std::lock_guard<std::mutex> lock(g_logMutex);
    if (g_logFile) {
        std::fclose(g_logFile);
        g_logFile = nullptr;
    }
    g_logFile = _wfopen(logFilePath.c_str(), L"w");
    if (g_logFile) {
        std::setvbuf(g_logFile, nullptr, _IONBF, 0);
    }
}

void Logger::Shutdown() {
    std::lock_guard<std::mutex> lock(g_logMutex);
    if (g_logFile) {
        std::fflush(g_logFile);
        std::fclose(g_logFile);
        g_logFile = nullptr;
    }
}

void Logger::Write(LogLevel level, const char* fmt, ...) {
    std::lock_guard<std::mutex> lock(g_logMutex);

    SYSTEMTIME st{};
    GetLocalTime(&st);

    char msg[2048]{};
    if (fmt != nullptr) {
        va_list args;
        va_start(args, fmt);
        const int formatted = std::vsnprintf(msg, sizeof(msg), fmt, args);
        va_end(args);
        if (formatted < 0) {
            msg[sizeof(msg) - 1] = '\0';
        }
    }

    char line[2200]{};
    std::snprintf(
        line, sizeof(line),
        "[%02u:%02u:%02u.%03u] [%s] %s\n",
        st.wHour, st.wMinute, st.wSecond, st.wMilliseconds,
        LevelTag(level), msg
    );

    if (g_logFile) {
        std::fputs(line, g_logFile);
    }
    OutputDebugStringA(line);
}

} // namespace bw
