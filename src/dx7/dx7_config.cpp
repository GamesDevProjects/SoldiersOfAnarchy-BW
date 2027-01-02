#include "dx7/dx7_config.h"

#include "common/bw_logger.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <charconv>
#include <cmath>
#include <cstdio>
#ifdef BW_ENABLE_CAPTURE_AB
#include <filesystem>
#endif
#include <fstream>
#include <mutex>
#include <sstream>

namespace bw::dx7 {

namespace {

std::mutex g_runtimeMutex;
bool g_runtimeInitialized = false;
std::atomic<bool> g_runtimeInitializedAtomic{false};
Dx7Config g_activeConfig{};
std::wstring g_baseDirectory;
std::wstring g_iniPath;
bool g_hasIniLastWriteTime = false;
FILETIME g_iniLastWriteTime{};
std::atomic<uint64_t> g_lastGrassReloadCheckMs{0u};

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

uint32_t ParseUint32(const std::string& v, uint32_t fallback) {
    const std::string trimmed = Trim(v);
    if (trimmed.empty()) return fallback;

    uint32_t parsed = 0;
    const char* const begin = trimmed.data();
    const char* const end = begin + trimmed.size();
    const auto [ptr, ec] = std::from_chars(begin, end, parsed);
    if (ec != std::errc{} || ptr != end) {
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

#ifdef BW_ENABLE_CAPTURE_AB
std::wstring ParseWidePath(const std::string& v, const std::wstring& fallback) {
    std::string trimmed = Trim(v);
    if (trimmed.size() >= 2 && trimmed.front() == '"' && trimmed.back() == '"') {
        trimmed = Trim(trimmed.substr(1, trimmed.size() - 2));
    }
    if (trimmed.empty()) {
        return fallback;
    }

    int needed = MultiByteToWideChar(
        CP_UTF8,
        MB_ERR_INVALID_CHARS,
        trimmed.data(),
        static_cast<int>(trimmed.size()),
        nullptr,
        0
    );
    UINT codePage = CP_UTF8;
    DWORD flags = MB_ERR_INVALID_CHARS;
    if (needed <= 0) {
        codePage = CP_ACP;
        flags = 0u;
        needed = MultiByteToWideChar(
            codePage,
            flags,
            trimmed.data(),
            static_cast<int>(trimmed.size()),
            nullptr,
            0
        );
    }
    if (needed <= 0) {
        return fallback;
    }

    std::wstring out(static_cast<size_t>(needed), L'\0');
    const int written = MultiByteToWideChar(
        codePage,
        flags,
        trimmed.data(),
        static_cast<int>(trimmed.size()),
        out.data(),
        needed
    );
    if (written <= 0) {
        return fallback;
    }
    return out;
}
#endif

uint32_t ParseGrassQuality(const std::string& v, uint32_t fallback) {
    const std::string trimmed = Trim(v);
    if (trimmed.empty()) return fallback;
    if (trimmed.front() == '-') {
        int negVal = 0;
        const char* const begin = trimmed.data();
        const char* const end = begin + trimmed.size();
        const auto [ptr, ec] = std::from_chars(begin, end, negVal);
        if (ec != std::errc{} || ptr != end) {
            return fallback;
        }
        return 0u;
    }
    std::string pos = trimmed;
    if (pos.front() == '+') {
        pos.erase(pos.begin());
        if (pos.empty() || pos.front() == '+' || pos.front() == '-') {
            return fallback;
        }
    }
    return ParseUint32(pos, fallback);
}

bool SameFileTime(const FILETIME& a, const FILETIME& b) noexcept {
    return a.dwLowDateTime == b.dwLowDateTime && a.dwHighDateTime == b.dwHighDateTime;
}

bool CopyGrassConfigFields(const TerrainConfig& src, TerrainConfig& dst) noexcept {
    const bool changed =
        dst.grassQuality != src.grassQuality ||
        dst.grassHeight != src.grassHeight ||
        dst.grassDensity != src.grassDensity ||
        dst.grassDistance != src.grassDistance ||
        dst.grassWind != src.grassWind ||
        dst.grassCrackTufts != src.grassCrackTufts ||
        dst.grassInteractive != src.grassInteractive ||
        dst.grassBlastCutout != src.grassBlastCutout ||
        dst.terrainScorchStrength != src.terrainScorchStrength;

    dst.grassQuality = src.grassQuality;
    dst.grassHeight = src.grassHeight;
    dst.grassDensity = src.grassDensity;
    dst.grassDistance = src.grassDistance;
    dst.grassWind = src.grassWind;
    dst.grassCrackTufts = src.grassCrackTufts;
    dst.grassInteractive = src.grassInteractive;
    dst.grassBlastCutout = src.grassBlastCutout;
    dst.terrainScorchStrength = src.terrainScorchStrength;
    return changed;
}

uint32_t SnapAnisotropy(uint32_t value) {
    if (value <= 1u) return 1u;
    if (value <= 2u) return 2u;
    if (value <= 4u) return 4u;
    if (value <= 8u) return 8u;
    return 16u;
}

uint32_t SnapShadowResolution(uint32_t value) {
    if (value <= 1024u) return 1024u;
    if (value <= 2048u) return 2048u;
    return 4096u;
}

void SanitizeDx7Config(Dx7Config& cfg) {
    cfg.renderer.anisotropy = SnapAnisotropy(cfg.renderer.anisotropy);

    cfg.shadows.resolution = SnapShadowResolution(cfg.shadows.resolution);
    if (!std::isfinite(cfg.shadows.cascade0Distance)) cfg.shadows.cascade0Distance = 18.0f;
    if (!std::isfinite(cfg.shadows.cascade1Distance)) cfg.shadows.cascade1Distance = 55.0f;
    if (!std::isfinite(cfg.shadows.cascade2Distance)) cfg.shadows.cascade2Distance = 135.0f;
    if (!std::isfinite(cfg.shadows.softness)) cfg.shadows.softness = 0.65f;
    if (!std::isfinite(cfg.shadows.strength)) cfg.shadows.strength = 0.85f;

    cfg.shadows.cascade0Distance = std::clamp(cfg.shadows.cascade0Distance, 5.0f, 500.0f);
    cfg.shadows.cascade1Distance = std::clamp(cfg.shadows.cascade1Distance, 15.0f, 1000.0f);
    if (cfg.shadows.cascade1Distance < cfg.shadows.cascade0Distance + 10.0f) {
        cfg.shadows.cascade1Distance = std::min(1000.0f, cfg.shadows.cascade0Distance + 10.0f);
    }
    cfg.shadows.cascade2Distance = std::clamp(cfg.shadows.cascade2Distance, 25.0f, 1500.0f);
    if (cfg.shadows.cascade2Distance < cfg.shadows.cascade1Distance + 10.0f) {
        cfg.shadows.cascade2Distance = std::min(1500.0f, cfg.shadows.cascade1Distance + 10.0f);
    }
    cfg.shadows.softness = std::clamp(cfg.shadows.softness, 0.25f, 4.0f);
    cfg.shadows.strength = std::clamp(cfg.shadows.strength, 0.0f, 1.0f);

    if (!std::isfinite(cfg.terrain.microDetailStrength)) cfg.terrain.microDetailStrength = 0.22f;
    if (!std::isfinite(cfg.terrain.microNormalStrength)) cfg.terrain.microNormalStrength = 0.18f;
    if (!std::isfinite(cfg.terrain.microDetailScale)) cfg.terrain.microDetailScale = 1.6f;
    if (!std::isfinite(cfg.terrain.microDetailFadeStart)) cfg.terrain.microDetailFadeStart = 35.0f;
    if (!std::isfinite(cfg.terrain.microDetailFadeEnd)) cfg.terrain.microDetailFadeEnd = 95.0f;

    cfg.terrain.microDetailStrength = std::clamp(cfg.terrain.microDetailStrength, 0.0f, 1.0f);
    cfg.terrain.microNormalStrength = std::clamp(cfg.terrain.microNormalStrength, 0.0f, 1.0f);
    cfg.terrain.microDetailScale = std::clamp(cfg.terrain.microDetailScale, 0.1f, 16.0f);
    cfg.terrain.microDetailFadeStart = std::clamp(cfg.terrain.microDetailFadeStart, 1.0f, 500.0f);
    cfg.terrain.microDetailFadeEnd = std::clamp(cfg.terrain.microDetailFadeEnd, 2.0f, 1000.0f);
    if (cfg.terrain.microDetailFadeEnd < cfg.terrain.microDetailFadeStart + 1.0f) {
        cfg.terrain.microDetailFadeEnd = std::min(1000.0f, cfg.terrain.microDetailFadeStart + 1.0f);
    }

    cfg.terrain.grassQuality = std::min(cfg.terrain.grassQuality, 3u);
    if (!std::isfinite(cfg.terrain.grassHeight)) cfg.terrain.grassHeight = 0.40f;
    if (!std::isfinite(cfg.terrain.grassDensity)) cfg.terrain.grassDensity = 1.0f;
    if (!std::isfinite(cfg.terrain.grassDistance)) cfg.terrain.grassDistance = 75.0f;
    if (!std::isfinite(cfg.terrain.grassWind)) cfg.terrain.grassWind = 1.0f;
    if (!std::isfinite(cfg.terrain.grassCrackTufts)) cfg.terrain.grassCrackTufts = 0.35f;

    cfg.terrain.grassHeight = std::clamp(cfg.terrain.grassHeight, 0.10f, 1.50f);
    cfg.terrain.grassDensity = std::clamp(cfg.terrain.grassDensity, 0.25f, 2.00f);
    cfg.terrain.grassDistance = std::clamp(cfg.terrain.grassDistance, 20.0f, 180.0f);
    cfg.terrain.grassWind = std::clamp(cfg.terrain.grassWind, 0.0f, 3.0f);
    cfg.terrain.grassCrackTufts = std::clamp(cfg.terrain.grassCrackTufts, 0.0f, 1.5f);
    if (!std::isfinite(cfg.terrain.terrainScorchStrength)) cfg.terrain.terrainScorchStrength = 0.45f;
    cfg.terrain.terrainScorchStrength = std::clamp(cfg.terrain.terrainScorchStrength, 0.0f, 1.0f);

    cfg.graphics.maxFps = std::clamp(cfg.graphics.maxFps, 0, 500);
    if (!std::isfinite(cfg.graphics.ssaoStrength)) cfg.graphics.ssaoStrength = 0.55f;
    if (!std::isfinite(cfg.graphics.dynamicLightIntensity)) cfg.graphics.dynamicLightIntensity = 1.0f;
    if (!std::isfinite(cfg.graphics.vfxBloomStrength)) cfg.graphics.vfxBloomStrength = 0.45f;
    cfg.graphics.ssaoStrength = std::clamp(cfg.graphics.ssaoStrength, 0.0f, 1.5f);
    cfg.graphics.dynamicLightIntensity = std::clamp(cfg.graphics.dynamicLightIntensity, 0.0f, 2.5f);
    cfg.graphics.vfxBloomStrength = std::clamp(cfg.graphics.vfxBloomStrength, 0.0f, 2.0f);

#ifdef BW_ENABLE_CAPTURE_AB
    if (cfg.capture.outputDir.empty()) {
        cfg.capture.outputDir = L"captures";
    }
    if (cfg.capture.ffmpegPath.empty()) {
        cfg.capture.ffmpegPath = L"ffmpeg.exe";
    }
    cfg.capture.helpKey = std::clamp(cfg.capture.helpKey, 1, 254);
    cfg.capture.spawnVehicleKey = std::clamp(cfg.capture.spawnVehicleKey, 1, 254);
    cfg.capture.toggleVanillaKey = std::clamp(cfg.capture.toggleVanillaKey, 1, 254);
    cfg.capture.screenshotKey = std::clamp(cfg.capture.screenshotKey, 1, 254);
    cfg.capture.videoKey = std::clamp(cfg.capture.videoKey, 1, 254);
    cfg.capture.videoHeight = std::clamp(cfg.capture.videoHeight, 480, 2160);
    cfg.capture.videoFps = std::clamp(cfg.capture.videoFps, 15, 120);
#endif
}

std::wstring ExtractDirectoryFromModule(HMODULE moduleHandle) {
    wchar_t path[MAX_PATH]{};
    const DWORD len = GetModuleFileNameW(moduleHandle, path, MAX_PATH);
    if (len == 0 || len >= MAX_PATH) {
        return L"";
    }
    std::wstring s(path, len);
    const auto slash = s.find_last_of(L"\\/");
    return (slash != std::wstring::npos) ? s.substr(0, slash) : L"";
}

} // namespace

std::wstring ResolveDx7BaseDirectory(HMODULE moduleHandle) {
    if (moduleHandle) {
        std::wstring dir = ExtractDirectoryFromModule(moduleHandle);
        if (!dir.empty()) {
            return dir;
        }
    }
    std::wstring exeDir = ExtractDirectoryFromModule(nullptr);
    return exeDir.empty() ? L"." : exeDir;
}

std::wstring GetDx7BaseDirectory() {
    std::lock_guard<std::mutex> lock(g_runtimeMutex);
    if (!g_baseDirectory.empty()) {
        return g_baseDirectory;
    }
    return ResolveDx7BaseDirectory(nullptr);
}

#ifdef BW_ENABLE_CAPTURE_AB
std::wstring ResolveDx7CaptureOutputDir(const Dx7CaptureConfig& cfg, const std::wstring& baseDir) {
    const std::wstring raw = cfg.outputDir.empty() ? L"captures" : cfg.outputDir;
    const std::filesystem::path rawPath(raw);
    if (rawPath.is_absolute()) {
        return rawPath.lexically_normal().wstring();
    }
    const std::wstring effectiveBase = baseDir.empty() ? GetDx7BaseDirectory() : baseDir;
    return (std::filesystem::path(effectiveBase) / rawPath).lexically_normal().wstring();
}
#endif

Dx7Config ParseDx7ConfigText(const std::string& text) {
    Dx7Config cfg{};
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

        if (section == "renderer") {
            if (key == "anisotropy") {
                cfg.renderer.anisotropy = ParseUint32(val, cfg.renderer.anisotropy);
            } else if (key == "vsync") {
                cfg.renderer.vsync = ParseBool(val, cfg.renderer.vsync);
            } else if (key == "debuglayer") {
                cfg.renderer.debugLayer = ParseBool(val, cfg.renderer.debugLayer);
            }
        } else if (section == "shadows") {
            if (key == "enabled") {
                cfg.shadows.enabled = ParseBool(val, cfg.shadows.enabled);
            } else if (key == "resolution") {
                cfg.shadows.resolution = ParseUint32(val, cfg.shadows.resolution);
            } else if (key == "cascade0distance") {
                cfg.shadows.cascade0Distance = ParseFloat(val, cfg.shadows.cascade0Distance);
            } else if (key == "cascade1distance") {
                cfg.shadows.cascade1Distance = ParseFloat(val, cfg.shadows.cascade1Distance);
            } else if (key == "cascade2distance") {
                cfg.shadows.cascade2Distance = ParseFloat(val, cfg.shadows.cascade2Distance);
            } else if (key == "softness") {
                cfg.shadows.softness = ParseFloat(val, cfg.shadows.softness);
            } else if (key == "strength") {
                cfg.shadows.strength = ParseFloat(val, cfg.shadows.strength);
            } else if (key == "skipstockshadowrtt") {
                cfg.shadows.skipStockShadowRtt = ParseBool(val, cfg.shadows.skipStockShadowRtt);
            }
        } else if (section == "terrain") {
            if (key == "microdetail") {
                cfg.terrain.microDetail = ParseBool(val, cfg.terrain.microDetail);
            } else if (key == "microdetailstrength") {
                cfg.terrain.microDetailStrength = ParseFloat(val, cfg.terrain.microDetailStrength);
            } else if (key == "micronormalstrength") {
                cfg.terrain.microNormalStrength = ParseFloat(val, cfg.terrain.microNormalStrength);
            } else if (key == "microdetailscale") {
                cfg.terrain.microDetailScale = ParseFloat(val, cfg.terrain.microDetailScale);
            } else if (key == "microdetailfadestart") {
                cfg.terrain.microDetailFadeStart = ParseFloat(val, cfg.terrain.microDetailFadeStart);
            } else if (key == "microdetailfadeend") {
                cfg.terrain.microDetailFadeEnd = ParseFloat(val, cfg.terrain.microDetailFadeEnd);
            } else if (key == "grassquality") {
                cfg.terrain.grassQuality = ParseGrassQuality(val, cfg.terrain.grassQuality);
            } else if (key == "grassheight") {
                cfg.terrain.grassHeight = ParseFloat(val, cfg.terrain.grassHeight);
            } else if (key == "grassdensity") {
                cfg.terrain.grassDensity = ParseFloat(val, cfg.terrain.grassDensity);
            } else if (key == "grassdistance") {
                cfg.terrain.grassDistance = ParseFloat(val, cfg.terrain.grassDistance);
            } else if (key == "grasswind") {
                cfg.terrain.grassWind = ParseFloat(val, cfg.terrain.grassWind);
            } else if (key == "grasscracktufts") {
                cfg.terrain.grassCrackTufts = ParseFloat(val, cfg.terrain.grassCrackTufts);
            } else if (key == "grassinteractive") {
                cfg.terrain.grassInteractive = ParseBool(val, cfg.terrain.grassInteractive);
            } else if (key == "grassblastcutout") {
                cfg.terrain.grassBlastCutout = ParseBool(val, cfg.terrain.grassBlastCutout);
            } else if (key == "terrainscorchstrength") {
                cfg.terrain.terrainScorchStrength = ParseFloat(val, cfg.terrain.terrainScorchStrength);
            }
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
            } else if (key == "vfxoverhaul") {
                cfg.graphics.vfxOverhaul = ParseBool(val, cfg.graphics.vfxOverhaul);
            } else if (key == "vfxbloom") {
                cfg.graphics.vfxBloom = ParseBool(val, cfg.graphics.vfxBloom);
            } else if (key == "vfxbloomstrength") {
                cfg.graphics.vfxBloomStrength = ParseFloat(val, cfg.graphics.vfxBloomStrength);
            } else if (key == "vfxheathaze") {
                cfg.graphics.vfxHeatHaze = ParseBool(val, cfg.graphics.vfxHeatHaze);
            } else if (key == "vfxweather") {
                cfg.graphics.vfxWeather = ParseBool(val, cfg.graphics.vfxWeather);
            }
#ifdef BW_ENABLE_CAPTURE_AB
        } else if (section == "capture") {
            if (key == "enabled") {
                cfg.capture.enabled = ParseBool(val, cfg.capture.enabled);
            } else if (key == "outputdir") {
                cfg.capture.outputDir = ParseWidePath(val, cfg.capture.outputDir);
            } else if (key == "ffmpegpath") {
                cfg.capture.ffmpegPath = ParseWidePath(val, cfg.capture.ffmpegPath);
            } else if (key == "helpkey") {
                cfg.capture.helpKey = ParseInt(val, cfg.capture.helpKey);
            } else if (key == "spawnvehiclekey") {
                cfg.capture.spawnVehicleKey = ParseInt(val, cfg.capture.spawnVehicleKey);
            } else if (key == "togglevanillakey") {
                cfg.capture.toggleVanillaKey = ParseInt(val, cfg.capture.toggleVanillaKey);
            } else if (key == "screenshotkey") {
                cfg.capture.screenshotKey = ParseInt(val, cfg.capture.screenshotKey);
            } else if (key == "videokey") {
                cfg.capture.videoKey = ParseInt(val, cfg.capture.videoKey);
            } else if (key == "videoheight") {
                cfg.capture.videoHeight = ParseInt(val, cfg.capture.videoHeight);
            } else if (key == "videofps") {
                cfg.capture.videoFps = ParseInt(val, cfg.capture.videoFps);
            }
#endif
        }
    }

