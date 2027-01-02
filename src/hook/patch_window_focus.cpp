#include "hook/patch_window_focus.h"

#include "common/bw_aob.h"
#include "common/bw_logger.h"
#include "common/bw_memory.h"
#include "common/bw_signatures.h"

#include <MinHook.h>
#include <intrin.h>
#include <windows.h>

#include <atomic>
#include <cstring>

#pragma intrinsic(_ReturnAddress)

namespace bw {

namespace {

// Verified offsets on the engine's DirectXApp object (identical in RU & EN v1.1.2.178).
constexpr size_t kOffsetParentHwnd = 0x80;
constexpr size_t kOffsetFullscreenFlag = 0xC5;

constexpr int32_t kFallbackWidth = 800;
constexpr int32_t kFallbackHeight = 600;
constexpr int32_t kMinValidWidth = 320;
constexpr int32_t kMinValidHeight = 240;
constexpr int32_t kMinTargetWidth = 640;
constexpr int32_t kMinTargetHeight = 480;
constexpr int32_t kMaxValidDimension = 16384;

constexpr const char* kSettingsRegSubKey =
    "Software\\Silver Style Entertainment\\Soldiers of Anarchy\\Settings";

using SetupWindowFn = HRESULT(__thiscall*)(void* self);

using CreateWindowExAFn = HWND(WINAPI*)(
    DWORD dwExStyle,
    LPCSTR lpClassName,
    LPCSTR lpWindowName,
    DWORD dwStyle,
    int X,
    int Y,
    int nWidth,
    int nHeight,
    HWND hWndParent,
    HMENU hMenu,
    HINSTANCE hInstance,
    LPVOID lpParam
);

using ShowWindowFn = BOOL(WINAPI*)(HWND hWnd, int nCmdShow);
using SetWindowLongAFn = LONG(WINAPI*)(HWND hWnd, int nIndex, LONG dwNewLong);

std::atomic<bool> g_installed{false};
std::atomic<DisplayMode> g_displayMode{DisplayMode::Borderless};
std::atomic<bool> g_keepFocus{true};
std::atomic<HWND> g_mainHwnd{nullptr};

void* g_setupWindowTarget = nullptr;
std::atomic<SetupWindowFn> g_origSetupWindow{nullptr};
std::atomic<CreateWindowExAFn> g_origCreateWindowExA{nullptr};
std::atomic<ShowWindowFn> g_origShowWindow{nullptr};
std::atomic<SetWindowLongAFn> g_origSetWindowLongA{nullptr};

bool g_createWindowPatched = false;
bool g_showWindowPatched = false;
bool g_setWindowLongPatched = false;

std::atomic<uintptr_t> g_createWindowReturnAddr{0};
std::atomic<uintptr_t> g_minimize1ReturnAddr{0};
std::atomic<uintptr_t> g_minimize2ReturnAddr{0};
std::atomic<uintptr_t> g_wmActivateAppStyleReturnAddr{0};
std::atomic<uintptr_t> g_wmSizeStyleReturnAddr{0};

std::atomic<bool> g_loggedMinimizeSuppressed{false};
std::atomic<bool> g_loggedStyleSuppressed{false};

thread_local bool t_inMainSetupWindow = false;

struct SetupWindowScopeGuard {
    bool previous;
    explicit SetupWindowScopeGuard(bool active) : previous(t_inMainSetupWindow) {
        t_inMainSetupWindow = active;
    }
    ~SetupWindowScopeGuard() {
        t_inMainSetupWindow = previous;
    }
    SetupWindowScopeGuard(const SetupWindowScopeGuard&) = delete;
    SetupWindowScopeGuard& operator=(const SetupWindowScopeGuard&) = delete;
};

bool IsValidRegistryResolution(int32_t w, int32_t h) {
    return w >= kMinValidWidth && h >= kMinValidHeight &&
           w <= kMaxValidDimension && h <= kMaxValidDimension;
}

bool IsValidPassedDimension(int32_t v) {
    return v > 0 && v != CW_USEDEFAULT && v <= kMaxValidDimension;
}

bool ReadRegistryDisplayResolution(int32_t& widthOut, int32_t& heightOut) {
    widthOut = 0;
    heightOut = 0;

    HKEY hKey = nullptr;
    if (RegOpenKeyExA(HKEY_CURRENT_USER, kSettingsRegSubKey, 0, KEY_READ, &hKey) != ERROR_SUCCESS) {
        return false;
    }

    DWORD width = 0;
    DWORD height = 0;
    DWORD typeW = 0;
    DWORD typeH = 0;
    DWORD sizeW = sizeof(width);
    DWORD sizeH = sizeof(height);

    const LONG resW = RegQueryValueExA(
        hKey, "DisplayModeWidth", nullptr, &typeW, reinterpret_cast<LPBYTE>(&width), &sizeW);
    const LONG resH = RegQueryValueExA(
        hKey, "DisplayModeHeight", nullptr, &typeH, reinterpret_cast<LPBYTE>(&height), &sizeH);
    RegCloseKey(hKey);

    if (resW != ERROR_SUCCESS || resH != ERROR_SUCCESS ||
        typeW != REG_DWORD || typeH != REG_DWORD) {
        return false;
    }

    const auto w = static_cast<int32_t>(width);
    const auto h = static_cast<int32_t>(height);
    if (!IsValidRegistryResolution(w, h)) {
        return false;
    }

    widthOut = w;
    heightOut = h;
    return true;
}

template <typename Fn>
Fn ResolveUser32Proc(const char* name) {
    HMODULE user32 = GetModuleHandleW(L"user32.dll");
    if (!user32) return nullptr;
    return reinterpret_cast<Fn>(GetProcAddress(user32, name));
}

HRESULT __fastcall HookedSetupWindow(void* self, void* /*edx*/) {
    bool isStandaloneMain = false;
    if (self) {
        HWND parentHwnd = nullptr;
        std::memcpy(&parentHwnd, static_cast<const uint8_t*>(self) + kOffsetParentHwnd, sizeof(parentHwnd));
        isStandaloneMain = (parentHwnd == nullptr);
    }

    const DisplayMode mode = g_displayMode.load(std::memory_order_acquire);
    if (isStandaloneMain && mode != DisplayMode::Fullscreen) {
        // Clear fullscreen flag so DirectDraw uses non-exclusive cooperative level and Blt.
        *(static_cast<uint8_t*>(self) + kOffsetFullscreenFlag) = 0;
    }

    SetupWindowScopeGuard scopeGuard(isStandaloneMain);

    SetupWindowFn orig = g_origSetupWindow.load(std::memory_order_acquire);
    if (!orig) {
        return E_FAIL;
    }
    return orig(self);
}

HWND WINAPI HookedCreateWindowExA(
    DWORD dwExStyle,
    LPCSTR lpClassName,
    LPCSTR lpWindowName,
    DWORD dwStyle,
    int X,
    int Y,
    int nWidth,
    int nHeight,
    HWND hWndParent,
    HMENU hMenu,
    HINSTANCE hInstance,
    LPVOID lpParam
) {
    const uintptr_t retAddr = reinterpret_cast<uintptr_t>(_ReturnAddress());
    const bool intercept = ShouldInterceptMainWindowCreate(
        t_inMainSetupWindow,
        retAddr,
        g_createWindowReturnAddr.load(std::memory_order_acquire),
        static_cast<uint32_t>(dwStyle),
        hWndParent
    );

    if (intercept) {
        const DisplayMode mode = g_displayMode.load(std::memory_order_acquire);
        if (mode != DisplayMode::Fullscreen) {
            const MonitorMetrics metrics = QueryPrimaryMonitorMetrics();
            int32_t regW = 0;
            int32_t regH = 0;
            ReadRegistryDisplayResolution(regW, regH);

            const WindowCreateParams input{
                static_cast<uint32_t>(dwExStyle),
                static_cast<uint32_t>(dwStyle),
                static_cast<int32_t>(X),
                static_cast<int32_t>(Y),
                static_cast<int32_t>(nWidth),
                static_cast<int32_t>(nHeight)
            };
            const WindowCreateParams out = ComputeWindowCreateParams(
                mode,
                input,
                metrics,
                regW,
                regH,
                hMenu != nullptr
            );

            dwExStyle = static_cast<DWORD>(out.exStyle);
            dwStyle = static_cast<DWORD>(out.style);
            X = static_cast<int>(out.x);
            Y = static_cast<int>(out.y);
            nWidth = static_cast<int>(out.width);
            nHeight = static_cast<int>(out.height);
        }
    }

    CreateWindowExAFn orig = g_origCreateWindowExA.load(std::memory_order_acquire);
    if (!orig) {
        orig = ResolveUser32Proc<CreateWindowExAFn>("CreateWindowExA");
    }
    if (!orig) {
        SetLastError(ERROR_PROC_NOT_FOUND);
        return nullptr;
    }

    // Note: lpClassName may be an ATOM (HIWORD == 0); forward untouched without dereferencing.
    HWND hwnd = orig(
        dwExStyle,
        lpClassName,
        lpWindowName,
        dwStyle,
        X,
        Y,
        nWidth,
        nHeight,
        hWndParent,
        hMenu,
        hInstance,
        lpParam
    );

    if (intercept && hwnd != nullptr) {
        g_mainHwnd.store(hwnd, std::memory_order_release);
        BW_LOG_INFO(
            "WindowFocus: main HWND=0x%08X created (mode=%s, style=0x%08X, exStyle=0x%08X, rect=%d,%d %dx%d).",
            static_cast<unsigned>(reinterpret_cast<uintptr_t>(hwnd)),
            DisplayModeName(g_displayMode.load(std::memory_order_acquire)),
            static_cast<unsigned>(dwStyle),
            static_cast<unsigned>(dwExStyle),
            X,
            Y,
            nWidth,
            nHeight
        );
    }

    return hwnd;
}

BOOL WINAPI HookedShowWindow(HWND hWnd, int nCmdShow) {
    const uintptr_t retAddr = reinterpret_cast<uintptr_t>(_ReturnAddress());
    if (ShouldSuppressShowWindow(
            g_keepFocus.load(std::memory_order_acquire),
            g_mainHwnd.load(std::memory_order_acquire),
            hWnd,
            nCmdShow,
            retAddr,
            g_minimize1ReturnAddr.load(std::memory_order_acquire),
            g_minimize2ReturnAddr.load(std::memory_order_acquire))) {
        if (!g_loggedMinimizeSuppressed.exchange(true, std::memory_order_relaxed)) {
            BW_LOG_INFO(
                "WindowFocus: suppressed SW_MINIMIZE on main HWND (ret=0x%08X).",
                static_cast<unsigned>(retAddr)
            );
        }
        return TRUE;
    }

    ShowWindowFn orig = g_origShowWindow.load(std::memory_order_acquire);
    if (!orig) {
        orig = ResolveUser32Proc<ShowWindowFn>("ShowWindow");
    }
    if (!orig) {
        SetLastError(ERROR_PROC_NOT_FOUND);
        return FALSE;
    }
    return orig(hWnd, nCmdShow);
}

LONG WINAPI HookedSetWindowLongA(HWND hWnd, int nIndex, LONG dwNewLong) {
    const uintptr_t retAddr = reinterpret_cast<uintptr_t>(_ReturnAddress());
    if (ShouldSuppressSetWindowLongStyle(
            g_keepFocus.load(std::memory_order_acquire),
            g_displayMode.load(std::memory_order_acquire),
            g_mainHwnd.load(std::memory_order_acquire),
            hWnd,
            nIndex,
            static_cast<int32_t>(dwNewLong),
            retAddr,
            g_wmActivateAppStyleReturnAddr.load(std::memory_order_acquire),
            g_wmSizeStyleReturnAddr.load(std::memory_order_acquire))) {
        if (!g_loggedStyleSuppressed.exchange(true, std::memory_order_relaxed)) {
            BW_LOG_INFO(
                "WindowFocus: suppressed WS_SYSMENU mutation on borderless HWND (ret=0x%08X).",
                static_cast<unsigned>(retAddr)
            );
        }
        return GetWindowLongA(hWnd, nIndex);
    }

    SetWindowLongAFn orig = g_origSetWindowLongA.load(std::memory_order_acquire);
    if (!orig) {
        orig = ResolveUser32Proc<SetWindowLongAFn>("SetWindowLongA");
    }
    if (!orig) {
        SetLastError(ERROR_PROC_NOT_FOUND);
        return 0;
    }
    return orig(hWnd, nIndex, dwNewLong);
}

} // namespace

MonitorMetrics QueryPrimaryMonitorMetrics() {
    HMONITOR mon = MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
    if (mon) {
        MONITORINFO mi{};
        mi.cbSize = sizeof(mi);
        if (GetMonitorInfoA(mon, &mi)) {
            return MonitorMetrics{
                WindowRect{
                    static_cast<int32_t>(mi.rcMonitor.left),
                    static_cast<int32_t>(mi.rcMonitor.top),
                    static_cast<int32_t>(mi.rcMonitor.right),
                    static_cast<int32_t>(mi.rcMonitor.bottom)
                },
                WindowRect{
                    static_cast<int32_t>(mi.rcWork.left),
                    static_cast<int32_t>(mi.rcWork.top),
                    static_cast<int32_t>(mi.rcWork.right),
                    static_cast<int32_t>(mi.rcWork.bottom)
                }
            };
        }
    }

    const WindowRect fallbackMonitor{
        0,
        0,
        static_cast<int32_t>(GetSystemMetrics(SM_CXSCREEN)),
        static_cast<int32_t>(GetSystemMetrics(SM_CYSCREEN))
    };

    RECT rc{};
    if (SystemParametersInfoA(SPI_GETWORKAREA, 0, &rc, 0)) {
        return MonitorMetrics{
            fallbackMonitor,
            WindowRect{
                static_cast<int32_t>(rc.left),
                static_cast<int32_t>(rc.top),
                static_cast<int32_t>(rc.right),
                static_cast<int32_t>(rc.bottom)
            }
        };
    }

    return MonitorMetrics{fallbackMonitor, fallbackMonitor};
}

void QueryWindowedNonClientFrame(int32_t& outFrameWidth, int32_t& outFrameHeight) {
    outFrameWidth = 0;
    outFrameHeight = 0;

    RECT rc{0, 0, 0, 0};
    if (AdjustWindowRectEx(
            &rc,
            static_cast<DWORD>(WS_OVERLAPPEDWINDOW),
            FALSE,
            static_cast<DWORD>(WS_EX_APPWINDOW))) {
        const int32_t fw = static_cast<int32_t>(rc.right - rc.left);
        const int32_t fh = static_cast<int32_t>(rc.bottom - rc.top);
        if (fw > 0 && fw <= kMaxValidDimension) {
            outFrameWidth = fw;
        }
        if (fh > 0 && fh <= kMaxValidDimension) {
            outFrameHeight = fh;
        }
    }
}

bool ResolveTargetDisplayResolutionWithFrame(
    DisplayMode mode,
    int32_t cfgWidth,
    int32_t cfgHeight,
    const MonitorMetrics& metrics,
    int32_t windowedFrameWidth,
    int32_t windowedFrameHeight,
    int32_t& outWidth,
    int32_t& outHeight
) {
    outWidth = 0;
    outHeight = 0;

    if (cfgWidth >= kMinTargetWidth && cfgHeight >= kMinTargetHeight &&
        cfgWidth <= kMaxValidDimension && cfgHeight <= kMaxValidDimension) {
        outWidth = cfgWidth;
        outHeight = cfgHeight;
        return true;
    }

    const int64_t monW64 =
        static_cast<int64_t>(metrics.monitor.right) - static_cast<int64_t>(metrics.monitor.left);
    const int64_t monH64 =
        static_cast<int64_t>(metrics.monitor.bottom) - static_cast<int64_t>(metrics.monitor.top);
    const bool hasValidMonitor =
        monW64 >= kMinTargetWidth && monH64 >= kMinTargetHeight &&
        monW64 <= kMaxValidDimension && monH64 <= kMaxValidDimension;

    if (mode == DisplayMode::Windowed) {
        const int64_t frameW =
            (windowedFrameWidth > 0 && windowedFrameWidth <= kMaxValidDimension)
                ? static_cast<int64_t>(windowedFrameWidth)
                : 0;
        const int64_t frameH =
            (windowedFrameHeight > 0 && windowedFrameHeight <= kMaxValidDimension)
                ? static_cast<int64_t>(windowedFrameHeight)
                : 0;

        const int64_t workW64 =
            static_cast<int64_t>(metrics.workArea.right) - static_cast<int64_t>(metrics.workArea.left);
        const int64_t workH64 =
            static_cast<int64_t>(metrics.workArea.bottom) - static_cast<int64_t>(metrics.workArea.top);
        const bool hasWorkDims =
            workW64 > 0 && workH64 > 0 &&
            workW64 <= kMaxValidDimension && workH64 <= kMaxValidDimension;
        const bool hasValidWorkArea =
            hasWorkDims &&
            ((workW64 >= kMinTargetWidth && workH64 >= kMinTargetHeight) || hasValidMonitor);

        if (hasValidWorkArea) {
            const int64_t fitW = workW64 - frameW;
            const int64_t fitH = workH64 - frameH;
            outWidth = static_cast<int32_t>((fitW < kMinTargetWidth) ? kMinTargetWidth : fitW);
            outHeight = static_cast<int32_t>((fitH < kMinTargetHeight) ? kMinTargetHeight : fitH);
            return true;
        }

        if (hasValidMonitor) {
            const int64_t fitW = monW64 - frameW;
            const int64_t fitH = monH64 - frameH;
            outWidth = static_cast<int32_t>((fitW < kMinTargetWidth) ? kMinTargetWidth : fitW);
            outHeight = static_cast<int32_t>((fitH < kMinTargetHeight) ? kMinTargetHeight : fitH);
            return true;
        }

        return false;
    }

    if (hasValidMonitor) {
        outWidth = static_cast<int32_t>(monW64);
        outHeight = static_cast<int32_t>(monH64);
        return true;
    }

    return false;
}

bool ResolveTargetDisplayResolution(
    DisplayMode mode,
    int32_t cfgWidth,
    int32_t cfgHeight,
    const MonitorMetrics& metrics,
    int32_t& outWidth,
    int32_t& outHeight
) {
    int32_t frameW = 0;
    int32_t frameH = 0;
    if (mode == DisplayMode::Windowed) {
        QueryWindowedNonClientFrame(frameW, frameH);
    }
    return ResolveTargetDisplayResolutionWithFrame(
        mode, cfgWidth, cfgHeight, metrics, frameW, frameH, outWidth, outHeight);
}

bool ResolveTargetDisplayResolution(
    int32_t cfgWidth,
    int32_t cfgHeight,
    const MonitorMetrics& metrics,
    int32_t& outWidth,
    int32_t& outHeight
) {
    return ResolveTargetDisplayResolution(
        DisplayMode::Borderless, cfgWidth, cfgHeight, metrics, outWidth, outHeight);
}

bool HasLegacyOptionsDialogFlag(const wchar_t* cmdLine) {
    if (!cmdLine) {
        return false;
    }
    const wchar_t* p = cmdLine;
    bool inQuotes = false;
    bool tokenStart = true;
    while (*p != L'\0') {
        const wchar_t ch = *p;
        if (ch == L'"') {
            inQuotes = !inQuotes;
            tokenStart = false;
            ++p;
            continue;
        }
        if (!inQuotes && (ch == L' ' || ch == L'\t')) {
            tokenStart = true;
            ++p;
            continue;
        }
        if (!inQuotes && tokenStart && (ch == L'-' || ch == L'/')) {
            const wchar_t next = p[1];
            const wchar_t after = (next != L'\0') ? p[2] : L'\0';
            if ((next == L'o' || next == L'O') &&
                (after == L'\0' || after == L' ' || after == L'\t')) {
                return true;
            }
        }
        tokenStart = false;
        ++p;
    }
    return false;
}

bool SyncRegistryDisplayResolution(const Config& cfg) {
    if (HasLegacyOptionsDialogFlag(GetCommandLineW())) {
        BW_LOG_INFO("WindowFocus: skipping registry display resolution sync because -o flag is set.");
        return false;
    }

    const MonitorMetrics metrics = QueryPrimaryMonitorMetrics();
    int32_t targetW = 0;
    int32_t targetH = 0;
    if (!ResolveTargetDisplayResolution(
            cfg.displayMode, cfg.resolutionWidth, cfg.resolutionHeight, metrics, targetW, targetH)) {
        BW_LOG_WARN("WindowFocus: unable to determine valid target display resolution for registry sync.");
        return false;
    }

    HKEY hKey = nullptr;
    const LONG openRes = RegCreateKeyExA(
        HKEY_CURRENT_USER,
        kSettingsRegSubKey,
        0,
        nullptr,
        0,
        KEY_QUERY_VALUE | KEY_SET_VALUE,
        nullptr,
        &hKey,
        nullptr
    );
    if (openRes != ERROR_SUCCESS || !hKey) {
        BW_LOG_WARN("WindowFocus: RegCreateKeyExA failed during display sync (err=%ld).", openRes);
        return false;
    }

    DWORD curW = 0;
    DWORD curH = 0;
    DWORD curBpp = 0;
    DWORD typeW = 0;
    DWORD typeH = 0;
    DWORD typeBpp = 0;
    DWORD sizeW = sizeof(curW);
    DWORD sizeH = sizeof(curH);
    DWORD sizeBpp = sizeof(curBpp);

    const bool hasW =
        RegQueryValueExA(hKey, "DisplayModeWidth", nullptr, &typeW, reinterpret_cast<LPBYTE>(&curW), &sizeW) == ERROR_SUCCESS &&
        typeW == REG_DWORD;
    const bool hasH =
        RegQueryValueExA(hKey, "DisplayModeHeight", nullptr, &typeH, reinterpret_cast<LPBYTE>(&curH), &sizeH) == ERROR_SUCCESS &&
        typeH == REG_DWORD;
    const bool hasBpp =
        RegQueryValueExA(hKey, "DisplayModeBPP", nullptr, &typeBpp, reinterpret_cast<LPBYTE>(&curBpp), &sizeBpp) == ERROR_SUCCESS &&
        typeBpp == REG_DWORD;

    const DWORD wantW = static_cast<DWORD>(targetW);
    const DWORD wantH = static_cast<DWORD>(targetH);
    const DWORD wantBpp = 32u;

    bool updated = false;
    if (!hasW || curW != wantW) {
        if (RegSetValueExA(hKey, "DisplayModeWidth", 0, REG_DWORD, reinterpret_cast<const BYTE*>(&wantW), sizeof(wantW)) == ERROR_SUCCESS) {
            updated = true;
        }
    }
    if (!hasH || curH != wantH) {
        if (RegSetValueExA(hKey, "DisplayModeHeight", 0, REG_DWORD, reinterpret_cast<const BYTE*>(&wantH), sizeof(wantH)) == ERROR_SUCCESS) {
            updated = true;
        }
    }
    if (!hasBpp || curBpp != wantBpp) {
        if (RegSetValueExA(hKey, "DisplayModeBPP", 0, REG_DWORD, reinterpret_cast<const BYTE*>(&wantBpp), sizeof(wantBpp)) == ERROR_SUCCESS) {
            updated = true;
        }
    }

    RegCloseKey(hKey);

    if (updated) {
        const bool hasExplicit =
            cfg.resolutionWidth >= kMinTargetWidth && cfg.resolutionHeight >= kMinTargetHeight &&
            cfg.resolutionWidth <= kMaxValidDimension && cfg.resolutionHeight <= kMaxValidDimension;
        const char* const sourceLabel = hasExplicit
            ? "soa_bw.ini"
            : (cfg.displayMode == DisplayMode::Windowed ? "workarea_auto" : "desktop_auto");
        BW_LOG_INFO(
            "WindowFocus: synced registry display mode to %ux%ux%u (source=%s).",
            static_cast<unsigned>(wantW),
            static_cast<unsigned>(wantH),
            static_cast<unsigned>(wantBpp),
            sourceLabel
        );
    }
    return true;
}

WindowCreateParams ComputeWindowCreateParams(
    DisplayMode mode,
    const WindowCreateParams& input,
    const MonitorMetrics& metrics,
    int32_t regWidth,
    int32_t regHeight,
    bool hasMenu
) {
    if (mode == DisplayMode::Fullscreen) {
        return input;
    }

    WindowCreateParams out = input;
    out.exStyle &= ~static_cast<uint32_t>(WS_EX_TOPMOST);

    if (mode == DisplayMode::Borderless) {
        out.style = static_cast<uint32_t>(WS_POPUP | WS_VISIBLE);

        const int32_t monW = metrics.monitor.right - metrics.monitor.left;
        const int32_t monH = metrics.monitor.bottom - metrics.monitor.top;
        if (monW > 0 && monH > 0) {
            out.x = metrics.monitor.left;
            out.y = metrics.monitor.top;
            out.width = monW;
            out.height = monH;
        } else {
            out.x = 0;
            out.y = 0;
            if (IsValidRegistryResolution(regWidth, regHeight)) {
                out.width = regWidth;
                out.height = regHeight;
            } else if (IsValidPassedDimension(input.width) && IsValidPassedDimension(input.height)) {
                out.width = input.width;
                out.height = input.height;
            } else {
                out.width = kFallbackWidth;
                out.height = kFallbackHeight;
            }
        }
        return out;
    }

    // Windowed mode: keep WS_OVERLAPPEDWINDOW, compute outer frame via AdjustWindowRectEx,
    // and center within the monitor work area.
    out.style = (input.style & ~static_cast<uint32_t>(WS_POPUP)) |
                static_cast<uint32_t>(WS_OVERLAPPEDWINDOW);

    int32_t clientW = kFallbackWidth;
    int32_t clientH = kFallbackHeight;
    if (IsValidRegistryResolution(regWidth, regHeight)) {
        clientW = regWidth;
        clientH = regHeight;
    } else if (IsValidPassedDimension(input.width) && IsValidPassedDimension(input.height)) {
        clientW = input.width;
        clientH = input.height;
    }

    RECT rc{0, 0, clientW, clientH};
    if (AdjustWindowRectEx(&rc, static_cast<DWORD>(out.style), hasMenu ? TRUE : FALSE, static_cast<DWORD>(out.exStyle))) {
        out.width = static_cast<int32_t>(rc.right - rc.left);
        out.height = static_cast<int32_t>(rc.bottom - rc.top);
    } else {
        out.width = clientW;
        out.height = clientH;
    }

    const WindowRect& workArea = metrics.workArea;
    const int32_t workW = workArea.right - workArea.left;
    const int32_t workH = workArea.bottom - workArea.top;
    if (workW > 0 && workH > 0) {
        out.x = workArea.left + (workW - out.width) / 2;
        out.y = workArea.top + (workH - out.height) / 2;
        if (out.x < workArea.left) out.x = workArea.left;
        if (out.y < workArea.top) out.y = workArea.top;
    } else {
        out.x = 0;
        out.y = 0;
    }

    return out;
}

bool ShouldInterceptMainWindowCreate(
    bool inMainSetupWindow,
    uintptr_t returnAddress,
    uintptr_t expectedReturnAddress,
    uint32_t style,
    const void* parentHwnd
) {
    if (!inMainSetupWindow) return false;
    if (expectedReturnAddress == 0 || returnAddress != expectedReturnAddress) return false;
    if ((style & static_cast<uint32_t>(WS_CHILD)) != 0) return false;
    if (parentHwnd != nullptr) return false;
    return true;
}

bool ShouldSuppressShowWindow(
    bool keepFocus,
    const void* mainHwnd,
    const void* hwnd,
    int nCmdShow,
    uintptr_t returnAddress,
    uintptr_t minimize1ReturnAddress,
    uintptr_t minimize2ReturnAddress
) {
    if (!keepFocus) return false;
    if (!mainHwnd || hwnd != mainHwnd) return false;
    if (nCmdShow != SW_MINIMIZE) return false;
    if (minimize1ReturnAddress != 0 && returnAddress == minimize1ReturnAddress) return true;
    if (minimize2ReturnAddress != 0 && returnAddress == minimize2ReturnAddress) return true;
    return false;
}

WindowFocusHookPlan ComputeWindowFocusHookPlan(const Config& cfg) {
    WindowFocusHookPlan plan{};
    plan.hookShowWindow = cfg.keepFocus;
    plan.hookSetWindowLong = (cfg.displayMode == DisplayMode::Borderless);
    plan.installAny = (cfg.displayMode != DisplayMode::Fullscreen) || cfg.keepFocus;
    return plan;
}

bool ShouldSuppressSetWindowLongStyle(
    bool /*keepFocus*/,
    DisplayMode mode,
    const void* mainHwnd,
    const void* hwnd,
    int nIndex,
    int32_t newLong,
    uintptr_t returnAddress,
    uintptr_t wmActivateAppStyleReturnAddress,
    uintptr_t wmSizeStyleReturnAddress
) {
    if (mode != DisplayMode::Borderless) return false;
    if (!mainHwnd || hwnd != mainHwnd) return false;
    if (nIndex != GWL_STYLE) return false;
    if ((static_cast<uint32_t>(newLong) & static_cast<uint32_t>(WS_SYSMENU)) == 0) return false;
    if (wmActivateAppStyleReturnAddress != 0 && returnAddress == wmActivateAppStyleReturnAddress) {
        return true;
    }
    if (wmSizeStyleReturnAddress != 0 && returnAddress == wmSizeStyleReturnAddress) {
        return true;
    }
    return false;
}

void* GetTrackedMainWindow() {
    return g_mainHwnd.load(std::memory_order_acquire);
}

bool InstallWindowFocusPatch(const Config& cfg) {
    const WindowFocusHookPlan plan = ComputeWindowFocusHookPlan(cfg);
    if (!plan.installAny) {
        BW_LOG_INFO(
            "WindowFocus: stock fullscreen with KeepFocus=0; no window/focus hooks needed."
        );
        return false;
    }

    bool expected = false;
    if (!g_installed.compare_exchange_strong(expected, true)) {
        return true;
    }

    void* const exeBase = GetModuleHandleW(nullptr);
    const auto setupWindowAddr =
        ScanModuleSectionUnique(exeBase, sig::kWindowSetup.section, sig::kWindowSetup.pattern);
    const auto createWindowSite =
        ScanModuleSectionUnique(exeBase, sig::kCreateWindowSite.section, sig::kCreateWindowSite.pattern);

    if (!setupWindowAddr || !createWindowSite) {
        BW_LOG_WARN(
            "WindowFocus: failed to resolve required signatures (WINDOW_SETUP=%d, CREATE_WINDOW_SITE=%d).",
            setupWindowAddr.has_value() ? 1 : 0,
            createWindowSite.has_value() ? 1 : 0
        );
        g_installed.store(false, std::memory_order_release);
        return false;
    }

    uintptr_t min1Ret = 0;
    uintptr_t min2Ret = 0;
    uintptr_t wmActivateAppStyleRet = 0;
    uintptr_t wmSizeStyleRet = 0;

    if (plan.hookShowWindow) {
        const auto min1Site = ScanModuleSectionUnique(
            exeBase, sig::kMessageHandlerMinimize1.section, sig::kMessageHandlerMinimize1.pattern);
        const auto min2Site = ScanModuleSectionUnique(
            exeBase, sig::kMinimize2.section, sig::kMinimize2.pattern);
        if (!min1Site || !min2Site) {
            BW_LOG_WARN(
                "WindowFocus: failed to resolve KeepFocus signatures (MINIMIZE_1=%d, MINIMIZE_2=%d).",
                min1Site.has_value() ? 1 : 0,
                min2Site.has_value() ? 1 : 0
            );
            g_installed.store(false, std::memory_order_release);
            return false;
        }
        min1Ret = *min1Site + sig::kMessageHandlerMinimize1ReturnOffset;
        min2Ret = *min2Site + sig::kMinimize2ReturnOffset;
    }

    if (plan.hookSetWindowLong) {
        const auto activateStyleSite = ScanModuleSectionUnique(
            exeBase, sig::kWmActivateAppStyle.section, sig::kWmActivateAppStyle.pattern);
        const auto sizeStyleSite = ScanModuleSectionUnique(
            exeBase, sig::kWmSizeStyle.section, sig::kWmSizeStyle.pattern);
        if (!activateStyleSite || !sizeStyleSite) {
            BW_LOG_WARN(
                "WindowFocus: failed to resolve borderless style signatures (WM_ACTIVATEAPP_STYLE=%d, WM_SIZE_STYLE=%d).",
                activateStyleSite.has_value() ? 1 : 0,
                sizeStyleSite.has_value() ? 1 : 0
            );
            g_installed.store(false, std::memory_order_release);
            return false;
        }
        wmActivateAppStyleRet = *activateStyleSite + sig::kWmActivateAppStyleReturnOffset;
        wmSizeStyleRet = *sizeStyleSite + sig::kWmSizeStyleReturnOffset;
    }

    g_displayMode.store(cfg.displayMode, std::memory_order_release);
    g_keepFocus.store(cfg.keepFocus, std::memory_order_release);
    g_mainHwnd.store(nullptr, std::memory_order_release);
    g_createWindowReturnAddr.store(*createWindowSite + sig::kCreateWindowReturnOffset, std::memory_order_release);
    g_minimize1ReturnAddr.store(min1Ret, std::memory_order_release);
    g_minimize2ReturnAddr.store(min2Ret, std::memory_order_release);
    g_wmActivateAppStyleReturnAddr.store(wmActivateAppStyleRet, std::memory_order_release);
    g_wmSizeStyleReturnAddr.store(wmSizeStyleRet, std::memory_order_release);
    g_loggedMinimizeSuppressed.store(false, std::memory_order_release);
    g_loggedStyleSuppressed.store(false, std::memory_order_release);

    // Install MinHook on SetupWindow.
    void* const target = reinterpret_cast<void*>(*setupWindowAddr);
    void* origSetup = nullptr;
    const MH_STATUS createSt = MH_CreateHook(
        target,
        reinterpret_cast<void*>(&HookedSetupWindow),
        &origSetup
    );
    if (createSt != MH_OK) {
        BW_LOG_ERROR("WindowFocus: MH_CreateHook(SetupWindow) failed: %d", static_cast<int>(createSt));
        UninstallWindowFocusPatch();
        return false;
    }

    g_setupWindowTarget = target;
    g_origSetupWindow.store(reinterpret_cast<SetupWindowFn>(origSetup), std::memory_order_release);

    const MH_STATUS enableSt = MH_EnableHook(target);
    if (enableSt != MH_OK) {
        BW_LOG_ERROR("WindowFocus: MH_EnableHook(SetupWindow) failed: %d", static_cast<int>(enableSt));
        UninstallWindowFocusPatch();
        return false;
    }

    // Patch USER32!CreateWindowExA IAT slot on host EXE (captures main HWND in all modes).
    g_origCreateWindowExA.store(
        ResolveUser32Proc<CreateWindowExAFn>("CreateWindowExA"), std::memory_order_release);
    void* origCreate = nullptr;
    if (!PatchIatSlot(
            exeBase,
            "USER32.dll",
            "CreateWindowExA",
            reinterpret_cast<void*>(&HookedCreateWindowExA),
            &origCreate)) {
        BW_LOG_WARN("WindowFocus: failed to patch USER32!CreateWindowExA IAT slot.");
        UninstallWindowFocusPatch();
        return false;
    }
    if (origCreate) {
        g_origCreateWindowExA.store(reinterpret_cast<CreateWindowExAFn>(origCreate), std::memory_order_release);
    }
    g_createWindowPatched = true;

    if (plan.hookShowWindow) {
        g_origShowWindow.store(
            ResolveUser32Proc<ShowWindowFn>("ShowWindow"), std::memory_order_release);
        void* origShow = nullptr;
        if (!PatchIatSlot(
                exeBase,
                "USER32.dll",
                "ShowWindow",
                reinterpret_cast<void*>(&HookedShowWindow),
                &origShow)) {
            BW_LOG_WARN("WindowFocus: failed to patch USER32!ShowWindow IAT slot.");
            UninstallWindowFocusPatch();
            return false;
        }
        if (origShow) {
            g_origShowWindow.store(reinterpret_cast<ShowWindowFn>(origShow), std::memory_order_release);
        }
        g_showWindowPatched = true;
    }

    if (plan.hookSetWindowLong) {
        g_origSetWindowLongA.store(
            ResolveUser32Proc<SetWindowLongAFn>("SetWindowLongA"), std::memory_order_release);
        void* origSetLong = nullptr;
        if (!PatchIatSlot(
                exeBase,
                "USER32.dll",
                "SetWindowLongA",
                reinterpret_cast<void*>(&HookedSetWindowLongA),
                &origSetLong)) {
            BW_LOG_WARN("WindowFocus: failed to patch USER32!SetWindowLongA IAT slot.");
            UninstallWindowFocusPatch();
            return false;
        }
        if (origSetLong) {
            g_origSetWindowLongA.store(
                reinterpret_cast<SetWindowLongAFn>(origSetLong), std::memory_order_release);
        }
        g_setWindowLongPatched = true;
    }

    BW_LOG_INFO(
        "WindowFocus: hooks installed (DisplayMode=%s, KeepFocus=%d, SetupWindow=0x%08X).",
        DisplayModeName(cfg.displayMode),
        cfg.keepFocus ? 1 : 0,
        static_cast<unsigned>(*setupWindowAddr)
    );
    return true;
}

void UninstallWindowFocusPatch() {
    if (!g_installed.exchange(false)) {
        return;
    }

    void* const exeBase = GetModuleHandleW(nullptr);

    if (g_setWindowLongPatched) {
        g_setWindowLongPatched = false;
        SetWindowLongAFn orig = g_origSetWindowLongA.exchange(nullptr, std::memory_order_acq_rel);
        if (orig) {
            PatchIatSlot(exeBase, "USER32.dll", "SetWindowLongA", reinterpret_cast<void*>(orig), nullptr);
        }
    } else {
        g_origSetWindowLongA.store(nullptr, std::memory_order_release);
    }

    if (g_showWindowPatched) {
        g_showWindowPatched = false;
        ShowWindowFn orig = g_origShowWindow.exchange(nullptr, std::memory_order_acq_rel);
        if (orig) {
            PatchIatSlot(exeBase, "USER32.dll", "ShowWindow", reinterpret_cast<void*>(orig), nullptr);
        }
    } else {
        g_origShowWindow.store(nullptr, std::memory_order_release);
    }

    if (g_createWindowPatched) {
        g_createWindowPatched = false;
        CreateWindowExAFn orig = g_origCreateWindowExA.exchange(nullptr, std::memory_order_acq_rel);
        if (orig) {
            PatchIatSlot(exeBase, "USER32.dll", "CreateWindowExA", reinterpret_cast<void*>(orig), nullptr);
        }
    } else {
        g_origCreateWindowExA.store(nullptr, std::memory_order_release);
    }

    if (g_setupWindowTarget) {
        MH_DisableHook(g_setupWindowTarget);
        MH_RemoveHook(g_setupWindowTarget);
        g_setupWindowTarget = nullptr;
    }
    g_origSetupWindow.store(nullptr, std::memory_order_release);

    g_mainHwnd.store(nullptr, std::memory_order_release);
    g_createWindowReturnAddr.store(0, std::memory_order_release);
    g_minimize1ReturnAddr.store(0, std::memory_order_release);
    g_minimize2ReturnAddr.store(0, std::memory_order_release);
    g_wmActivateAppStyleReturnAddr.store(0, std::memory_order_release);
    g_wmSizeStyleReturnAddr.store(0, std::memory_order_release);
}

} // namespace bw
