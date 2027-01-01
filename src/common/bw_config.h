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

enum class VideoScaling {
    Fit,    // Scale fullscreen videos preserving aspect ratio (4:3 pillarbox, centered)
    Center, // Center fullscreen videos at native 1:1 pixel size (clamped if screen is smaller)
};

const char* VideoScalingName(VideoScaling scaling);

enum class ControlPreset {
    Modern,
    Classic,
};

const char* ControlPresetName(ControlPreset preset);

struct GraphicsConfig {
    int maxFps = 0;                     // clamped 0..500 (0 = uncapped)
    bool fxaa = true;
    bool ssao = true;
    float ssaoStrength = 0.55f;         // clamped 0.0..1.5
    bool dynamicLights = true;
    float dynamicLightIntensity = 1.0f; // clamped 0.0..2.5
    bool adaptiveFog = true;
    bool hdContent = true;              // enables HD PBR textures, future HD models & terrain
    bool objectLod = false;             // false = LOD disabled (max detail); true = stock 2002 LOD switching
    bool terrainLod = false;            // false = terrain LOD disabled (max detail); true = stock 2002 terrain LOD
    bool vfxWeather = true;             // Stage 9 Wave 2 3D weather overhaul (rain, splashes, snow)
};

struct ControlsConfig {
    ControlPreset controlPreset = ControlPreset::Modern;
    bool lootHighlight = true;
    int lootHighlightKey = 18;          // VK_MENU (Alt), clamped 1..254
};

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

struct TerrainConfig {
    bool grassBlastCutout = true;       // master enable for blast/fire grass cutout
    float grassBlastRadiusScale = 1.0f; // clamped 0.25..3.0
    bool blastPersistence = true;       // enable <savePath>.bwscorch sidecar save/load
    bool blastDebugLog = false;         // optional diagnostic logging for blast stamps
};

struct Config {
    bool enabled = true;
    bool liveLog = true;
    bool skipIntro = false;
    DisplayMode displayMode = DisplayMode::Borderless;
    int resolutionWidth = 0;            // 0 = auto native desktop; else 640..16384
    int resolutionHeight = 0;           // 0 = auto native desktop; else 480..16384
    bool borderlessWindow = true;
    bool keepFocus = true;
    bool fixRefusedFrames = true;
    bool widescreenHud = true;
    HudScale hudScale = HudScale::Large;
    VideoScaling videoScaling = VideoScaling::Fit;
    bool activePause = true;
    bool activePauseShowRoutes = false;
    bool fixMissingSounds = true;
    bool fixMission5bVoice = true;
    bool cameraExpandLimits = true;
    float cameraMinHeight = 1.5f;
    float cameraMaxHeight = 150.0f;
    bool cameraFixZoomDrift = true;
    float cameraFastMultiplier = 5.0f;
    GraphicsConfig graphics{};
    ControlsConfig controls{};
    PathfindingConfig pathfinding{};
    TerrainConfig terrain{};
#ifdef BW_ENABLE_CAPTURE_AB
    bool captureEnabled = false;
    int captureSpawnVehicleKey = 119;   // VK_F8 (0x77), clamped 1..254
#endif
    bool logVerbose = false;
};

// Loads config from INI file (creates a default file if missing).
Config LoadConfig(const std::wstring& iniPath);

// Parses INI text directly (exposed for unit tests).
Config ParseConfigText(const std::string& text);

} // namespace bw
