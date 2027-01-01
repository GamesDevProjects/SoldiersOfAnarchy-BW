#include "common/bw_config.h"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cmath>
#include <fstream>
#include <optional>
#include <sstream>

namespace bw {

namespace {

std::string Trim(std::string s) {
    auto notSpace = [](unsigned char c) { return !std::isspace(c); };
    s.erase(s.begin(), std::find_if(s.begin(), s.end(), notSpace));
    s.erase(std::find_if(s.rbegin(), s.rend(), notSpace).base(), s.end());
    return s;
}

std::string ToLower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return s;
}

bool ParseBool(const std::string& v, bool fallback) {
    const std::string low = ToLower(Trim(v));
    if (low == "1" || low == "true" || low == "yes" || low == "on") return true;
    if (low == "0" || low == "false" || low == "no" || low == "off") return false;
    return fallback;
}

std::optional<DisplayMode> ParseDisplayMode(const std::string& v) {
    const std::string low = ToLower(Trim(v));
    if (low == "borderless") return DisplayMode::Borderless;
    if (low == "windowed") return DisplayMode::Windowed;
    if (low == "fullscreen") return DisplayMode::Fullscreen;
    return std::nullopt;
}

std::optional<HudScale> ParseHudScale(const std::string& v) {
    const std::string low = ToLower(Trim(v));
    if (low == "large") return HudScale::Large;
    if (low == "medium") return HudScale::Medium;
    if (low == "small") return HudScale::Small;
    if (low == "native") return HudScale::Native;
    return std::nullopt;
}

std::optional<VideoScaling> ParseVideoScaling(const std::string& v) {
    const std::string low = ToLower(Trim(v));
    if (low == "fit" || low == "scale" || low == "aspect") return VideoScaling::Fit;
    if (low == "center" || low == "centered" || low == "native") return VideoScaling::Center;
    return std::nullopt;
}

std::optional<ControlPreset> ParseControlPreset(const std::string& v) {
    const std::string low = ToLower(Trim(v));
    if (low == "modern") return ControlPreset::Modern;
    if (low == "classic") return ControlPreset::Classic;
    return std::nullopt;
}

float ParseFloat(const std::string& v, float fallback) {
    std::string trimmed = Trim(v);
    if (trimmed.empty()) return fallback;
    if (trimmed.front() == '+') {
        trimmed.erase(trimmed.begin());
        if (trimmed.empty() || trimmed.front() == '+' || trimmed.front() == '-') {
            return fallback;
        }
    }

    float parsed = 0.0f;
    const char* const begin = trimmed.data();
    const char* const end = begin + trimmed.size();
    const auto [ptr, ec] = std::from_chars(begin, end, parsed);
    if (ec != std::errc{} || ptr != end || !std::isfinite(parsed)) {
        return fallback;
    }
    return parsed;
}

int ParseInt(const std::string& v, int fallback) {
    std::string trimmed = Trim(v);
    if (trimmed.empty()) return fallback;
    if (trimmed.front() == '+') {
        trimmed.erase(trimmed.begin());
        if (trimmed.empty() || trimmed.front() == '+' || trimmed.front() == '-') {
            return fallback;
        }
    }

    int parsed = 0;
    const char* const begin = trimmed.data();
    const char* const end = begin + trimmed.size();
    const auto [ptr, ec] = std::from_chars(begin, end, parsed);
    if (ec != std::errc{} || ptr != end) {
        return fallback;
    }
    return parsed;
}

constexpr float kCameraHeightMinBound = 0.1f;
constexpr float kCameraHeightMaxBound = 1000.0f;
constexpr float kCameraHeightMinSpan = 1.0f;
constexpr float kCameraFastMultMin = 1.0f;
constexpr float kCameraFastMultMax = 50.0f;

constexpr int kPathRouterStepsMin = 1;
constexpr int kPathRouterStepsMax = 64;
constexpr int kPathMaxJobsMin = 1;
constexpr int kPathMaxJobsMax = 16;
constexpr int kPathVehicleWaitMinMs = 500;
constexpr int kPathVehicleWaitMaxMs = 8000;
constexpr int kPathInfantryYieldMin = 0;
constexpr int kPathInfantryYieldMax = 8;

constexpr int kGraphicsMaxFpsMin = 0;
constexpr int kGraphicsMaxFpsMax = 500;
constexpr float kGraphicsSsaoStrengthMin = 0.0f;
constexpr float kGraphicsSsaoStrengthMax = 1.5f;
constexpr float kGraphicsDynamicLightIntensityMin = 0.0f;
constexpr float kGraphicsDynamicLightIntensityMax = 2.5f;
constexpr int kControlsLootKeyMin = 1;
constexpr int kControlsLootKeyMax = 254;
#ifdef BW_ENABLE_CAPTURE_AB
constexpr int kCaptureKeyMin = 1;
constexpr int kCaptureKeyMax = 254;
#endif
constexpr float kTerrainGrassBlastRadiusScaleMin = 0.25f;
constexpr float kTerrainGrassBlastRadiusScaleMax = 3.0f;

constexpr int kDisplayResolutionMinW = 640;
constexpr int kDisplayResolutionMinH = 480;
constexpr int kDisplayResolutionMax = 16384;

void SanitizeDisplayConfig(Config& cfg) {
    if (cfg.resolutionWidth < kDisplayResolutionMinW ||
        cfg.resolutionHeight < kDisplayResolutionMinH ||
        cfg.resolutionWidth > kDisplayResolutionMax ||
        cfg.resolutionHeight > kDisplayResolutionMax) {
        cfg.resolutionWidth = 0;
        cfg.resolutionHeight = 0;
    }
}

void SanitizeGraphicsConfig(GraphicsConfig& g) {
    g.maxFps = std::clamp(g.maxFps, kGraphicsMaxFpsMin, kGraphicsMaxFpsMax);
    if (!std::isfinite(g.ssaoStrength)) g.ssaoStrength = 0.55f;
    if (!std::isfinite(g.dynamicLightIntensity)) g.dynamicLightIntensity = 1.0f;
    g.ssaoStrength = std::clamp(g.ssaoStrength, kGraphicsSsaoStrengthMin, kGraphicsSsaoStrengthMax);
    g.dynamicLightIntensity = std::clamp(
        g.dynamicLightIntensity,
        kGraphicsDynamicLightIntensityMin,
        kGraphicsDynamicLightIntensityMax
    );
}

void SanitizeControlsConfig(ControlsConfig& c) {
    c.lootHighlightKey = std::clamp(c.lootHighlightKey, kControlsLootKeyMin, kControlsLootKeyMax);
}

void SanitizePathfindingConfig(PathfindingConfig& pf) {
    pf.routerStepsPerTick = std::clamp(pf.routerStepsPerTick, kPathRouterStepsMin, kPathRouterStepsMax);
    pf.maxJobsPerTick = std::clamp(pf.maxJobsPerTick, kPathMaxJobsMin, kPathMaxJobsMax);
    pf.vehicleWaitTimeoutMs = std::clamp(pf.vehicleWaitTimeoutMs, kPathVehicleWaitMinMs, kPathVehicleWaitMaxMs);
    pf.infantryYieldRetries = std::clamp(pf.infantryYieldRetries, kPathInfantryYieldMin, kPathInfantryYieldMax);
}

void SanitizeTerrainConfig(TerrainConfig& t) {
    if (!std::isfinite(t.grassBlastRadiusScale)) t.grassBlastRadiusScale = 1.0f;
    t.grassBlastRadiusScale = std::clamp(
        t.grassBlastRadiusScale,
        kTerrainGrassBlastRadiusScaleMin,
        kTerrainGrassBlastRadiusScaleMax
    );
}

void SanitizeCameraConfig(Config& cfg) {
    if (!std::isfinite(cfg.cameraMinHeight)) cfg.cameraMinHeight = 1.5f;
    if (!std::isfinite(cfg.cameraMaxHeight)) cfg.cameraMaxHeight = 150.0f;
    if (!std::isfinite(cfg.cameraFastMultiplier)) cfg.cameraFastMultiplier = 5.0f;

    cfg.cameraMinHeight = std::clamp(
        cfg.cameraMinHeight,
        kCameraHeightMinBound,
        kCameraHeightMaxBound - kCameraHeightMinSpan
    );
    cfg.cameraMaxHeight = std::clamp(
        cfg.cameraMaxHeight,
        kCameraHeightMinBound + kCameraHeightMinSpan,
        kCameraHeightMaxBound
    );
    if (cfg.cameraMinHeight >= cfg.cameraMaxHeight) {
        cfg.cameraMaxHeight = std::min(kCameraHeightMaxBound, cfg.cameraMinHeight + kCameraHeightMinSpan);
    }

    cfg.cameraFastMultiplier = std::clamp(
        cfg.cameraFastMultiplier,
        kCameraFastMultMin,
        kCameraFastMultMax
    );
}

constexpr const char* kDefaultIni =
    "; Soldiers of Anarchy: Basov Works configuration\n"
    "[General]\n"
    "Enabled=1\n"
    "LiveLog=1\n"
    "LogVerbose=0\n"
    "\n"
    "[Display]\n"
    "DisplayMode=borderless\n"
    "ResolutionWidth=0\n"
    "ResolutionHeight=0\n"
    "KeepFocus=1\n"
    "FixRefusedFrames=1\n"
    "WidescreenHud=1\n"
    "HudScale=large\n"
    "VideoScaling=fit\n"
    "\n"
    "[QoL]\n"
    "SkipIntro=0\n"
    "ActivePause=1\n"
    "ActivePauseShowRoutes=0\n"
    "FixMissingSounds=1\n"
    "FixMission5bVoice=1\n"
    "\n"
    "[Graphics]\n"
    "MaxFps=0\n"
    "Fxaa=1\n"
    "Ssao=1\n"
    "SsaoStrength=0.55\n"
    "DynamicLights=1\n"
    "DynamicLightIntensity=1.0\n"
    "AdaptiveFog=1\n"
    "HdContent=1\n"
    "ObjectLod=0\n"
    "TerrainLod=0\n"
    "VfxWeather=1\n"
    "\n"
    "[Controls]\n"
    "ControlPreset=modern\n"
    "LootHighlight=1\n"
    "LootHighlightKey=18\n"
    "\n"
    "[Camera]\n"
    "CameraExpandLimits=1\n"
    "CameraMinHeight=1.5\n"
    "CameraMaxHeight=150.0\n"
    "CameraFixZoomDrift=1\n"
    "CameraFastMultiplier=5.0\n"
    "\n"
    "[Pathfinding]\n"
    "Enabled=1\n"
    "RouterStepsPerTick=16\n"
    "MaxJobsPerTick=4\n"
    "FixNodeDropBug=1\n"
    "SmartAStar=1\n"
    "VehicleWaitTimeoutMs=2000\n"
    "DeadlockStagger=1\n"
    "AntiOscillation=1\n"
    "InfantryYieldRetries=2\n"
    "\n"
    "[Terrain]\n"
    "MicroDetail=1\n"
    "GrassQuality=3\n"
    "GrassBlastCutout=1\n"
    "GrassBlastRadiusScale=1.0\n"
    "TerrainScorchStrength=0.45\n"
    "BlastPersistence=1\n"
    "BlastDebugLog=0\n";

} // namespace

