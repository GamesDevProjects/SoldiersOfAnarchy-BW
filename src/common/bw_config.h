#pragma once

#include <string>

namespace bw {

enum class DisplayMode {
    Borderless,
    Windowed,
    Fullscreen,
};

const char* DisplayModeName(DisplayMode mode);

enum class HudScale {
    Large,  // dh = 600 (default)
    Medium, // dh = 720
    Small,  // dh = 900
    Native, // dh = 1080
};

const char* HudScaleName(HudScale scale);
float HudScaleDesignHeight(HudScale scale);

struct PathfindingConfig {
    bool enabled = true;
    int routerStepsPerTick = 16;      // clamped 1..64
    int maxJobsPerTick = 4;           // clamped 1..16
    bool fixNodeDropBug = true;
    bool smartAStar = true;
    int vehicleWaitTimeoutMs = 2000;  // clamped 500..8000
    bool deadlockStagger = true;
    bool antiOscillation = true;
    int infantryYieldRetries = 2;     // clamped 0..8
};

struct Config {
    bool enabled = true;
    bool liveLog = true;
    bool skipIntro = true;
    DisplayMode displayMode = DisplayMode::Borderless;
    bool borderlessWindow = true;
    bool keepFocus = true;
    bool fixRefusedFrames = true;
    bool widescreenHud = true;
    HudScale hudScale = HudScale::Large;
    bool activePause = true;
    bool fixMissingSounds = true;
    bool cameraExpandLimits = true;
    float cameraMinHeight = 1.5f;
    float cameraMaxHeight = 150.0f;
    bool cameraFixZoomDrift = true;
    float cameraFastMultiplier = 5.0f;
    PathfindingConfig pathfinding{};
    bool logVerbose = false;
};

// Loads config from INI file (creates a default file if missing).
Config LoadConfig(const std::wstring& iniPath);

// Parses INI text directly (exposed for unit tests).
Config ParseConfigText(const std::string& text);

} // namespace bw
