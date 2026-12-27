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

constexpr float kCameraHeightMinBound = 0.1f;
constexpr float kCameraHeightMaxBound = 1000.0f;
constexpr float kCameraHeightMinSpan = 1.0f;
constexpr float kCameraFastMultMin = 1.0f;
constexpr float kCameraFastMultMax = 50.0f;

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
    "KeepFocus=1\n"
    "FixRefusedFrames=1\n"
    "WidescreenHud=1\n"
    "HudScale=large\n"
    "\n"
    "[QoL]\n"
    "SkipIntro=1\n"
    "ActivePause=1\n"
    "FixMissingSounds=1\n"
    "\n"
    "[Camera]\n"
    "CameraExpandLimits=1\n"
    "CameraMinHeight=1.5\n"
    "CameraMaxHeight=150.0\n"
    "CameraFixZoomDrift=1\n"
    "CameraFastMultiplier=5.0\n";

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

Config ParseConfigText(const std::string& text) {
    Config cfg{};
    bool hasDisplayMode = false;
    bool hasBorderlessWindow = false;
    std::istringstream iss(text);
    std::string line;
    std::string section;

    while (std::getline(iss, line)) {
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
            }
        } else if (section == "qol") {
            if (key == "skipintro") cfg.skipIntro = ParseBool(val, cfg.skipIntro);
            else if (key == "activepause") cfg.activePause = ParseBool(val, cfg.activePause);
            else if (key == "fixmissingsounds") cfg.fixMissingSounds = ParseBool(val, cfg.fixMissingSounds);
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
        }
    }

    if (!hasDisplayMode && hasBorderlessWindow) {
        cfg.displayMode = cfg.borderlessWindow ? DisplayMode::Borderless : DisplayMode::Fullscreen;
    }
    cfg.borderlessWindow = (cfg.displayMode == DisplayMode::Borderless);
    SanitizeCameraConfig(cfg);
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
