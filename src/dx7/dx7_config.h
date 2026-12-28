#pragma once

#include <windows.h>

#include <cstdint>
#include <string>

namespace bw::dx7 {

struct RendererConfig {
    uint32_t anisotropy = 16;   // 1, 2, 4, 8, 16
    bool vsync = true;
    bool debugLayer = false;
};

struct ShadowsConfig {
    bool enabled = true;
    uint32_t resolution = 4096; // 1024, 2048, 4096
    float cascade0Distance = 18.0f;
    float cascade1Distance = 55.0f;
    float cascade2Distance = 135.0f;
    float softness = 0.65f;
    float strength = 0.85f;
    bool skipStockShadowRtt = false;
};

struct TerrainConfig {
    bool microDetail = true;
    float microDetailStrength = 0.22f;
    float microNormalStrength = 0.18f;
    float microDetailScale = 1.6f;
    float microDetailFadeStart = 35.0f;
    float microDetailFadeEnd = 95.0f;
};

struct GraphicsConfig {
    int maxFps = 0;                     // clamped 0..500 (0 = uncapped)
    bool fxaa = true;
    bool ssao = true;
    float ssaoStrength = 0.55f;         // clamped 0.0..1.5
    bool dynamicLights = true;
    float dynamicLightIntensity = 1.0f; // clamped 0.0..2.5
    bool adaptiveFog = true;
};

#ifdef BW_ENABLE_CAPTURE_AB
struct Dx7CaptureConfig {
    bool enabled = false;
    std::wstring outputDir = L"captures";
    std::wstring ffmpegPath = L"ffmpeg.exe";
    int toggleVanillaKey = VK_F9;       // 120, clamped 1..254
    int screenshotKey = VK_F10;         // 121, clamped 1..254
    int videoKey = VK_F11;              // 122, clamped 1..254
    int videoHeight = 1440;             // clamped 480..2160
    int videoFps = 60;                  // clamped 15..120
};
#endif

struct Dx7Config {
    RendererConfig renderer{};
    ShadowsConfig shadows{};
    TerrainConfig terrain{};
    GraphicsConfig graphics{};
#ifdef BW_ENABLE_CAPTURE_AB
    Dx7CaptureConfig capture{};
#endif
};

// Resolves the directory containing the given module (or host executable if null).
std::wstring ResolveDx7BaseDirectory(HMODULE moduleHandle);

// Returns the cached base directory initialized by InitDx7Runtime (or host exe dir if uninitialized).
std::wstring GetDx7BaseDirectory();

#ifdef BW_ENABLE_CAPTURE_AB
// Resolves cfg.outputDir relative to baseDir (or GetDx7BaseDirectory() when empty) unless absolute.
std::wstring ResolveDx7CaptureOutputDir(const Dx7CaptureConfig& cfg, const std::wstring& baseDir = L"");
#endif

// Parses [Renderer], [Shadows], [Terrain], [Graphics], and [Capture] sections from INI text.
Dx7Config ParseDx7ConfigText(const std::string& text);

// Reads [Renderer], [Shadows], [Terrain], [Graphics], and [Capture] from soa_bw.ini without
// overwriting or creating a partial file if absent (returns safe defaults when missing).
Dx7Config LoadDx7Config(const std::wstring& iniPath);

// Formats a single-line human-readable summary of active DX7 settings (no em dashes).
std::string FormatDx7ConfigSummary(const Dx7Config& cfg);

// Logs the config summary via bw::Logger.
void LogDx7ConfigSummary(const Dx7Config& cfg);

// Thread-safe one-time initialization for ddraw.dll (opens soa_bw_dx7.log and loads soa_bw.ini).
void InitDx7Runtime(HMODULE dllModule);
void ShutdownDx7Runtime();

// Returns the active runtime configuration (defaults if InitDx7Runtime has not run).
Dx7Config GetDx7Config();

} // namespace bw::dx7
