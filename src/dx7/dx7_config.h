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
    uint32_t grassQuality = 3u;     // 0=Off, 1=Low, 2=Medium, 3=High (clamped 0..3)
    float grassHeight = 0.40f;      // meters / world units (clamped 0.10..1.50)
    float grassDensity = 1.0f;      // multiplier (clamped 0.25..2.00)
    float grassDistance = 75.0f;    // fade-out end distance (clamped 20.0..180.0)
    float grassWind = 1.0f;         // wind sway multiplier (clamped 0.0..3.0)
    float grassCrackTufts = 0.35f;  // post-apocalyptic asphalt/concrete crack tuft scale (clamped 0.0..1.5)
    bool grassInteractive = true;   // unit/vehicle grass bending
    bool grassBlastCutout = true;   // dynamic blast/fire grass cutout & static crater fade
    float terrainScorchStrength = 0.45f; // terrain soot/char intensity (clamped 0.0..1.0)
};

struct GraphicsConfig {
    int maxFps = 0;                     // clamped 0..500 (0 = uncapped)
    bool fxaa = true;
    bool ssao = true;
    float ssaoStrength = 0.55f;         // clamped 0.0..1.5
    bool dynamicLights = true;
    float dynamicLightIntensity = 1.0f; // clamped 0.0..2.5
    bool adaptiveFog = true;
    bool hdContent = true;              // HD PBR textures, future HD models & terrain
    bool vfxOverhaul = true;            // Stage 9 Tier-3 VFX overhaul
    bool vfxBloom = true;               // Selective emissive Kawase bloom for VFX
    float vfxBloomStrength = 0.45f;     // clamped 0.0..2.0
    bool vfxHeatHaze = true;            // Quarter-res heat/shockwave refraction
    bool vfxWeather = true;             // Stage 9 Wave 2 3D weather overhaul (rain, splashes, snow)
};

#ifdef BW_ENABLE_CAPTURE_AB
struct Dx7CaptureConfig {
    bool enabled = false;
    std::wstring outputDir = L"captures";
    std::wstring ffmpegPath = L"ffmpeg.exe";
    int helpKey = VK_F1;                // 112, clamped 1..254
    int spawnVehicleKey = VK_F8;        // 119, clamped 1..254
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

// Minimum polling interval for live [Terrain] grass INI hot-reload (~500 ms).
inline constexpr uint64_t kGrassConfigReloadIntervalMs = 500u;

// Reloads ONLY the live-tunable [Terrain] grass and blast/scorch fields from iniPath into
// ioConfig, leaving microDetail and all non-grass settings untouched. Returns true iff the
// file was opened and parsed.
bool ReloadDx7GrassConfigFromFile(const std::wstring& iniPath, Dx7Config& ioConfig);

// Pure/testable throttled hot-reload helper checking LastWriteTime at most every
// kGrassConfigReloadIntervalMs and updating ONLY the live-tunable [Terrain] grass and
// blast/scorch fields on change.
bool MaybeReloadDx7GrassConfigAt(
    const std::wstring& iniPath,
    uint64_t nowMs,
    uint64_t& ioLastCheckMs,
    bool& ioHasLastWriteTime,
    FILETIME& ioLastWriteTime,
    Dx7Config& ioConfig
) noexcept;

// Safe throttled (~500 ms via GetTickCount64) live INI hot-reload for runtime grass and
// blast/scorch tuning. Updates ONLY those [Terrain] fields in the active runtime Dx7Config
// when LastWriteTime changes.
bool MaybeReloadDx7GrassConfig() noexcept;

// Thread-safe one-time initialization for ddraw.dll (opens soa_bw_dx7.log and loads soa_bw.ini).
void InitDx7Runtime(HMODULE dllModule);
void ShutdownDx7Runtime();

// Returns the active runtime configuration (defaults if InitDx7Runtime has not run).
Dx7Config GetDx7Config();

} // namespace bw::dx7
