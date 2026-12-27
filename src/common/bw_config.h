#pragma once

#include <string>

namespace bw {

enum class DisplayMode {
    Borderless,
    Windowed,
    Fullscreen,
};

const char* DisplayModeName(DisplayMode mode);

struct Config {
    bool enabled = true;
    bool liveLog = true;
    bool skipIntro = true;
    DisplayMode displayMode = DisplayMode::Borderless;
    bool borderlessWindow = true;
    bool keepFocus = true;
    bool fixRefusedFrames = true;
    bool widescreenHud = true;
    bool activePause = true;
    bool fixMissingSounds = true;
    bool cameraExpandLimits = true;
    float cameraMinHeight = 1.5f;
    float cameraMaxHeight = 150.0f;
    bool cameraFixZoomDrift = true;
    float cameraFastMultiplier = 5.0f;
    bool logVerbose = false;
};

// Loads config from INI file (creates a default file if missing).
Config LoadConfig(const std::wstring& iniPath);

// Parses INI text directly (exposed for unit tests).
Config ParseConfigText(const std::string& text);

} // namespace bw
