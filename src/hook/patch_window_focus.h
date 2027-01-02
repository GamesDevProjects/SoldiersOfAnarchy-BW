#pragma once

#include "common/bw_config.h"

#include <cstdint>

namespace bw {

struct WindowRect {
    int32_t left = 0;
    int32_t top = 0;
    int32_t right = 0;
    int32_t bottom = 0;
};

struct MonitorMetrics {
    WindowRect monitor{};
    WindowRect workArea{};
};

struct WindowCreateParams {
    uint32_t exStyle = 0;
    uint32_t style = 0;
    int32_t x = 0;
    int32_t y = 0;
    int32_t width = 0;
    int32_t height = 0;
};

// Queries both full monitor bounds (rcMonitor) and work area (rcWork) for the primary monitor
// from a single MONITORINFO call, falling back to GetSystemMetrics / SPI_GETWORKAREA on failure.
MonitorMetrics QueryPrimaryMonitorMetrics();

// Queries non-client frame overhead (width, height) for a standard WS_OVERLAPPEDWINDOW
// with WS_EX_APPWINDOW and no menu via AdjustWindowRectEx.
void QueryWindowedNonClientFrame(int32_t& outFrameWidth, int32_t& outFrameHeight);

// Resolves target display resolution for the given display mode using explicit non-client
// frame overhead for Windowed mode:
// - Uses explicit (cfgWidth, cfgHeight) when valid (640..16384 x 480..16384).
// - In DisplayMode::Windowed with auto resolution (0x0), computes the client dimensions that
//   fit inside metrics.workArea minus (windowedFrameWidth, windowedFrameHeight), enforcing
//   safe minimum bounds (>= 640x480) and falling back to metrics.monitor minus frame if
//   workArea is unavailable.
// - In Borderless/Fullscreen with auto resolution (0x0), uses metrics.monitor dimensions.
bool ResolveTargetDisplayResolutionWithFrame(
    DisplayMode mode,
    int32_t cfgWidth,
    int32_t cfgHeight,
    const MonitorMetrics& metrics,
    int32_t windowedFrameWidth,
    int32_t windowedFrameHeight,
    int32_t& outWidth,
    int32_t& outHeight
);

// Resolves target display resolution for the given display mode (querying WS_OVERLAPPEDWINDOW
// non-client frame via AdjustWindowRectEx when mode == DisplayMode::Windowed).
bool ResolveTargetDisplayResolution(
    DisplayMode mode,
    int32_t cfgWidth,
    int32_t cfgHeight,
    const MonitorMetrics& metrics,
    int32_t& outWidth,
    int32_t& outHeight
);

// Overload defaulting to DisplayMode::Borderless (uses explicit resolution when valid,
// otherwise falls back to primary monitor native dimensions).
bool ResolveTargetDisplayResolution(
    int32_t cfgWidth,
    int32_t cfgHeight,
    const MonitorMetrics& metrics,
    int32_t& outWidth,
    int32_t& outHeight
);

// Returns true if the process command line includes a standalone -o or /o flag
// (the legacy Soldiers of Anarchy external options dialog).
bool HasLegacyOptionsDialogFlag(const wchar_t* cmdLine);

// Synchronizes DisplayModeWidth, DisplayModeHeight, and DisplayModeBPP (32) in the game's
// HKCU Settings registry key before soa.exe initializes DirectDraw. Skips when -o is passed.
bool SyncRegistryDisplayResolution(const Config& cfg);

// Computes CreateWindowExA parameters for Borderless, Windowed, or Fullscreen presentation.
// - Borderless: forces WS_POPUP | WS_VISIBLE, strips WS_EX_TOPMOST, sizes to metrics.monitor
//   origin and dimensions (falling back to (0, 0) with registry resolution, then passed dimensions).
// - Windowed: keeps WS_OVERLAPPEDWINDOW, strips WS_EX_TOPMOST, expands desired client size
//   (preferring registry DisplayModeWidth/Height over passed dimensions) via AdjustWindowRectEx,
//   and centers within metrics.workArea while keeping the top-left inside metrics.workArea.
// - Fullscreen: returns input unchanged.
WindowCreateParams ComputeWindowCreateParams(
    DisplayMode mode,
    const WindowCreateParams& input,
    const MonitorMetrics& metrics,
    int32_t regWidth,
    int32_t regHeight,
    bool hasMenu
);

// Returns true if CreateWindowExA interception applies to the standalone main game window.
bool ShouldInterceptMainWindowCreate(
    bool inMainSetupWindow,
    uintptr_t returnAddress,
    uintptr_t expectedReturnAddress,
    uint32_t style,
    const void* parentHwnd
);

// Returns true if ShowWindow should suppress SW_MINIMIZE for focus-loss retention.
bool ShouldSuppressShowWindow(
    bool keepFocus,
    const void* mainHwnd,
    const void* hwnd,
    int nCmdShow,
    uintptr_t returnAddress,
    uintptr_t minimize1ReturnAddress,
    uintptr_t minimize2ReturnAddress
);

// Hook installation plan derived from DisplayMode and KeepFocus configuration.
struct WindowFocusHookPlan {
    bool installAny = false;
    bool hookShowWindow = false;
    bool hookSetWindowLong = false;
};

// Computes which window/focus hooks should be installed for the given configuration.
// Borderless always requires SetWindowLongA hooking to suppress WS_SYSMENU injection
// regardless of KeepFocus=0/1.
WindowFocusHookPlan ComputeWindowFocusHookPlan(const Config& cfg);

// Returns true if SetWindowLongA should suppress adding WS_SYSMENU to a borderless main window
// at either the WM_ACTIVATEAPP or WM_SIZE(SIZE_MINIMIZED/SIZE_MAXHIDE) return site
// (applies in Borderless regardless of keepFocus).
bool ShouldSuppressSetWindowLongStyle(
    bool keepFocus,
    DisplayMode mode,
    const void* mainHwnd,
    const void* hwnd,
    int nIndex,
    int32_t newLong,
    uintptr_t returnAddress,
    uintptr_t wmActivateAppStyleReturnAddress,
    uintptr_t wmSizeStyleReturnAddress
);

// Returns the tracked standalone game main window handle (or nullptr if not yet created).
void* GetTrackedMainWindow();

// Installs SetupWindow MinHook and scoped USER32 IAT hooks per cfg.displayMode / cfg.keepFocus.
// Returns true if hooks were installed, false if stock fullscreen + KeepFocus=0 or on error.
bool InstallWindowFocusPatch(const Config& cfg);

// Restores all hooks installed by InstallWindowFocusPatch.
void UninstallWindowFocusPatch();

} // namespace bw
