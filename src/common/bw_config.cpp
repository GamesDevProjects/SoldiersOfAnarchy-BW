#include "common/bw_config.h"

#include <algorithm>
#include <cctype>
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

constexpr const char* kDefaultIni =
    "; Soldiers of Anarchy: Basov Works configuration\n"
    "[General]\n"
    "Enabled=1\n"
    "LiveLog=1\n"
    "LogVerbose=0\n"
    "\n"
    "[Display]\n"
    "DisplayMode=borderless\n"
    "BorderlessWindow=1\n"
    "KeepFocus=1\n"
    "FixRefusedFrames=1\n"
    "WidescreenHud=1\n"
    "\n"
    "[QoL]\n"
    "SkipIntro=1\n"
    "ActivePause=1\n"
    "FixMissingSounds=1\n";

} // namespace

const char* DisplayModeName(DisplayMode mode) {
    switch (mode) {
        case DisplayMode::Borderless: return "borderless";
        case DisplayMode::Windowed: return "windowed";
        case DisplayMode::Fullscreen: return "fullscreen";
    }
    return "borderless";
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
            }
        } else if (section == "qol") {
            if (key == "skipintro") cfg.skipIntro = ParseBool(val, cfg.skipIntro);
            else if (key == "activepause") cfg.activePause = ParseBool(val, cfg.activePause);
            else if (key == "fixmissingsounds") cfg.fixMissingSounds = ParseBool(val, cfg.fixMissingSounds);
        }
    }

    if (!hasDisplayMode && hasBorderlessWindow) {
        cfg.displayMode = cfg.borderlessWindow ? DisplayMode::Borderless : DisplayMode::Fullscreen;
    }
    cfg.borderlessWindow = (cfg.displayMode == DisplayMode::Borderless);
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
