#include "hook/patch_live_log.h"

#include "common/bw_logger.h"
#include "common/bw_memory.h"

#include <windows.h>

#include <atomic>
#include <cctype>

namespace bw {

namespace {

using CreateFileAFn = HANDLE(WINAPI*)(
    LPCSTR,
    DWORD,
    DWORD,
    LPSECURITY_ATTRIBUTES,
    DWORD,
    DWORD,
    HANDLE
);

std::atomic<bool> g_installed{false};
std::atomic<bool> g_rotated{false};
std::atomic<CreateFileAFn> g_origCreateFileA{nullptr};

bool EqualsIgnoreCaseAscii(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        const auto ca = static_cast<unsigned char>(a[i]);
        const auto cb = static_cast<unsigned char>(b[i]);
        if (std::tolower(ca) != std::tolower(cb)) return false;
    }
    return true;
}

CreateFileAFn ResolveKernelCreateFileA() {
    HMODULE kernel32 = GetModuleHandleW(L"kernel32.dll");
    if (!kernel32) return nullptr;
    return reinterpret_cast<CreateFileAFn>(GetProcAddress(kernel32, "CreateFileA"));
}

HANDLE WINAPI HookedCreateFileA(
    LPCSTR lpFileName,
    DWORD dwDesiredAccess,
    DWORD dwShareMode,
    LPSECURITY_ATTRIBUTES lpSecurityAttributes,
    DWORD dwCreationDisposition,
    DWORD dwFlagsAndAttributes,
    HANDLE hTemplateFile
) {
    if (ShouldInterceptTraceLogCreate(
            lpFileName,
            static_cast<uint32_t>(dwDesiredAccess),
            static_cast<uint32_t>(dwShareMode),
            static_cast<uint32_t>(dwCreationDisposition))) {
        bool expected = false;
        if (g_rotated.compare_exchange_strong(expected, true)) {
            const std::string prevPath = BuildPrevLogPath(lpFileName);
            if (!prevPath.empty()) {
                if (CopyFileA(lpFileName, prevPath.c_str(), FALSE)) {
                    BW_LOG_INFO("LiveLog: rotated previous log to %s", prevPath.c_str());
                }
            }
        }
        dwShareMode |= FILE_SHARE_READ;
    }

    CreateFileAFn orig = g_origCreateFileA.load(std::memory_order_acquire);
    if (!orig) {
        orig = ResolveKernelCreateFileA();
    }
    if (!orig) {
        SetLastError(ERROR_PROC_NOT_FOUND);
        return INVALID_HANDLE_VALUE;
    }

    return orig(
        lpFileName,
        dwDesiredAccess,
        dwShareMode,
        lpSecurityAttributes,
        dwCreationDisposition,
        dwFlagsAndAttributes,
        hTemplateFile
    );
}

} // namespace

bool IsTraceLogPath(std::string_view path) {
    if (path.empty()) return false;
    const size_t slash = path.find_last_of("\\/");
    const std::string_view base = (slash != std::string_view::npos) ? path.substr(slash + 1) : path;
    return EqualsIgnoreCaseAscii(base, "tracefile.log");
}

std::string BuildPrevLogPath(std::string_view logPath) {
    const size_t slash = logPath.find_last_of("\\/");
    std::string out;
    if (slash != std::string_view::npos) {
        out.assign(logPath.substr(0, slash + 1));
    }
    out += "tracefile.prev.log";
    return out;
}

bool ShouldInterceptTraceLogCreate(
    const char* fileName,
    uint32_t desiredAccess,
    uint32_t shareMode,
    uint32_t creationDisposition
) {
    if (!fileName) return false;
    if (creationDisposition != CREATE_ALWAYS) return false;
    if ((desiredAccess & GENERIC_WRITE) == 0) return false;
    if (shareMode != 0) return false;
    return IsTraceLogPath(fileName);
}

bool InstallLiveLogPatch(const Config& cfg) {
    if (!cfg.liveLog) {
        BW_LOG_INFO("LiveLog: disabled via soa_bw.ini ([General] LiveLog=0).");
        return false;
    }

    bool expected = false;
    if (!g_installed.compare_exchange_strong(expected, true)) {
        return true;
    }

    g_rotated.store(false, std::memory_order_release);
    // Pre-populate fallback before modifying the IAT so any concurrent call is safe.
    g_origCreateFileA.store(ResolveKernelCreateFileA(), std::memory_order_release);

    void* orig = nullptr;
    if (!PatchIatSlot(
            GetModuleHandleW(nullptr),
            "KERNEL32.dll",
            "CreateFileA",
            reinterpret_cast<void*>(&HookedCreateFileA),
            &orig)) {
        g_origCreateFileA.store(nullptr, std::memory_order_release);
        g_installed.store(false, std::memory_order_release);
        BW_LOG_WARN("LiveLog: failed to patch KERNEL32!CreateFileA IAT slot.");
        return false;
    }

    if (orig) {
        g_origCreateFileA.store(reinterpret_cast<CreateFileAFn>(orig), std::memory_order_release);
    }
    BW_LOG_INFO("LiveLog: IAT hook installed on KERNEL32!CreateFileA.");
    return true;
}

void UninstallLiveLogPatch() {
    if (!g_installed.exchange(false, std::memory_order_acq_rel)) {
        return;
    }

    CreateFileAFn orig = g_origCreateFileA.load(std::memory_order_acquire);
    if (orig) {
        if (!PatchIatSlot(
                GetModuleHandleW(nullptr),
                "KERNEL32.dll",
                "CreateFileA",
                reinterpret_cast<void*>(orig),
                nullptr)) {
            g_installed.store(true, std::memory_order_release);
            BW_LOG_WARN(
                "LiveLog: failed to restore KERNEL32!CreateFileA IAT slot; keeping original target active."
            );
            return;
        }
        g_origCreateFileA.store(nullptr, std::memory_order_release);
    }
    g_rotated.store(false, std::memory_order_release);
}

} // namespace bw