const char* DisplayModeName(DisplayMode mode) {
    switch (mode) {
        case DisplayMode::Borderless: return "borderless";
        case DisplayMode::Windowed: return "windowed";
        case DisplayMode::Fullscreen: return "fullscreen";
    }
    return "borderless";
}

const char* HudScaleName(HudScale scale) {
    switch (scale) {
        case HudScale::Large: return "large";
        case HudScale::Medium: return "medium";
        case HudScale::Small: return "small";
        case HudScale::Native: return "native";
    }
    return "large";
}

float HudScaleDesignHeight(HudScale scale) {
    switch (scale) {
        case HudScale::Large: return 600.0f;
        case HudScale::Medium: return 720.0f;
        case HudScale::Small: return 900.0f;
        case HudScale::Native: return 1080.0f;
    }
    return 600.0f;
}

const char* VideoScalingName(VideoScaling scaling) {
    switch (scaling) {
        case VideoScaling::Fit: return "fit";
        case VideoScaling::Center: return "center";
    }
    return "fit";
}

const char* ControlPresetName(ControlPreset preset) {
    switch (preset) {
        case ControlPreset::Modern: return "modern";
        case ControlPreset::Classic: return "classic";
    }
    return "modern";
}

Config ParseConfigText(const std::string& text) {
    Config cfg{};
    bool hasDisplayMode = false;
    bool hasBorderlessWindow = false;
    std::istringstream iss(text);
    std::string line;
    std::string section;
    bool firstLine = true;

    while (std::getline(iss, line)) {
        if (firstLine) {
            firstLine = false;
            if (line.size() >= 3 &&
                static_cast<unsigned char>(line[0]) == 0xEF &&
                static_cast<unsigned char>(line[1]) == 0xBB &&
                static_cast<unsigned char>(line[2]) == 0xBF) {
                line.erase(0, 3);
            }
        }
        const auto commentPos = line.find_first_of(";#");
        if (commentPos != std::string::npos) {
            line.erase(commentPos);
        }
        line = Trim(line);
        if (line.empty()) continue;

        if (line.front() == '[' && line.back() == ']') {
            section = ToLower(Trim(line.substr(1, line.size() - 2)));
            continue;
        }

        const auto eq = line.find('=');
        if (eq == std::string::npos) continue;

        const std::string key = ToLower(Trim(line.substr(0, eq)));
        const std::string val = Trim(line.substr(eq + 1));

        if (section == "general") {
            if (key == "enabled") cfg.enabled = ParseBool(val, cfg.enabled);
            else if (key == "livelog") cfg.liveLog = ParseBool(val, cfg.liveLog);
            else if (key == "logverbose") cfg.logVerbose = ParseBool(val, cfg.logVerbose);
        } else if (section == "display") {
            if (key == "displaymode") {
                if (const auto parsed = ParseDisplayMode(val)) {
                    cfg.displayMode = *parsed;
                    hasDisplayMode = true;
                }
            } else if (key == "resolutionwidth") {
                cfg.resolutionWidth = ParseInt(val, cfg.resolutionWidth);
            } else if (key == "resolutionheight") {
                cfg.resolutionHeight = ParseInt(val, cfg.resolutionHeight);
            } else if (key == "borderlesswindow") {
                cfg.borderlessWindow = ParseBool(val, cfg.borderlessWindow);
                hasBorderlessWindow = true;
            } else if (key == "keepfocus") {
                cfg.keepFocus = ParseBool(val, cfg.keepFocus);
            } else if (key == "fixrefusedframes") {
                cfg.fixRefusedFrames = ParseBool(val, cfg.fixRefusedFrames);
            } else if (key == "widescreenhud") {
                cfg.widescreenHud = ParseBool(val, cfg.widescreenHud);
            } else if (key == "hudscale") {
                if (const auto parsed = ParseHudScale(val)) {
                    cfg.hudScale = *parsed;
                }
            } else if (key == "videoscaling") {
                if (const auto parsed = ParseVideoScaling(val)) {
                    cfg.videoScaling = *parsed;
                }
            }
        } else if (section == "qol") {
            if (key == "skipintro") cfg.skipIntro = ParseBool(val, cfg.skipIntro);
            else if (key == "activepause") cfg.activePause = ParseBool(val, cfg.activePause);
            else if (key == "activepauseshowroutes") cfg.activePauseShowRoutes = ParseBool(val, cfg.activePauseShowRoutes);
            else if (key == "fixmissingsounds") cfg.fixMissingSounds = ParseBool(val, cfg.fixMissingSounds);
            else if (key == "fixmission5bvoice") cfg.fixMission5bVoice = ParseBool(val, cfg.fixMission5bVoice);
        } else if (section == "graphics") {
            if (key == "maxfps") {
                cfg.graphics.maxFps = ParseInt(val, cfg.graphics.maxFps);
            } else if (key == "fxaa") {
                cfg.graphics.fxaa = ParseBool(val, cfg.graphics.fxaa);
            } else if (key == "ssao") {
                cfg.graphics.ssao = ParseBool(val, cfg.graphics.ssao);
            } else if (key == "ssaostrength") {
                cfg.graphics.ssaoStrength = ParseFloat(val, cfg.graphics.ssaoStrength);
            } else if (key == "dynamiclights") {
                cfg.graphics.dynamicLights = ParseBool(val, cfg.graphics.dynamicLights);
            } else if (key == "dynamiclightintensity") {
                cfg.graphics.dynamicLightIntensity = ParseFloat(val, cfg.graphics.dynamicLightIntensity);
            } else if (key == "adaptivefog") {
                cfg.graphics.adaptiveFog = ParseBool(val, cfg.graphics.adaptiveFog);
            } else if (key == "hdcontent") {
                cfg.graphics.hdContent = ParseBool(val, cfg.graphics.hdContent);
            } else if (key == "objectlod") {
                cfg.graphics.objectLod = ParseBool(val, cfg.graphics.objectLod);
            } else if (key == "terrainlod") {
                cfg.graphics.terrainLod = ParseBool(val, cfg.graphics.terrainLod);
            } else if (key == "vfxweather") {
                cfg.graphics.vfxWeather = ParseBool(val, cfg.graphics.vfxWeather);
            }
        } else if (section == "controls") {
            if (key == "controlpreset") {
                if (const auto parsed = ParseControlPreset(val)) {
                    cfg.controls.controlPreset = *parsed;
                }
            } else if (key == "loothighlight") {
                cfg.controls.lootHighlight = ParseBool(val, cfg.controls.lootHighlight);
            } else if (key == "loothighlightkey") {
                cfg.controls.lootHighlightKey = ParseInt(val, cfg.controls.lootHighlightKey);
            }
        } else if (section == "camera") {
            if (key == "cameraexpandlimits") {
                cfg.cameraExpandLimits = ParseBool(val, cfg.cameraExpandLimits);
            } else if (key == "cameraminheight") {
                cfg.cameraMinHeight = ParseFloat(val, cfg.cameraMinHeight);
            } else if (key == "cameramaxheight") {
                cfg.cameraMaxHeight = ParseFloat(val, cfg.cameraMaxHeight);
            } else if (key == "camerafixzoomdrift") {
                cfg.cameraFixZoomDrift = ParseBool(val, cfg.cameraFixZoomDrift);
            } else if (key == "camerafastmultiplier") {
                cfg.cameraFastMultiplier = ParseFloat(val, cfg.cameraFastMultiplier);
            }
        } else if (section == "pathfinding") {
            if (key == "enabled") {
                cfg.pathfinding.enabled = ParseBool(val, cfg.pathfinding.enabled);
            } else if (key == "routerstepspertick") {
                cfg.pathfinding.routerStepsPerTick = ParseInt(val, cfg.pathfinding.routerStepsPerTick);
            } else if (key == "maxjobspertick") {
                cfg.pathfinding.maxJobsPerTick = ParseInt(val, cfg.pathfinding.maxJobsPerTick);
            } else if (key == "fixnodedropbug") {
                cfg.pathfinding.fixNodeDropBug = ParseBool(val, cfg.pathfinding.fixNodeDropBug);
            } else if (key == "smartastar") {
                cfg.pathfinding.smartAStar = ParseBool(val, cfg.pathfinding.smartAStar);
            } else if (key == "vehiclewaittimeoutms") {
                cfg.pathfinding.vehicleWaitTimeoutMs = ParseInt(val, cfg.pathfinding.vehicleWaitTimeoutMs);
            } else if (key == "deadlockstagger") {
                cfg.pathfinding.deadlockStagger = ParseBool(val, cfg.pathfinding.deadlockStagger);
            } else if (key == "antioscillation") {
                cfg.pathfinding.antiOscillation = ParseBool(val, cfg.pathfinding.antiOscillation);
            } else if (key == "infantryyieldretries") {
                cfg.pathfinding.infantryYieldRetries = ParseInt(val, cfg.pathfinding.infantryYieldRetries);
            }
        } else if (section == "terrain") {
            if (key == "grassblastcutout") {
                cfg.terrain.grassBlastCutout = ParseBool(val, cfg.terrain.grassBlastCutout);
            } else if (key == "grassblastradiusscale") {
                cfg.terrain.grassBlastRadiusScale = ParseFloat(val, cfg.terrain.grassBlastRadiusScale);
            } else if (key == "blastpersistence") {
                cfg.terrain.blastPersistence = ParseBool(val, cfg.terrain.blastPersistence);
            } else if (key == "blastdebuglog") {
                cfg.terrain.blastDebugLog = ParseBool(val, cfg.terrain.blastDebugLog);
            }
#ifdef BW_ENABLE_CAPTURE_AB
        } else if (section == "capture") {
            if (key == "enabled") {
                cfg.captureEnabled = ParseBool(val, cfg.captureEnabled);
            } else if (key == "spawnvehiclekey") {
                cfg.captureSpawnVehicleKey = ParseInt(val, cfg.captureSpawnVehicleKey);
            }
#endif
        }
    }

    if (!hasDisplayMode && hasBorderlessWindow) {
        cfg.displayMode = cfg.borderlessWindow ? DisplayMode::Borderless : DisplayMode::Fullscreen;
    }
    cfg.borderlessWindow = (cfg.displayMode == DisplayMode::Borderless);
    SanitizeDisplayConfig(cfg);
    SanitizeCameraConfig(cfg);
    SanitizeGraphicsConfig(cfg.graphics);
    SanitizeControlsConfig(cfg.controls);
    SanitizePathfindingConfig(cfg.pathfinding);
    SanitizeTerrainConfig(cfg.terrain);
#ifdef BW_ENABLE_CAPTURE_AB
    cfg.captureSpawnVehicleKey = std::clamp(cfg.captureSpawnVehicleKey, kCaptureKeyMin, kCaptureKeyMax);
#endif
    return cfg;
}

Config LoadConfig(const std::wstring& iniPath) {
    std::ifstream ifs(iniPath.c_str(), std::ios::binary);
    if (!ifs.is_open()) {
        std::ofstream ofs(iniPath.c_str(), std::ios::binary);
        if (ofs.is_open()) {
            ofs << kDefaultIni;
        }
        return Config{};
    }
    std::ostringstream oss;
    oss << ifs.rdbuf();
    return ParseConfigText(oss.str());
}

} // namespace bw