    SanitizeDx7Config(cfg);
    return cfg;
}

Dx7Config LoadDx7Config(const std::wstring& iniPath) {
    std::ifstream ifs(iniPath.c_str(), std::ios::binary);
    if (!ifs.is_open()) {
        return Dx7Config{};
    }
    std::ostringstream oss;
    oss << ifs.rdbuf();
    return ParseDx7ConfigText(oss.str());
}

std::string FormatDx7ConfigSummary(const Dx7Config& cfg) {
    char buf[1280];
    std::snprintf(
        buf, sizeof(buf),
        "Renderer(Anisotropy=%u, VSync=%d, DebugLayer=%d) "
        "Shadows(Enabled=%d, Res=%u, C0=%.1f, C1=%.1f, C2=%.1f, Soft=%.2f, Str=%.2f, SkipRtt=%d) "
        "Terrain(MicroDetail=%d, Str=%.2f, Norm=%.2f, Scale=%.2f, Fade=%.1f..%.1f, "
        "GrassQ=%u, GrassH=%.2f, GrassDens=%.2f, GrassDist=%.1f, GrassWind=%.2f, GrassCrack=%.2f, GrassInt=%d, "
        "BlastCut=%d, Scorch=%.2f) "
#ifdef BW_ENABLE_CAPTURE_AB
        "Graphics(MaxFps=%d, Fxaa=%d, Ssao=%d, SsaoStr=%.2f, DynLights=%d, DynLightInt=%.2f, AdaptiveFog=%d, HdContent=%d, Vfx=%d, VfxBloom=%d, VfxBloomStr=%.2f, VfxHeat=%d, VfxWeather=%d) "
        "Capture(Enabled=%d, HelpKey=%d, SpawnKey=%d, ToggleKey=%d, ShotKey=%d, VideoKey=%d, Video=%dp@%dfps)",
#else
        "Graphics(MaxFps=%d, Fxaa=%d, Ssao=%d, SsaoStr=%.2f, DynLights=%d, DynLightInt=%.2f, AdaptiveFog=%d, HdContent=%d, Vfx=%d, VfxBloom=%d, VfxBloomStr=%.2f, VfxHeat=%d, VfxWeather=%d)",
#endif
        cfg.renderer.anisotropy,
        cfg.renderer.vsync ? 1 : 0,
        cfg.renderer.debugLayer ? 1 : 0,
        cfg.shadows.enabled ? 1 : 0,
        cfg.shadows.resolution,
        cfg.shadows.cascade0Distance,
        cfg.shadows.cascade1Distance,
        cfg.shadows.cascade2Distance,
        cfg.shadows.softness,
        cfg.shadows.strength,
        cfg.shadows.skipStockShadowRtt ? 1 : 0,
        cfg.terrain.microDetail ? 1 : 0,
        cfg.terrain.microDetailStrength,
        cfg.terrain.microNormalStrength,
        cfg.terrain.microDetailScale,
        cfg.terrain.microDetailFadeStart,
        cfg.terrain.microDetailFadeEnd,
        cfg.terrain.grassQuality,
        cfg.terrain.grassHeight,
        cfg.terrain.grassDensity,
        cfg.terrain.grassDistance,
        cfg.terrain.grassWind,
        cfg.terrain.grassCrackTufts,
        cfg.terrain.grassInteractive ? 1 : 0,
        cfg.terrain.grassBlastCutout ? 1 : 0,
        cfg.terrain.terrainScorchStrength,
        cfg.graphics.maxFps,
        cfg.graphics.fxaa ? 1 : 0,
        cfg.graphics.ssao ? 1 : 0,
        cfg.graphics.ssaoStrength,
        cfg.graphics.dynamicLights ? 1 : 0,
        cfg.graphics.dynamicLightIntensity,
        cfg.graphics.adaptiveFog ? 1 : 0,
        cfg.graphics.hdContent ? 1 : 0,
        cfg.graphics.vfxOverhaul ? 1 : 0,
        cfg.graphics.vfxBloom ? 1 : 0,
        cfg.graphics.vfxBloomStrength,
        cfg.graphics.vfxHeatHaze ? 1 : 0,
        cfg.graphics.vfxWeather ? 1 : 0
#ifdef BW_ENABLE_CAPTURE_AB
        ,
        cfg.capture.enabled ? 1 : 0,
        cfg.capture.helpKey,
        cfg.capture.spawnVehicleKey,
        cfg.capture.toggleVanillaKey,
        cfg.capture.screenshotKey,
        cfg.capture.videoKey,
        cfg.capture.videoHeight,
        cfg.capture.videoFps
#endif
    );
    return std::string(buf);
}

void LogDx7ConfigSummary(const Dx7Config& cfg) {
    const std::string summary = FormatDx7ConfigSummary(cfg);
    BW_LOG_INFO("DX7 config: %s", summary.c_str());
}

bool ReloadDx7GrassConfigFromFile(const std::wstring& iniPath, Dx7Config& ioConfig) {
    if (iniPath.empty()) {
        return false;
    }
    std::ifstream ifs(iniPath.c_str(), std::ios::binary);
    if (!ifs.is_open()) {
        return false;
    }
    std::ostringstream oss;
    oss << ifs.rdbuf();
    const Dx7Config parsed = ParseDx7ConfigText(oss.str());
    CopyGrassConfigFields(parsed.terrain, ioConfig.terrain);
    return true;
}

bool MaybeReloadDx7GrassConfigAt(
    const std::wstring& iniPath,
    uint64_t nowMs,
    uint64_t& ioLastCheckMs,
    bool& ioHasLastWriteTime,
    FILETIME& ioLastWriteTime,
    Dx7Config& ioConfig
) noexcept {
    if (iniPath.empty()) {
        return false;
    }
    if (ioLastCheckMs != 0u && nowMs >= ioLastCheckMs &&
        (nowMs - ioLastCheckMs) < kGrassConfigReloadIntervalMs) {
        return false;
    }
    ioLastCheckMs = nowMs;

    WIN32_FILE_ATTRIBUTE_DATA attr{};
    if (!GetFileAttributesExW(iniPath.c_str(), GetFileExInfoStandard, &attr)) {
        return false;
    }
    if (ioHasLastWriteTime && SameFileTime(attr.ftLastWriteTime, ioLastWriteTime)) {
        return false;
    }

    try {
        Dx7Config temp{};
        if (!ReloadDx7GrassConfigFromFile(iniPath, temp)) {
            return false;
        }
        CopyGrassConfigFields(temp.terrain, ioConfig.terrain);
        ioLastWriteTime = attr.ftLastWriteTime;
        ioHasLastWriteTime = true;
        return true;
    } catch (...) {
        return false;
    }
}

bool MaybeReloadDx7GrassConfig() noexcept {
    if (!g_runtimeInitializedAtomic.load(std::memory_order_acquire)) {
        return false;
    }

    const uint64_t nowMs = GetTickCount64();
    uint64_t prevMs = g_lastGrassReloadCheckMs.load(std::memory_order_acquire);
    if (prevMs != 0u && nowMs >= prevMs && (nowMs - prevMs) < kGrassConfigReloadIntervalMs) {
        return false;
    }
    if (!g_lastGrassReloadCheckMs.compare_exchange_strong(prevMs, nowMs, std::memory_order_acq_rel)) {
        return false;
    }

    try {
        std::wstring iniPath;
        bool hasLastWriteTime = false;
        FILETIME lastWriteTime{};
        {
            std::lock_guard<std::mutex> lock(g_runtimeMutex);
            if (!g_runtimeInitialized || g_iniPath.empty()) {
                return false;
            }
            iniPath = g_iniPath;
            hasLastWriteTime = g_hasIniLastWriteTime;
            lastWriteTime = g_iniLastWriteTime;
        }

        WIN32_FILE_ATTRIBUTE_DATA attr{};
        if (!GetFileAttributesExW(iniPath.c_str(), GetFileExInfoStandard, &attr)) {
            return false;
        }
        if (hasLastWriteTime && SameFileTime(attr.ftLastWriteTime, lastWriteTime)) {
            return false;
        }

        Dx7Config temp{};
        if (!ReloadDx7GrassConfigFromFile(iniPath, temp)) {
            return false;
        }

        bool changed = false;
        TerrainConfig updatedTerrain{};
        {
            std::lock_guard<std::mutex> lock(g_runtimeMutex);
            if (!g_runtimeInitialized) {
                return false;
            }
            changed = CopyGrassConfigFields(temp.terrain, g_activeConfig.terrain);
            g_iniLastWriteTime = attr.ftLastWriteTime;
            g_hasIniLastWriteTime = true;
            updatedTerrain = g_activeConfig.terrain;
        }

        if (changed) {
            BW_LOG_INFO(
                "DX7 grass config hot-reloaded: GrassQ=%u, GrassH=%.2f, GrassDens=%.2f, "
                "GrassDist=%.1f, GrassWind=%.2f, GrassCrack=%.2f, GrassInt=%d, BlastCut=%d, Scorch=%.2f",
                updatedTerrain.grassQuality,
                updatedTerrain.grassHeight,
                updatedTerrain.grassDensity,
                updatedTerrain.grassDistance,
                updatedTerrain.grassWind,
                updatedTerrain.grassCrackTufts,
                updatedTerrain.grassInteractive ? 1 : 0,
                updatedTerrain.grassBlastCutout ? 1 : 0,
                updatedTerrain.terrainScorchStrength
            );
        }
        return true;
    } catch (...) {
        return false;
    }
}

void InitDx7Runtime(HMODULE dllModule) {
    std::lock_guard<std::mutex> lock(g_runtimeMutex);
    if (g_runtimeInitialized) {
        return;
    }

    const std::wstring baseDir = ResolveDx7BaseDirectory(dllModule);
    g_baseDirectory = baseDir;
    g_iniPath = baseDir + L"\\soa_bw.ini";
    bw::Logger::Init(baseDir + L"\\soa_bw_dx7.log");
    g_activeConfig = LoadDx7Config(g_iniPath);

    WIN32_FILE_ATTRIBUTE_DATA attr{};
    if (GetFileAttributesExW(g_iniPath.c_str(), GetFileExInfoStandard, &attr)) {
        g_iniLastWriteTime = attr.ftLastWriteTime;
        g_hasIniLastWriteTime = true;
    } else {
        g_iniLastWriteTime = FILETIME{};
        g_hasIniLastWriteTime = false;
    }
    g_lastGrassReloadCheckMs.store(GetTickCount64(), std::memory_order_release);

    g_runtimeInitialized = true;
    g_runtimeInitializedAtomic.store(true, std::memory_order_release);

    BW_LOG_INFO("Soldiers of Anarchy: Basov Works D3D11 Renderer v1.0.0 (ddraw.dll) initialized");
    LogDx7ConfigSummary(g_activeConfig);
}

void ShutdownDx7Runtime() {
    std::lock_guard<std::mutex> lock(g_runtimeMutex);
    if (!g_runtimeInitialized) {
        return;
    }
    BW_LOG_INFO("Soldiers of Anarchy: Basov Works D3D11 Renderer (ddraw.dll) shutdown");
    bw::Logger::Shutdown();
    g_runtimeInitialized = false;
    g_runtimeInitializedAtomic.store(false, std::memory_order_release);
    g_iniPath.clear();
    g_hasIniLastWriteTime = false;
    g_iniLastWriteTime = FILETIME{};
    g_lastGrassReloadCheckMs.store(0u, std::memory_order_release);
}

Dx7Config GetDx7Config() {
    MaybeReloadDx7GrassConfig();
    std::lock_guard<std::mutex> lock(g_runtimeMutex);
    return g_activeConfig;
}

} // namespace bw::dx7
