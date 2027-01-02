#include "common/bw_aob.h"
#include "common/bw_achievements.h"
#include "common/bw_char_pose.h"
#include "common/bw_config.h"
#include "common/bw_dx7_bridge_abi.h"
#include "common/bw_logger.h"
#include "common/bw_memory.h"
#include "common/bw_signatures.h"
#include "hook/bw_build_info.h"
#include "hook/bw_design_space.h"
#include "hook/bw_game_state.h"
#include "hook/bw_input_guard.h"
#include "hook/bw_movescript_coop.h"
#include "hook/bw_runtime.h"
#include "hook/bw_smart_astar.h"
#include "hook/patch_active_pause.h"
#include "hook/patch_achievements.h"
#include "hook/patch_blast_cutout.h"
#include "hook/patch_camera.h"
#ifdef BW_ENABLE_CAPTURE_AB
#include "hook/patch_capture_dev.h"
#endif
#include "hook/patch_ddraw_frame.h"
#include "hook/patch_dynamic_lights.h"
#include "hook/patch_grass_bridge.h"
#include "hook/patch_live_log.h"
#include "hook/patch_lod.h"
#include "hook/patch_loot_highlight.h"
#include "hook/patch_missing_sounds.h"
#include "hook/patch_sound_volume.h"
#include "hook/patch_mission5b_voice.h"
#include "hook/patch_modern_controls.h"
#include "hook/patch_pathfinding_movescript.h"
#include "hook/patch_pathfinding_router.h"
#include "hook/patch_pbr_bridge.h"
#include "hook/patch_render_pass.h"
#include "hook/patch_skinned_char.h"
#include "hook/patch_skip_intro.h"
#include "hook/patch_vfx_bridge.h"
#include "hook/patch_widescreen_core.h"
#include "hook/patch_widescreen_layout.h"
#include "hook/patch_widescreen_ui.h"
#include "hook/patch_window_focus.h"

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <tuple>
#include <vector>

namespace {

int g_failures = 0;

void Expect(bool cond, const char* expr, int line) {
    if (!cond) {
        std::fprintf(stderr, "FAIL line %d: %s\n", line, expr);
        ++g_failures;
    }
}

#define EXPECT(expr) Expect((expr), #expr, __LINE__)

using TestCreateFileAFn = HANDLE(WINAPI*)(
    LPCSTR, DWORD, DWORD, LPSECURITY_ATTRIBUTES, DWORD, DWORD, HANDLE);

TestCreateFileAFn g_chainedOrigCreateFileA = nullptr;
int g_chainedCreateFileACalls = 0;

HANDLE WINAPI TestChainedCreateFileA(
    LPCSTR lpFileName,
    DWORD dwDesiredAccess,
    DWORD dwShareMode,
    LPSECURITY_ATTRIBUTES lpSecurityAttributes,
    DWORD dwCreationDisposition,
    DWORD dwFlagsAndAttributes,
    HANDLE hTemplateFile
) {
    ++g_chainedCreateFileACalls;
    return g_chainedOrigCreateFileA(
        lpFileName,
        dwDesiredAccess,
        dwShareMode,
        lpSecurityAttributes,
        dwCreationDisposition,
        dwFlagsAndAttributes,
        hTemplateFile
    );
}

std::string ReadTextFile(const std::filesystem::path& path) {
    std::ifstream ifs(path, std::ios::binary);
    std::ostringstream oss;
    oss << ifs.rdbuf();
    return oss.str();
}

std::filesystem::path MakeUniqueTempDir(const wchar_t* tag) {
    const auto base = std::filesystem::temp_directory_path();
    const std::wstring name =
        std::wstring(L"soa_bw_test_") + tag + L"_" + std::to_wstring(GetCurrentProcessId());
    const auto dir = base / name;
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    std::filesystem::create_directories(dir, ec);
    return dir;
}

void TestAoBScanner() {
    const auto pat = bw::ParseAoBPattern("55 8B EC ?? 68 ? ? ? ?");
    EXPECT(pat.has_value());
    EXPECT(pat->bytes.size() == 9);
    EXPECT(pat->mask[3] == 0);
    EXPECT(pat->mask[4] == 1 && pat->bytes[4] == 0x68);

    const std::vector<uint8_t> buf = {
        0x90, 0x90,
        0x55, 0x8B, 0xEC, 0xAA, 0x68, 0x11, 0x22, 0x33, 0x44,
        0xC3
    };
    const auto hit = bw::ScanUnique(buf.data(), buf.size(), "55 8B EC ?? 68 ?? ?? ?? ??");
    EXPECT(hit.has_value());
    EXPECT(*hit == reinterpret_cast<uintptr_t>(buf.data() + 2));

    // Duplicate match must fail ScanUnique.
    const std::vector<uint8_t> dup = {0x55, 0x8B, 0xEC, 0x55, 0x8B, 0xEC};
    EXPECT(!bw::ScanUnique(dup.data(), dup.size(), "55 8B EC").has_value());
    EXPECT(!bw::ParseAoBPattern("ZZ 00").has_value());

    // Offline PE section helpers must reject missing files and invalid patterns gracefully.
    EXPECT(!bw::LoadPeFileSection(L"nonexistent_bw_pe_file.exe", ".text").has_value());
    bw::PeFileSection synthetic{};
    synthetic.imageBase = 0x00400000u;
    synthetic.virtualAddress = 0x00001000u;
    synthetic.bytes = buf;
    const auto count = bw::CountPeFileSectionMatches(synthetic, "55 8B EC ?? 68 ?? ?? ?? ??");
    EXPECT(count.has_value() && *count == 1);
    const auto va = bw::ScanPeFileSectionUnique(synthetic, "55 8B EC ?? 68 ?? ?? ?? ??");
    EXPECT(va.has_value() && *va == 0x00401002u);
    EXPECT(!bw::CountPeFileSectionMatches(synthetic, "ZZ").has_value());
    EXPECT(!bw::ScanPeFileSectionUnique(synthetic, "90").has_value()); // 2 matches -> nullopt

    // Unconditional PE32 disk smoke test against the running bw_tests.exe binary itself.
    std::wstring selfExePath(MAX_PATH, L'\0');
    DWORD selfPathLen = 0;
    while (true) {
        selfPathLen = GetModuleFileNameW(nullptr, selfExePath.data(), static_cast<DWORD>(selfExePath.size()));
        if (selfPathLen == 0 || selfPathLen < selfExePath.size()) {
            selfExePath.resize(selfPathLen);
            break;
        }
        selfExePath.resize(selfExePath.size() * 2);
    }
    EXPECT(!selfExePath.empty());
    const auto selfText = bw::LoadPeFileSection(selfExePath, ".text");
    EXPECT(selfText.has_value());
    if (selfText) {
        EXPECT(!selfText->bytes.empty());
        EXPECT(selfText->imageBase != 0);
        EXPECT(selfText->virtualAddress != 0);
        EXPECT(selfText->rawOffset != 0);
        const auto wildcardCount = bw::CountPeFileSectionMatches(selfExePath, ".text", "??");
        EXPECT(wildcardCount.has_value() && *wildcardCount == selfText->bytes.size());
    }
    EXPECT(!bw::LoadPeFileSection(selfExePath, ".no_such").has_value());
}

void TestConfigParser() {
    // Defaults
    const bw::Config defaults = bw::ParseConfigText("");
    EXPECT(defaults.enabled == true);
    EXPECT(defaults.liveLog == true);
    EXPECT(defaults.displayMode == bw::DisplayMode::Borderless);
    EXPECT(defaults.borderlessWindow == true);
    EXPECT(defaults.keepFocus == true);
    EXPECT(defaults.fixRefusedFrames == true);
    EXPECT(defaults.widescreenHud == true);
    EXPECT(defaults.hudScale == bw::HudScale::Large);
    EXPECT(defaults.videoScaling == bw::VideoScaling::Fit);
    EXPECT(defaults.skipIntro == false);
    EXPECT(defaults.activePause == true);
    EXPECT(defaults.activePauseShowRoutes == false);
    EXPECT(defaults.fixMissingSounds == true);
    EXPECT(defaults.fixMission5bVoice == true);
    EXPECT(defaults.graphics.maxFps == 0);
    EXPECT(defaults.graphics.fxaa == true);
    EXPECT(defaults.graphics.ssao == true);
    EXPECT(std::fabs(defaults.graphics.ssaoStrength - 0.55f) < 1e-6f);
    EXPECT(defaults.graphics.dynamicLights == true);
    EXPECT(std::fabs(defaults.graphics.dynamicLightIntensity - 1.0f) < 1e-6f);
    EXPECT(defaults.graphics.adaptiveFog == true);
    EXPECT(defaults.controls.controlPreset == bw::ControlPreset::Modern);
    EXPECT(defaults.controls.lootHighlight == true);
    EXPECT(defaults.controls.lootHighlightKey == 18);
    EXPECT(std::string(bw::ControlPresetName(bw::ControlPreset::Modern)) == "modern");
    EXPECT(std::string(bw::ControlPresetName(bw::ControlPreset::Classic)) == "classic");
    EXPECT(defaults.cameraExpandLimits == true);
    EXPECT(std::fabs(defaults.cameraMinHeight - 1.5f) < 1e-6f);
    EXPECT(std::fabs(defaults.cameraMaxHeight - 150.0f) < 1e-6f);
    EXPECT(defaults.cameraFixZoomDrift == true);
    EXPECT(std::fabs(defaults.cameraFastMultiplier - 5.0f) < 1e-6f);
    EXPECT(defaults.pathfinding.enabled == true);
    EXPECT(defaults.pathfinding.routerStepsPerTick == 16);
    EXPECT(defaults.pathfinding.maxJobsPerTick == 4);
    EXPECT(defaults.pathfinding.fixNodeDropBug == true);
    EXPECT(defaults.pathfinding.smartAStar == true);
    EXPECT(defaults.pathfinding.vehicleWaitTimeoutMs == 2000);
    EXPECT(defaults.pathfinding.deadlockStagger == true);
    EXPECT(defaults.pathfinding.antiOscillation == true);
    EXPECT(defaults.pathfinding.infantryYieldRetries == 2);
    EXPECT(defaults.terrain.grassBlastCutout == true);
    EXPECT(std::fabs(defaults.terrain.grassBlastRadiusScale - 1.0f) < 1e-6f);
    EXPECT(defaults.terrain.blastPersistence == true);
    EXPECT(defaults.terrain.blastDebugLog == false);
    EXPECT(defaults.logVerbose == false);
    EXPECT(std::string(bw::DisplayModeName(bw::DisplayMode::Borderless)) == "borderless");
    EXPECT(std::string(bw::DisplayModeName(bw::DisplayMode::Windowed)) == "windowed");
    EXPECT(std::string(bw::DisplayModeName(bw::DisplayMode::Fullscreen)) == "fullscreen");
    EXPECT(std::string(bw::HudScaleName(bw::HudScale::Large)) == "large");
    EXPECT(std::string(bw::HudScaleName(bw::HudScale::Medium)) == "medium");
    EXPECT(std::string(bw::HudScaleName(bw::HudScale::Small)) == "small");
    EXPECT(std::string(bw::HudScaleName(bw::HudScale::Native)) == "native");
    EXPECT(std::fabs(bw::HudScaleDesignHeight(bw::HudScale::Large) - 600.0f) < 1e-6f);
    EXPECT(std::fabs(bw::HudScaleDesignHeight(bw::HudScale::Medium) - 720.0f) < 1e-6f);
    EXPECT(std::fabs(bw::HudScaleDesignHeight(bw::HudScale::Small) - 900.0f) < 1e-6f);
    EXPECT(std::fabs(bw::HudScaleDesignHeight(bw::HudScale::Native) - 1080.0f) < 1e-6f);
    EXPECT(std::string(bw::VideoScalingName(bw::VideoScaling::Fit)) == "fit");
    EXPECT(std::string(bw::VideoScalingName(bw::VideoScaling::Center)) == "center");

    const char* sample =
        "; comment\n"
        "[General]\n"
        "Enabled = true\n"
        "LiveLog = 0\n"
        "LogVerbose = 1\n"
        "[Display]\n"
        "BorderlessWindow = off\n"
        "KeepFocus = yes\n"
        "FixRefusedFrames = 0\n"
        "WidescreenHud = 0\n"
        "[QoL]\n"
        "SkipIntro = true\n"
        "ActivePause = on\n"
        "FixMissingSounds = 1\n";

    const bw::Config cfg = bw::ParseConfigText(sample);
    EXPECT(cfg.enabled == true);
    EXPECT(cfg.liveLog == false);
    EXPECT(cfg.logVerbose == true);
    EXPECT(cfg.displayMode == bw::DisplayMode::Fullscreen);
    EXPECT(cfg.borderlessWindow == false);
    EXPECT(cfg.keepFocus == true);
    EXPECT(cfg.fixRefusedFrames == false);
    EXPECT(cfg.widescreenHud == false);
    EXPECT(cfg.skipIntro == true);
    EXPECT(cfg.activePause == true);
    EXPECT(cfg.fixMissingSounds == true);

    // Explicit DisplayMode values (case-insensitive, trimmed).
    const bw::Config windowed = bw::ParseConfigText("[Display]\nDisplayMode = WINDOWED \n");
    EXPECT(windowed.displayMode == bw::DisplayMode::Windowed);
    EXPECT(windowed.borderlessWindow == false);

    const bw::Config fullscreen = bw::ParseConfigText("[Display]\nDisplayMode = Fullscreen\nKeepFocus = 0\n");
    EXPECT(fullscreen.displayMode == bw::DisplayMode::Fullscreen);
    EXPECT(fullscreen.borderlessWindow == false);
    EXPECT(fullscreen.keepFocus == false);

    const bw::Config borderless = bw::ParseConfigText("[Display]\nDisplayMode = borderless\n");
    EXPECT(borderless.displayMode == bw::DisplayMode::Borderless);
    EXPECT(borderless.borderlessWindow == true);

    // Explicit DisplayMode takes precedence over legacy BorderlessWindow in either order.
    const bw::Config modeWins1 = bw::ParseConfigText(
        "[Display]\nBorderlessWindow = 1\nDisplayMode = windowed\n");
    EXPECT(modeWins1.displayMode == bw::DisplayMode::Windowed);
    EXPECT(modeWins1.borderlessWindow == false);

    const bw::Config modeWins2 = bw::ParseConfigText(
        "[Display]\nDisplayMode = borderless\nBorderlessWindow = 0\n");
    EXPECT(modeWins2.displayMode == bw::DisplayMode::Borderless);
    EXPECT(modeWins2.borderlessWindow == true);

    // Legacy BorderlessWindow fallback when DisplayMode is omitted or invalid.
    const bw::Config legacyOn = bw::ParseConfigText("[Display]\nBorderlessWindow = 1\n");
    EXPECT(legacyOn.displayMode == bw::DisplayMode::Borderless);
    EXPECT(legacyOn.borderlessWindow == true);

    const bw::Config legacyOff = bw::ParseConfigText("[Display]\nBorderlessWindow = 0\n");
    EXPECT(legacyOff.displayMode == bw::DisplayMode::Fullscreen);
    EXPECT(legacyOff.borderlessWindow == false);

    const bw::Config invalidWithLegacyOff =
        bw::ParseConfigText("[Display]\nDisplayMode = invalid_mode\nBorderlessWindow = 0\n");
    EXPECT(invalidWithLegacyOff.displayMode == bw::DisplayMode::Fullscreen);
    EXPECT(invalidWithLegacyOff.borderlessWindow == false);

    const bw::Config invalidMode = bw::ParseConfigText("[Display]\nDisplayMode = invalid_mode\n");
    EXPECT(invalidMode.displayMode == bw::DisplayMode::Borderless);
    EXPECT(invalidMode.borderlessWindow == true);

    const bw::Config liveEnabled = bw::ParseConfigText("[General]\nLiveLog = 1\n");
    EXPECT(liveEnabled.liveLog == true);

    const bw::Config liveDisabled = bw::ParseConfigText("[General]\nLiveLog = false\n");
    EXPECT(liveDisabled.liveLog == false);

    const bw::Config refusedOn = bw::ParseConfigText("[Display]\nFixRefusedFrames = true\n");
    EXPECT(refusedOn.fixRefusedFrames == true);

    const bw::Config refusedOff = bw::ParseConfigText("[Display]\nFixRefusedFrames = off\n");
    EXPECT(refusedOff.fixRefusedFrames == false);

    const bw::Config soundsOff = bw::ParseConfigText("[QoL]\nFixMissingSounds = 0\n");
    EXPECT(soundsOff.fixMissingSounds == false);

    const bw::Config soundsOn = bw::ParseConfigText("[QoL]\nFixMissingSounds = true\n");
    EXPECT(soundsOn.fixMissingSounds == true);

    const bw::Config pauseOff = bw::ParseConfigText("[QoL]\nActivePause = 0\n");
    EXPECT(pauseOff.activePause == false);

    const bw::Config pauseOn = bw::ParseConfigText("[QoL]\nActivePause = true\nActivePauseShowRoutes = 1\n");
    EXPECT(pauseOn.activePause == true);
    EXPECT(pauseOn.activePauseShowRoutes == true);

    // [Display] HudScale parsing (case-insensitive, trimmed, invalid falls back to Large).
    EXPECT(bw::ParseConfigText("[Display]\nHudScale = large\n").hudScale == bw::HudScale::Large);
    EXPECT(bw::ParseConfigText("[Display]\nHudScale = MEDIUM \n").hudScale == bw::HudScale::Medium);
    EXPECT(bw::ParseConfigText("[Display]\nHudScale = Small\n").hudScale == bw::HudScale::Small);
    EXPECT(bw::ParseConfigText("[Display]\nHudScale = NATIVE\n").hudScale == bw::HudScale::Native);
    EXPECT(bw::ParseConfigText("[Display]\nHudScale = huge\n").hudScale == bw::HudScale::Large);
    EXPECT(bw::ParseConfigText("[Display]\nHudScale = small\nHudScale = bogus\n").hudScale == bw::HudScale::Small);

    // [Display] VideoScaling parsing (case-insensitive, aliases, invalid falls back to Fit).
    EXPECT(bw::ParseConfigText("[Display]\nVideoScaling = fit\n").videoScaling == bw::VideoScaling::Fit);
    EXPECT(bw::ParseConfigText("[Display]\nVideoScaling = SCALE \n").videoScaling == bw::VideoScaling::Fit);
    EXPECT(bw::ParseConfigText("[Display]\nVideoScaling = center\n").videoScaling == bw::VideoScaling::Center);
    EXPECT(bw::ParseConfigText("[Display]\nVideoScaling = Centered\n").videoScaling == bw::VideoScaling::Center);
    EXPECT(bw::ParseConfigText("[Display]\nVideoScaling = native\n").videoScaling == bw::VideoScaling::Center);
    EXPECT(bw::ParseConfigText("[Display]\nVideoScaling = bogus\n").videoScaling == bw::VideoScaling::Fit);
    EXPECT(bw::ParseConfigText("[Display]\nVideoScaling = center\nVideoScaling = bogus\n").videoScaling == bw::VideoScaling::Center);

    // [Camera] section parsing, validation, and clamping.
    {
        const bw::Config camCustom = bw::ParseConfigText(
            "[Camera]\n"
            "CameraExpandLimits = 0\n"
            "CameraMinHeight = +2.25\n"
            "CameraMaxHeight = 240.5\n"
            "CameraFixZoomDrift = false\n"
            "CameraFastMultiplier = 3.5\n"
        );
        EXPECT(camCustom.cameraExpandLimits == false);
        EXPECT(std::fabs(camCustom.cameraMinHeight - 2.25f) < 1e-6f);
        EXPECT(std::fabs(camCustom.cameraMaxHeight - 240.5f) < 1e-6f);
        EXPECT(camCustom.cameraFixZoomDrift == false);
        EXPECT(std::fabs(camCustom.cameraFastMultiplier - 3.5f) < 1e-6f);

        // Non-finite and malformed floats fall back to defaults.
        const bw::Config camBad = bw::ParseConfigText(
            "[Camera]\n"
            "CameraMinHeight = nan\n"
            "CameraMaxHeight = inf\n"
            "CameraFastMultiplier = 1.5xyz\n"
        );
        EXPECT(std::fabs(camBad.cameraMinHeight - 1.5f) < 1e-6f);
        EXPECT(std::fabs(camBad.cameraMaxHeight - 150.0f) < 1e-6f);
        EXPECT(std::fabs(camBad.cameraFastMultiplier - 5.0f) < 1e-6f);

        // Inverted or equal bounds are clamped so min < max strictly.
        const bw::Config camInverted = bw::ParseConfigText(
            "[Camera]\n"
            "CameraMinHeight = 200.0\n"
            "CameraMaxHeight = 50.0\n"
            "CameraFastMultiplier = 0.25\n"
        );
        EXPECT(camInverted.cameraMinHeight < camInverted.cameraMaxHeight);
        EXPECT(std::fabs(camInverted.cameraMinHeight - 200.0f) < 1e-6f);
        EXPECT(std::fabs(camInverted.cameraMaxHeight - 201.0f) < 1e-6f);
        EXPECT(std::fabs(camInverted.cameraFastMultiplier - 1.0f) < 1e-6f);

        const bw::Config camEqual = bw::ParseConfigText(
            "[Camera]\n"
            "CameraMinHeight = 30.0\n"
            "CameraMaxHeight = 30.0\n"
        );
        EXPECT(camEqual.cameraMinHeight < camEqual.cameraMaxHeight);

        // Extreme negative / huge values clamp cleanly to finite range with min < max.
        const bw::Config camNeg = bw::ParseConfigText(
            "[Camera]\n"
            "CameraMinHeight = -10.0\n"
            "CameraMaxHeight = -2.0\n"
            "CameraFastMultiplier = -5.0\n"
        );
        EXPECT(camNeg.cameraMinHeight > 0.0f);
        EXPECT(camNeg.cameraMinHeight < camNeg.cameraMaxHeight);
        EXPECT(std::fabs(camNeg.cameraFastMultiplier - 1.0f) < 1e-6f);

        const bw::Config camHuge = bw::ParseConfigText(
            "[Camera]\n"
            "CameraMinHeight = 99999.0\n"
            "CameraMaxHeight = 99999.0\n"
            "CameraFastMultiplier = 999.0\n"
        );
        EXPECT(std::isfinite(camHuge.cameraMinHeight) && std::isfinite(camHuge.cameraMaxHeight));
        EXPECT(camHuge.cameraMinHeight < camHuge.cameraMaxHeight);
        EXPECT(camHuge.cameraMaxHeight <= 1000.0f);
        EXPECT(camHuge.cameraFastMultiplier >= 1.0f && camHuge.cameraFastMultiplier <= 50.0f);
    }

    // [Pathfinding] section parsing, invalid fallbacks, and safe clamping.
    {
        const bw::Config pfCustom = bw::ParseConfigText(
            "[Pathfinding]\n"
            "Enabled = 0\n"
            "RouterStepsPerTick = +32\n"
            "MaxJobsPerTick = 8\n"
            "FixNodeDropBug = false\n"
            "SmartAStar = off\n"
            "VehicleWaitTimeoutMs = 3500\n"
            "DeadlockStagger = no\n"
            "AntiOscillation = 0\n"
            "InfantryYieldRetries = 5\n"
        );
        EXPECT(pfCustom.pathfinding.enabled == false);
        EXPECT(pfCustom.pathfinding.routerStepsPerTick == 32);
        EXPECT(pfCustom.pathfinding.maxJobsPerTick == 8);
        EXPECT(pfCustom.pathfinding.fixNodeDropBug == false);
        EXPECT(pfCustom.pathfinding.smartAStar == false);
        EXPECT(pfCustom.pathfinding.vehicleWaitTimeoutMs == 3500);
        EXPECT(pfCustom.pathfinding.deadlockStagger == false);
        EXPECT(pfCustom.pathfinding.antiOscillation == false);
        EXPECT(pfCustom.pathfinding.infantryYieldRetries == 5);

        // Exact lower and upper boundary values pass through unchanged.
        const bw::Config pfMinBounds = bw::ParseConfigText(
            "[Pathfinding]\n"
            "RouterStepsPerTick = 1\n"
            "MaxJobsPerTick = 1\n"
            "VehicleWaitTimeoutMs = 500\n"
            "InfantryYieldRetries = 0\n"
        );
        EXPECT(pfMinBounds.pathfinding.routerStepsPerTick == 1);
        EXPECT(pfMinBounds.pathfinding.maxJobsPerTick == 1);
        EXPECT(pfMinBounds.pathfinding.vehicleWaitTimeoutMs == 500);
        EXPECT(pfMinBounds.pathfinding.infantryYieldRetries == 0);

        const bw::Config pfMaxBounds = bw::ParseConfigText(
            "[Pathfinding]\n"
            "RouterStepsPerTick = 64\n"
            "MaxJobsPerTick = 16\n"
            "VehicleWaitTimeoutMs = 8000\n"
            "InfantryYieldRetries = 8\n"
        );
        EXPECT(pfMaxBounds.pathfinding.routerStepsPerTick == 64);
        EXPECT(pfMaxBounds.pathfinding.maxJobsPerTick == 16);
        EXPECT(pfMaxBounds.pathfinding.vehicleWaitTimeoutMs == 8000);
        EXPECT(pfMaxBounds.pathfinding.infantryYieldRetries == 8);

        // Below-minimum and negative values clamp cleanly to lower bounds.
        const bw::Config pfLow = bw::ParseConfigText(
            "[Pathfinding]\n"
            "RouterStepsPerTick = 0\n"
            "MaxJobsPerTick = -10\n"
            "VehicleWaitTimeoutMs = 100\n"
            "InfantryYieldRetries = -3\n"
        );
        EXPECT(pfLow.pathfinding.routerStepsPerTick == 1);
        EXPECT(pfLow.pathfinding.maxJobsPerTick == 1);
        EXPECT(pfLow.pathfinding.vehicleWaitTimeoutMs == 500);
        EXPECT(pfLow.pathfinding.infantryYieldRetries == 0);

        // Above-maximum values clamp cleanly to upper bounds.
        const bw::Config pfHigh = bw::ParseConfigText(
            "[Pathfinding]\n"
            "RouterStepsPerTick = 500\n"
            "MaxJobsPerTick = 999\n"
            "VehicleWaitTimeoutMs = 60000\n"
            "InfantryYieldRetries = 99\n"
        );
        EXPECT(pfHigh.pathfinding.routerStepsPerTick == 64);
        EXPECT(pfHigh.pathfinding.maxJobsPerTick == 16);
        EXPECT(pfHigh.pathfinding.vehicleWaitTimeoutMs == 8000);
        EXPECT(pfHigh.pathfinding.infantryYieldRetries == 8);

        // Malformed / non-integer / out-of-range values fall back to safe defaults.
        const bw::Config pfBad = bw::ParseConfigText(
            "[Pathfinding]\n"
            "Enabled = maybe\n"
            "RouterStepsPerTick = 16.5\n"
            "MaxJobsPerTick = 4abc\n"
            "VehicleWaitTimeoutMs = ++2000\n"
            "InfantryYieldRetries = 99999999999999999999\n"
        );
        EXPECT(pfBad.pathfinding.enabled == true);
        EXPECT(pfBad.pathfinding.routerStepsPerTick == 16);
        EXPECT(pfBad.pathfinding.maxJobsPerTick == 4);
        EXPECT(pfBad.pathfinding.vehicleWaitTimeoutMs == 2000);
        EXPECT(pfBad.pathfinding.infantryYieldRetries == 2);
    }

    // [Graphics], [Controls], and [QoL] FixMission5bVoice parsing, clamping, and fallbacks.
    {
        const bw::Config s4Custom = bw::ParseConfigText(
            "[Graphics]\n"
            "MaxFps = 120\n"
            "Fxaa = 0\n"
            "Ssao = false\n"
            "SsaoStrength = 1.25\n"
            "DynamicLights = off\n"
            "DynamicLightIntensity = 2.15\n"
            "AdaptiveFog = no\n"
            "[Controls]\n"
            "ControlPreset = CLASSIC \n"
            "LootHighlight = 0\n"
            "LootHighlightKey = 16\n"
            "[QoL]\n"
            "FixMission5bVoice = 0\n"
        );
        EXPECT(s4Custom.graphics.maxFps == 120);
        EXPECT(s4Custom.graphics.fxaa == false);
        EXPECT(s4Custom.graphics.ssao == false);
        EXPECT(std::fabs(s4Custom.graphics.ssaoStrength - 1.25f) < 1e-6f);
        EXPECT(s4Custom.graphics.dynamicLights == false);
        EXPECT(std::fabs(s4Custom.graphics.dynamicLightIntensity - 2.15f) < 1e-6f);
        EXPECT(s4Custom.graphics.adaptiveFog == false);
        EXPECT(s4Custom.controls.controlPreset == bw::ControlPreset::Classic);
        EXPECT(s4Custom.controls.lootHighlight == false);
        EXPECT(s4Custom.controls.lootHighlightKey == 16);
        EXPECT(s4Custom.fixMission5bVoice == false);

        // Exact lower and upper bounds pass through unchanged.
        const bw::Config s4Min = bw::ParseConfigText(
            "[Graphics]\nMaxFps=0\nSsaoStrength=0.0\nDynamicLightIntensity=0.0\n"
            "[Controls]\nControlPreset=modern\nLootHighlightKey=1\n"
        );
        EXPECT(s4Min.graphics.maxFps == 0);
        EXPECT(std::fabs(s4Min.graphics.ssaoStrength - 0.0f) < 1e-6f);
        EXPECT(std::fabs(s4Min.graphics.dynamicLightIntensity - 0.0f) < 1e-6f);
        EXPECT(s4Min.controls.controlPreset == bw::ControlPreset::Modern);
        EXPECT(s4Min.controls.lootHighlightKey == 1);

        const bw::Config s4Max = bw::ParseConfigText(
            "[Graphics]\nMaxFps=500\nSsaoStrength=1.5\nDynamicLightIntensity=2.5\n"
            "[Controls]\nLootHighlightKey=254\n"
        );
        EXPECT(s4Max.graphics.maxFps == 500);
        EXPECT(std::fabs(s4Max.graphics.ssaoStrength - 1.5f) < 1e-6f);
        EXPECT(std::fabs(s4Max.graphics.dynamicLightIntensity - 2.5f) < 1e-6f);
        EXPECT(s4Max.controls.lootHighlightKey == 254);

        // Out-of-range clamping.
        const bw::Config s4Low = bw::ParseConfigText(
            "[Graphics]\nMaxFps=-60\nSsaoStrength=-0.5\nDynamicLightIntensity=-2.0\n"
            "[Controls]\nLootHighlightKey=0\n"
        );
        EXPECT(s4Low.graphics.maxFps == 0);
        EXPECT(std::fabs(s4Low.graphics.ssaoStrength - 0.0f) < 1e-6f);
        EXPECT(std::fabs(s4Low.graphics.dynamicLightIntensity - 0.0f) < 1e-6f);
        EXPECT(s4Low.controls.lootHighlightKey == 1);

        const bw::Config s4High = bw::ParseConfigText(
            "[Graphics]\nMaxFps=999\nSsaoStrength=9.0\nDynamicLightIntensity=10.0\n"
            "[Controls]\nLootHighlightKey=512\n"
        );
        EXPECT(s4High.graphics.maxFps == 500);
        EXPECT(std::fabs(s4High.graphics.ssaoStrength - 1.5f) < 1e-6f);
        EXPECT(std::fabs(s4High.graphics.dynamicLightIntensity - 2.5f) < 1e-6f);
        EXPECT(s4High.controls.lootHighlightKey == 254);

        // Malformed / non-finite values fall back cleanly to defaults.
        const bw::Config s4Bad = bw::ParseConfigText(
            "[Graphics]\nMaxFps=60.5\nFxaa=maybe\nSsaoStrength=nan\nDynamicLightIntensity=inf\nAdaptiveFog=bogus\n"
            "[Controls]\nControlPreset=retro\nLootHighlight=nope\nLootHighlightKey=alt\n"
            "[QoL]\nFixMission5bVoice=invalid\n"
        );
        EXPECT(s4Bad.graphics.maxFps == 0);
        EXPECT(s4Bad.graphics.fxaa == true);
        EXPECT(std::fabs(s4Bad.graphics.ssaoStrength - 0.55f) < 1e-6f);
        EXPECT(std::fabs(s4Bad.graphics.dynamicLightIntensity - 1.0f) < 1e-6f);
        EXPECT(s4Bad.graphics.adaptiveFog == true);
        EXPECT(s4Bad.controls.controlPreset == bw::ControlPreset::Modern);
        EXPECT(s4Bad.controls.lootHighlight == true);
        EXPECT(s4Bad.controls.lootHighlightKey == 18);
        EXPECT(s4Bad.fixMission5bVoice == true);
    }

    // Verify LoadConfig writes DisplayMode=borderless (without redundant BorderlessWindow),
    // FixRefusedFrames=1, SkipIntro=0, FixMissingSounds=1, LiveLog=1, and [Camera] defaults.
    const auto dir = MakeUniqueTempDir(L"cfg");
    const auto iniPath = dir / L"soa_bw.ini";
    const bw::Config loaded = bw::LoadConfig(iniPath.wstring());
    EXPECT(loaded.liveLog == true);
    EXPECT(loaded.displayMode == bw::DisplayMode::Borderless);
    EXPECT(loaded.borderlessWindow == true);
    EXPECT(loaded.keepFocus == true);
    EXPECT(loaded.fixRefusedFrames == true);
    EXPECT(loaded.skipIntro == false);
    EXPECT(loaded.fixMissingSounds == true);
    EXPECT(loaded.cameraExpandLimits == true);
    EXPECT(std::fabs(loaded.cameraMinHeight - 1.5f) < 1e-6f);
    EXPECT(std::fabs(loaded.cameraMaxHeight - 150.0f) < 1e-6f);
    EXPECT(loaded.cameraFixZoomDrift == true);
    EXPECT(std::fabs(loaded.cameraFastMultiplier - 5.0f) < 1e-6f);
    const std::string written = ReadTextFile(iniPath);
    EXPECT(written.find("LiveLog=1") != std::string::npos);
    EXPECT(written.find("DisplayMode=borderless") != std::string::npos);
    EXPECT(written.find("BorderlessWindow") == std::string::npos);
    EXPECT(written.find("KeepFocus=1") != std::string::npos);
    EXPECT(written.find("FixRefusedFrames=1") != std::string::npos);
    EXPECT(written.find("WidescreenHud=1") != std::string::npos);
    EXPECT(written.find("HudScale=large") != std::string::npos);
    EXPECT(written.find("VideoScaling=fit") != std::string::npos);
    EXPECT(written.find("SkipIntro=0") != std::string::npos);
    EXPECT(written.find("ActivePause=1") != std::string::npos);
    EXPECT(written.find("FixMissingSounds=1") != std::string::npos);
    EXPECT(written.find("FixMission5bVoice=1") != std::string::npos);
    EXPECT(written.find("[Graphics]") != std::string::npos);
    EXPECT(written.find("MaxFps=0") != std::string::npos);
    EXPECT(written.find("Fxaa=1") != std::string::npos);
    EXPECT(written.find("Ssao=1") != std::string::npos);
    EXPECT(written.find("SsaoStrength=0.55") != std::string::npos);
    EXPECT(written.find("DynamicLights=1") != std::string::npos);
    EXPECT(written.find("DynamicLightIntensity=1.0") != std::string::npos);
    EXPECT(written.find("AdaptiveFog=1") != std::string::npos);
    EXPECT(written.find("ObjectLod=0") != std::string::npos);
    EXPECT(written.find("TerrainLod=0") != std::string::npos);
    EXPECT(loaded.graphics.objectLod == false);
    EXPECT(loaded.graphics.terrainLod == false);
    {
        const bw::Config lodOn = bw::ParseConfigText("[Graphics]\nObjectLod = 1\nTerrainLod = true\n");
        EXPECT(lodOn.graphics.objectLod == true);
        EXPECT(lodOn.graphics.terrainLod == true);
    }
    EXPECT(written.find("[Controls]") != std::string::npos);
    EXPECT(written.find("ControlPreset=modern") != std::string::npos);
    EXPECT(written.find("LootHighlight=1") != std::string::npos);
    EXPECT(written.find("LootHighlightKey=18") != std::string::npos);
    EXPECT(written.find("[Camera]") != std::string::npos);
    EXPECT(written.find("CameraExpandLimits=1") != std::string::npos);
    EXPECT(written.find("CameraMinHeight=1.5") != std::string::npos);
    EXPECT(written.find("CameraMaxHeight=150.0") != std::string::npos);
    EXPECT(written.find("CameraFixZoomDrift=1") != std::string::npos);
    EXPECT(written.find("CameraFastMultiplier=5.0") != std::string::npos);
    EXPECT(written.find("[Pathfinding]") != std::string::npos);
    EXPECT(written.find("[Pathfinding]\nEnabled=1") != std::string::npos);
    EXPECT(written.find("RouterStepsPerTick=16") != std::string::npos);
    EXPECT(written.find("MaxJobsPerTick=4") != std::string::npos);
    EXPECT(written.find("FixNodeDropBug=1") != std::string::npos);
    EXPECT(written.find("SmartAStar=1") != std::string::npos);
    EXPECT(written.find("VehicleWaitTimeoutMs=2000") != std::string::npos);
    EXPECT(written.find("DeadlockStagger=1") != std::string::npos);
    EXPECT(written.find("AntiOscillation=1") != std::string::npos);
    EXPECT(written.find("InfantryYieldRetries=2") != std::string::npos);
    EXPECT(written.find("[Terrain]") != std::string::npos);
    EXPECT(written.find("MicroDetail=1") != std::string::npos);
    EXPECT(written.find("GrassQuality=3") != std::string::npos);
    EXPECT(written.find("GrassBlastCutout=1") != std::string::npos);
    EXPECT(written.find("GrassBlastRadiusScale=1.0") != std::string::npos);
    EXPECT(written.find("TerrainScorchStrength=0.45") != std::string::npos);
    EXPECT(written.find("BlastPersistence=1") != std::string::npos);
    EXPECT(written.find("BlastDebugLog=0") != std::string::npos);
    EXPECT(written.find("[Capture]") == std::string::npos); // never emit [Capture] in public default INI
    EXPECT(written.find("\xE2\x80\x94") == std::string::npos); // zero em dashes

    const bw::Config reloaded = bw::LoadConfig(iniPath.wstring());
    EXPECT(reloaded.displayMode == bw::DisplayMode::Borderless);
    EXPECT(reloaded.borderlessWindow == true);
    EXPECT(reloaded.keepFocus == true);
    EXPECT(reloaded.liveLog == true);
    EXPECT(reloaded.cameraExpandLimits == true);
    EXPECT(std::fabs(reloaded.cameraMinHeight - 1.5f) < 1e-6f);
    EXPECT(std::fabs(reloaded.cameraMaxHeight - 150.0f) < 1e-6f);
    EXPECT(reloaded.cameraFixZoomDrift == true);
    EXPECT(std::fabs(reloaded.cameraFastMultiplier - 5.0f) < 1e-6f);
    EXPECT(reloaded.pathfinding.enabled == true);
    EXPECT(reloaded.pathfinding.routerStepsPerTick == 16);
    EXPECT(reloaded.pathfinding.maxJobsPerTick == 4);
    EXPECT(reloaded.pathfinding.fixNodeDropBug == true);
    EXPECT(reloaded.pathfinding.smartAStar == true);
    EXPECT(reloaded.pathfinding.vehicleWaitTimeoutMs == 2000);
    EXPECT(reloaded.pathfinding.deadlockStagger == true);
    EXPECT(reloaded.pathfinding.antiOscillation == true);
    EXPECT(reloaded.pathfinding.infantryYieldRetries == 2);
    EXPECT(reloaded.fixMission5bVoice == true);
    EXPECT(reloaded.graphics.maxFps == 0);
    EXPECT(reloaded.graphics.fxaa == true);
    EXPECT(reloaded.graphics.ssao == true);
    EXPECT(std::fabs(reloaded.graphics.ssaoStrength - 0.55f) < 1e-6f);
    EXPECT(reloaded.graphics.dynamicLights == true);
    EXPECT(std::fabs(reloaded.graphics.dynamicLightIntensity - 1.0f) < 1e-6f);
    EXPECT(reloaded.graphics.adaptiveFog == true);
    EXPECT(reloaded.controls.controlPreset == bw::ControlPreset::Modern);
    EXPECT(reloaded.controls.lootHighlight == true);
    EXPECT(reloaded.controls.lootHighlightKey == 18);
    EXPECT(reloaded.terrain.grassBlastCutout == true);
    EXPECT(std::fabs(reloaded.terrain.grassBlastRadiusScale - 1.0f) < 1e-6f);
    EXPECT(reloaded.terrain.blastPersistence == true);
    EXPECT(reloaded.terrain.blastDebugLog == false);

    // [Terrain] Stage 5.6 blast/scorch key parsing, clamping, and invalid fallbacks.
    {
        const bw::Config tCustom = bw::ParseConfigText(
            "[Terrain]\n"
            "MicroDetail = 0\n"
            "GrassQuality = 2\n"
            "GrassBlastCutout = 0\n"
            "GrassBlastRadiusScale = 1.75\n"
            "TerrainScorchStrength = 0.80\n"
            "BlastPersistence = false\n"
            "BlastDebugLog = 1\n"
        );
        EXPECT(tCustom.terrain.grassBlastCutout == false);
        EXPECT(std::fabs(tCustom.terrain.grassBlastRadiusScale - 1.75f) < 1e-6f);
        EXPECT(tCustom.terrain.blastPersistence == false);
        EXPECT(tCustom.terrain.blastDebugLog == true);

        const bw::Config tMin = bw::ParseConfigText("[Terrain]\nGrassBlastRadiusScale = 0.25\n");
        EXPECT(std::fabs(tMin.terrain.grassBlastRadiusScale - 0.25f) < 1e-6f);

        const bw::Config tMax = bw::ParseConfigText("[Terrain]\nGrassBlastRadiusScale = 3.0\n");
        EXPECT(std::fabs(tMax.terrain.grassBlastRadiusScale - 3.0f) < 1e-6f);

        const bw::Config tClampLow = bw::ParseConfigText("[Terrain]\nGrassBlastRadiusScale = 0.05\n");
        EXPECT(std::fabs(tClampLow.terrain.grassBlastRadiusScale - 0.25f) < 1e-6f);

        const bw::Config tClampNeg = bw::ParseConfigText("[Terrain]\nGrassBlastRadiusScale = -4.0\n");
        EXPECT(std::fabs(tClampNeg.terrain.grassBlastRadiusScale - 0.25f) < 1e-6f);

        const bw::Config tClampHigh = bw::ParseConfigText("[Terrain]\nGrassBlastRadiusScale = 12.5\n");
        EXPECT(std::fabs(tClampHigh.terrain.grassBlastRadiusScale - 3.0f) < 1e-6f);

        const bw::Config tBad = bw::ParseConfigText(
            "[Terrain]\n"
            "GrassBlastCutout = maybe\n"
            "GrassBlastRadiusScale = nan\n"
            "BlastPersistence = invalid\n"
            "BlastDebugLog = bogus\n"
        );
        EXPECT(tBad.terrain.grassBlastCutout == true);
        EXPECT(std::fabs(tBad.terrain.grassBlastRadiusScale - 1.0f) < 1e-6f);
        EXPECT(tBad.terrain.blastPersistence == true);
        EXPECT(tBad.terrain.blastDebugLog == false);

        const bw::Config tInf = bw::ParseConfigText("[Terrain]\nGrassBlastRadiusScale = inf\n");
        EXPECT(std::fabs(tInf.terrain.grassBlastRadiusScale - 1.0f) < 1e-6f);
    }

    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
}

void TestWindowFocusLogic() {
    const bw::WindowRect workArea{0, 40, 1920, 1080}; // 1920x1040 work area (e.g. top taskbar)
    const bw::MonitorMetrics primary2560{bw::WindowRect{0, 0, 2560, 1440}, workArea};
    const bw::MonitorMetrics primary1920{bw::WindowRect{0, 0, 1920, 1080}, workArea};
    const bw::MonitorMetrics offsetMonitor{
        bw::WindowRect{1920, 100, 3840, 1180},
        bw::WindowRect{1920, 140, 3840, 1180}
    };
    const bw::MonitorMetrics emptyMonitor{bw::WindowRect{0, 0, 0, 0}, workArea};

    // 0. Live primary monitor query returns valid rcMonitor and rcWork bounds.
    {
        const bw::MonitorMetrics live = bw::QueryPrimaryMonitorMetrics();
        EXPECT(live.monitor.right > live.monitor.left);
        EXPECT(live.monitor.bottom > live.monitor.top);
        EXPECT(live.workArea.right > live.workArea.left);
        EXPECT(live.workArea.bottom > live.workArea.top);
    }

    // 1. Borderless mode: WS_POPUP | WS_VISIBLE, strip WS_EX_TOPMOST, monitor origin and size.
    {
        bw::WindowCreateParams in{};
        in.exStyle = WS_EX_APPWINDOW | WS_EX_TOPMOST;
        in.style = WS_OVERLAPPEDWINDOW;
        in.x = 100;
        in.y = 50;
        in.width = 800;
        in.height = 600;

        const bw::WindowCreateParams out = bw::ComputeWindowCreateParams(
            bw::DisplayMode::Borderless, in, primary2560, 1920, 1080, false);
        EXPECT(out.style == static_cast<uint32_t>(WS_POPUP | WS_VISIBLE));
        EXPECT((out.exStyle & WS_EX_TOPMOST) == 0);
        EXPECT((out.exStyle & WS_EX_APPWINDOW) != 0);
        EXPECT(out.x == 0);
        EXPECT(out.y == 0);
        EXPECT(out.width == 2560);
        EXPECT(out.height == 1440);

        // Non-zero monitor origin (rcMonitor.left/top) is respected alongside dimensions.
        const bw::WindowCreateParams offsetOut = bw::ComputeWindowCreateParams(
            bw::DisplayMode::Borderless, in, offsetMonitor, 1280, 720, false);
        EXPECT(offsetOut.x == 1920);
        EXPECT(offsetOut.y == 100);
        EXPECT(offsetOut.width == 1920);
        EXPECT(offsetOut.height == 1080);

        // Fallback to registry resolution at (0, 0) if monitor metrics are unavailable.
        const bw::WindowCreateParams regFallback = bw::ComputeWindowCreateParams(
            bw::DisplayMode::Borderless, in, emptyMonitor, 1600, 900, false);
        EXPECT(regFallback.x == 0);
        EXPECT(regFallback.y == 0);
        EXPECT(regFallback.width == 1600);
        EXPECT(regFallback.height == 900);

        // Fallback to passed dimensions if both monitor and registry are unavailable.
        const bw::WindowCreateParams passFallback = bw::ComputeWindowCreateParams(
            bw::DisplayMode::Borderless, in, emptyMonitor, 0, 0, false);
        EXPECT(passFallback.x == 0);
        EXPECT(passFallback.y == 0);
        EXPECT(passFallback.width == 800);
        EXPECT(passFallback.height == 600);
    }

    // 2. Windowed mode: WS_OVERLAPPEDWINDOW, AdjustWindowRectEx exact client size, centered in work area.
    {
        bw::WindowCreateParams in{};
        in.exStyle = WS_EX_APPWINDOW | WS_EX_TOPMOST;
        in.style = WS_OVERLAPPEDWINDOW;
        in.x = 0;
        in.y = 0;
        in.width = 800;
        in.height = 600;

        const bw::WindowCreateParams out = bw::ComputeWindowCreateParams(
            bw::DisplayMode::Windowed, in, primary1920, 1280, 720, false);
        EXPECT((out.style & WS_OVERLAPPEDWINDOW) == WS_OVERLAPPEDWINDOW);
        EXPECT((out.style & WS_POPUP) == 0);
        EXPECT((out.exStyle & WS_EX_TOPMOST) == 0);

        RECT expectedRc{0, 0, 1280, 720};
        EXPECT(AdjustWindowRectEx(&expectedRc, out.style, FALSE, out.exStyle) != FALSE);
        const int32_t expectedW = static_cast<int32_t>(expectedRc.right - expectedRc.left);
        const int32_t expectedH = static_cast<int32_t>(expectedRc.bottom - expectedRc.top);
        EXPECT(expectedW > 1280);
        EXPECT(expectedH > 720);
        EXPECT(out.width == expectedW);
        EXPECT(out.height == expectedH);
        EXPECT(out.x == workArea.left + ((workArea.right - workArea.left) - expectedW) / 2);
        EXPECT(out.y == workArea.top + ((workArea.bottom - workArea.top) - expectedH) / 2);

        // When registry resolution is absent, falls back to passed width/height (still adjusted).
        const bw::WindowCreateParams fallbackOut = bw::ComputeWindowCreateParams(
            bw::DisplayMode::Windowed, in, primary1920, 0, 0, false);
        RECT expectedFallback{0, 0, 800, 600};
        EXPECT(AdjustWindowRectEx(&expectedFallback, fallbackOut.style, FALSE, fallbackOut.exStyle) != FALSE);
        EXPECT(fallbackOut.width == expectedFallback.right - expectedFallback.left);
        EXPECT(fallbackOut.height == expectedFallback.bottom - expectedFallback.top);

        // Oversized client area must clamp top-left to workArea so the title bar stays reachable.
        const bw::WindowCreateParams oversized = bw::ComputeWindowCreateParams(
            bw::DisplayMode::Windowed, in, primary1920, 1920, 1080, false);
        EXPECT(oversized.x == workArea.left);
        EXPECT(oversized.y == workArea.top);
    }

    // 3. Fullscreen mode: parameters pass through completely untouched.
    {
        bw::WindowCreateParams in{};
        in.exStyle = WS_EX_APPWINDOW | WS_EX_TOPMOST;
        in.style = WS_POPUP;
        in.x = 12;
        in.y = 34;
        in.width = 800;
        in.height = 600;

        const bw::WindowCreateParams out = bw::ComputeWindowCreateParams(
            bw::DisplayMode::Fullscreen, in, primary1920, 1280, 720, false);
        EXPECT(out.exStyle == in.exStyle);
        EXPECT(out.style == in.style);
        EXPECT(out.x == in.x);
        EXPECT(out.y == in.y);
        EXPECT(out.width == in.width);
        EXPECT(out.height == in.height);
    }

    // 4. CreateWindowExA scoping predicate (zero collateral on child windows or -o dialog).
    constexpr uintptr_t kCreateRet = 0x00628257u;
    const void* const fakeParent = reinterpret_cast<const void*>(0x1234);
    EXPECT(bw::ShouldInterceptMainWindowCreate(true, kCreateRet, kCreateRet, WS_OVERLAPPEDWINDOW, nullptr));
    EXPECT(bw::ShouldInterceptMainWindowCreate(true, kCreateRet, kCreateRet, WS_POPUP, nullptr));
    EXPECT(!bw::ShouldInterceptMainWindowCreate(false, kCreateRet, kCreateRet, WS_OVERLAPPEDWINDOW, nullptr));
    EXPECT(!bw::ShouldInterceptMainWindowCreate(true, kCreateRet + 4, kCreateRet, WS_OVERLAPPEDWINDOW, nullptr));
    EXPECT(!bw::ShouldInterceptMainWindowCreate(true, kCreateRet, 0, WS_OVERLAPPEDWINDOW, nullptr));
    EXPECT(!bw::ShouldInterceptMainWindowCreate(true, kCreateRet, kCreateRet, WS_CHILD | WS_VISIBLE, nullptr));
    EXPECT(!bw::ShouldInterceptMainWindowCreate(true, kCreateRet, kCreateRet, WS_OVERLAPPEDWINDOW, fakeParent));

    // 5. ShowWindow focus-loss SW_MINIMIZE suppression predicate (both paths).
    const void* const mainHwnd = reinterpret_cast<const void*>(0x00110022);
    const void* const dialogHwnd = reinterpret_cast<const void*>(0x00330044);
    constexpr uintptr_t kMin1Ret = 0x0062853Fu;
    constexpr uintptr_t kMin2Ret = 0x0062865Au;
    EXPECT(bw::ShouldSuppressShowWindow(true, mainHwnd, mainHwnd, SW_MINIMIZE, kMin1Ret, kMin1Ret, kMin2Ret));
    EXPECT(bw::ShouldSuppressShowWindow(true, mainHwnd, mainHwnd, SW_MINIMIZE, kMin2Ret, kMin1Ret, kMin2Ret));
    EXPECT(!bw::ShouldSuppressShowWindow(false, mainHwnd, mainHwnd, SW_MINIMIZE, kMin1Ret, kMin1Ret, kMin2Ret));
    EXPECT(!bw::ShouldSuppressShowWindow(true, mainHwnd, dialogHwnd, SW_MINIMIZE, kMin1Ret, kMin1Ret, kMin2Ret));
    EXPECT(!bw::ShouldSuppressShowWindow(true, nullptr, mainHwnd, SW_MINIMIZE, kMin1Ret, kMin1Ret, kMin2Ret));
    EXPECT(!bw::ShouldSuppressShowWindow(true, mainHwnd, mainHwnd, SW_SHOWNORMAL, kMin1Ret, kMin1Ret, kMin2Ret));
    EXPECT(!bw::ShouldSuppressShowWindow(true, mainHwnd, mainHwnd, SW_MINIMIZE, 0x00629999u, kMin1Ret, kMin2Ret));

    // 6. SetWindowLongA WS_SYSMENU suppression predicate (borderless only, both return sites,
    //    regardless of KeepFocus=0/1).
    constexpr uintptr_t kActivateStyleRet = 0x00628641u;
    constexpr uintptr_t kSizeStyleRet = 0x006285F6u;
    const auto styleWithSysMenu = static_cast<int32_t>(WS_POPUP | WS_VISIBLE | WS_SYSMENU);
    const auto styleNoSysMenu = static_cast<int32_t>(WS_POPUP | WS_VISIBLE);
    // WM_ACTIVATEAPP return site: suppressed in Borderless for both KeepFocus=1 and KeepFocus=0.
    EXPECT(bw::ShouldSuppressSetWindowLongStyle(
        true, bw::DisplayMode::Borderless, mainHwnd, mainHwnd, GWL_STYLE, styleWithSysMenu,
        kActivateStyleRet, kActivateStyleRet, kSizeStyleRet));
    EXPECT(bw::ShouldSuppressSetWindowLongStyle(
        false, bw::DisplayMode::Borderless, mainHwnd, mainHwnd, GWL_STYLE, styleWithSysMenu,
        kActivateStyleRet, kActivateStyleRet, kSizeStyleRet));
    // WM_SIZE(SIZE_MINIMIZED/SIZE_MAXHIDE) return site: suppressed in Borderless for both KeepFocus=1 and KeepFocus=0.
    EXPECT(bw::ShouldSuppressSetWindowLongStyle(
        true, bw::DisplayMode::Borderless, mainHwnd, mainHwnd, GWL_STYLE, styleWithSysMenu,
        kSizeStyleRet, kActivateStyleRet, kSizeStyleRet));
    EXPECT(bw::ShouldSuppressSetWindowLongStyle(
        false, bw::DisplayMode::Borderless, mainHwnd, mainHwnd, GWL_STYLE, styleWithSysMenu,
        kSizeStyleRet, kActivateStyleRet, kSizeStyleRet));
    // Non-borderless modes, other HWNDs, non-GWL_STYLE, non-WS_SYSMENU, or unrelated callers pass through.
    EXPECT(!bw::ShouldSuppressSetWindowLongStyle(
        true, bw::DisplayMode::Windowed, mainHwnd, mainHwnd, GWL_STYLE, styleWithSysMenu,
        kActivateStyleRet, kActivateStyleRet, kSizeStyleRet));
    EXPECT(!bw::ShouldSuppressSetWindowLongStyle(
        true, bw::DisplayMode::Windowed, mainHwnd, mainHwnd, GWL_STYLE, styleWithSysMenu,
        kSizeStyleRet, kActivateStyleRet, kSizeStyleRet));
    EXPECT(!bw::ShouldSuppressSetWindowLongStyle(
        true, bw::DisplayMode::Fullscreen, mainHwnd, mainHwnd, GWL_STYLE, styleWithSysMenu,
        kActivateStyleRet, kActivateStyleRet, kSizeStyleRet));
    EXPECT(!bw::ShouldSuppressSetWindowLongStyle(
        true, bw::DisplayMode::Fullscreen, mainHwnd, mainHwnd, GWL_STYLE, styleWithSysMenu,
        kSizeStyleRet, kActivateStyleRet, kSizeStyleRet));
    EXPECT(!bw::ShouldSuppressSetWindowLongStyle(
        true, bw::DisplayMode::Borderless, mainHwnd, dialogHwnd, GWL_STYLE, styleWithSysMenu,
        kActivateStyleRet, kActivateStyleRet, kSizeStyleRet));
    EXPECT(!bw::ShouldSuppressSetWindowLongStyle(
        true, bw::DisplayMode::Borderless, nullptr, mainHwnd, GWL_STYLE, styleWithSysMenu,
        kSizeStyleRet, kActivateStyleRet, kSizeStyleRet));
    EXPECT(!bw::ShouldSuppressSetWindowLongStyle(
        true, bw::DisplayMode::Borderless, mainHwnd, mainHwnd, GWL_EXSTYLE, styleWithSysMenu,
        kActivateStyleRet, kActivateStyleRet, kSizeStyleRet));
    EXPECT(!bw::ShouldSuppressSetWindowLongStyle(
        true, bw::DisplayMode::Borderless, mainHwnd, mainHwnd, GWL_STYLE, styleNoSysMenu,
        kActivateStyleRet, kActivateStyleRet, kSizeStyleRet));
    EXPECT(!bw::ShouldSuppressSetWindowLongStyle(
        true, bw::DisplayMode::Borderless, mainHwnd, mainHwnd, GWL_STYLE, styleNoSysMenu,
        kSizeStyleRet, kActivateStyleRet, kSizeStyleRet));
    EXPECT(!bw::ShouldSuppressSetWindowLongStyle(
        true, bw::DisplayMode::Borderless, mainHwnd, mainHwnd, GWL_STYLE, styleWithSysMenu,
        kActivateStyleRet + 2, kActivateStyleRet, kSizeStyleRet));
    EXPECT(!bw::ShouldSuppressSetWindowLongStyle(
        true, bw::DisplayMode::Borderless, mainHwnd, mainHwnd, GWL_STYLE, styleWithSysMenu,
        0, 0, 0));

    // 7. Hook plan across all (DisplayMode, KeepFocus) combinations; stock fullscreen + KeepFocus=0 installs nothing.
    {
        bw::Config cfg{};
        cfg.displayMode = bw::DisplayMode::Borderless;
        cfg.keepFocus = true;
        auto p = bw::ComputeWindowFocusHookPlan(cfg);
        EXPECT(p.installAny && p.hookShowWindow && p.hookSetWindowLong);

        // Borderless + KeepFocus=0 must still hook SetWindowLongA to prevent WS_SYSMENU chrome corruption.
        cfg.keepFocus = false;
        p = bw::ComputeWindowFocusHookPlan(cfg);
        EXPECT(p.installAny && !p.hookShowWindow && p.hookSetWindowLong);

        cfg.displayMode = bw::DisplayMode::Windowed;
        cfg.keepFocus = true;
        p = bw::ComputeWindowFocusHookPlan(cfg);
        EXPECT(p.installAny && p.hookShowWindow && !p.hookSetWindowLong);

        cfg.keepFocus = false;
        p = bw::ComputeWindowFocusHookPlan(cfg);
        EXPECT(p.installAny && !p.hookShowWindow && !p.hookSetWindowLong);

        cfg.displayMode = bw::DisplayMode::Fullscreen;
        cfg.keepFocus = true;
        p = bw::ComputeWindowFocusHookPlan(cfg);
        EXPECT(p.installAny && p.hookShowWindow && !p.hookSetWindowLong);

        cfg.keepFocus = false;
        p = bw::ComputeWindowFocusHookPlan(cfg);
        EXPECT(!p.installAny && !p.hookShowWindow && !p.hookSetWindowLong);
        EXPECT(!bw::InstallWindowFocusPatch(cfg));
    }

    // 8. ResolutionWidth/ResolutionHeight parsing, UTF-8 BOM handling, and target resolution resolution.
    {
        const std::string bomIni =
            "\xEF\xBB\xBF[Display]\n"
            "DisplayMode=windowed\n"
            "ResolutionWidth=1920\n"
            "ResolutionHeight=1080\n";
        const bw::Config parsed = bw::ParseConfigText(bomIni);
        EXPECT(parsed.displayMode == bw::DisplayMode::Windowed);
        EXPECT(parsed.resolutionWidth == 1920);
        EXPECT(parsed.resolutionHeight == 1080);

        // Partial/invalid dimensions normalize cleanly to 0x0 (auto desktop).
        const bw::Config partial = bw::ParseConfigText(
            "[Display]\nResolutionWidth=1920\nResolutionHeight=0\n");
        EXPECT(partial.resolutionWidth == 0);
        EXPECT(partial.resolutionHeight == 0);

        const bw::Config tiny = bw::ParseConfigText(
            "[Display]\nResolutionWidth=320\nResolutionHeight=240\n");
        EXPECT(tiny.resolutionWidth == 0);
        EXPECT(tiny.resolutionHeight == 0);

        int32_t outW = 0;
        int32_t outH = 0;
        EXPECT(bw::ResolveTargetDisplayResolution(2560, 1440, primary1920, outW, outH));
        EXPECT(outW == 2560 && outH == 1440);

        EXPECT(bw::ResolveTargetDisplayResolution(0, 0, primary1920, outW, outH));
        EXPECT(outW == 1920 && outH == 1080);

        // Borderless and Fullscreen auto resolution use full monitor bounds (not shrunk to workArea).
        EXPECT(bw::ResolveTargetDisplayResolution(bw::DisplayMode::Borderless, 0, 0, primary1920, outW, outH));
        EXPECT(outW == 1920 && outH == 1080);
        EXPECT(bw::ResolveTargetDisplayResolution(bw::DisplayMode::Fullscreen, 0, 0, primary1920, outW, outH));
        EXPECT(outW == 1920 && outH == 1080);

        const bw::MonitorMetrics emptyMetrics{};
        EXPECT(!bw::ResolveTargetDisplayResolution(0, 0, emptyMetrics, outW, outH));
        EXPECT(!bw::ResolveTargetDisplayResolution(bw::DisplayMode::Windowed, 0, 0, emptyMetrics, outW, outH));

        // 9. Windowed workArea clamping math (deterministic frame dimensions + live AdjustWindowRectEx round-trip).
        constexpr int32_t kTestFrameW = 16;
        constexpr int32_t kTestFrameH = 39;

        // 9a. Auto Windowed fits inside workArea minus WS_OVERLAPPEDWINDOW non-client frame.
        EXPECT(bw::ResolveTargetDisplayResolutionWithFrame(
            bw::DisplayMode::Windowed, 0, 0, primary1920, kTestFrameW, kTestFrameH, outW, outH));
        EXPECT(outW == (1920 - kTestFrameW));
        EXPECT(outH == (1040 - kTestFrameH));

        // 9b. Left-docked vertical taskbar workArea and non-zero monitor origin.
        const bw::MonitorMetrics leftTaskbar{
            bw::WindowRect{0, 0, 1920, 1080},
            bw::WindowRect{60, 0, 1920, 1080}
        };
        EXPECT(bw::ResolveTargetDisplayResolutionWithFrame(
            bw::DisplayMode::Windowed, 0, 0, leftTaskbar, kTestFrameW, kTestFrameH, outW, outH));
        EXPECT(outW == (1860 - kTestFrameW));
        EXPECT(outH == (1080 - kTestFrameH));

        EXPECT(bw::ResolveTargetDisplayResolutionWithFrame(
            bw::DisplayMode::Windowed, 0, 0, offsetMonitor, kTestFrameW, kTestFrameH, outW, outH));
        EXPECT(outW == (1920 - kTestFrameW));
        EXPECT(outH == (1040 - kTestFrameH));

        // 9c. Explicit user resolution in Windowed mode is NEVER overwritten (even if larger than workArea).
        EXPECT(bw::ResolveTargetDisplayResolutionWithFrame(
            bw::DisplayMode::Windowed, 1280, 720, primary1920, kTestFrameW, kTestFrameH, outW, outH));
        EXPECT(outW == 1280 && outH == 720);
        EXPECT(bw::ResolveTargetDisplayResolutionWithFrame(
            bw::DisplayMode::Windowed, 1920, 1080, primary1920, kTestFrameW, kTestFrameH, outW, outH));
        EXPECT(outW == 1920 && outH == 1080);

        // 9d. Safe minimum bounds (>= 640x480) enforced on tight workAreas.
        const bw::MonitorMetrics tinyValid640{
            bw::WindowRect{0, 0, 640, 480},
            bw::WindowRect{0, 0, 640, 440}
        };
        EXPECT(bw::ResolveTargetDisplayResolutionWithFrame(
            bw::DisplayMode::Windowed, 0, 0, tinyValid640, kTestFrameW, kTestFrameH, outW, outH));
        EXPECT(outW == 640 && outH == 480);

        const bw::MonitorMetrics tightWork{
            bw::WindowRect{0, 0, 700, 520},
            bw::WindowRect{0, 0, 700, 490}
        };
        EXPECT(bw::ResolveTargetDisplayResolutionWithFrame(
            bw::DisplayMode::Windowed, 0, 0, tightWork, kTestFrameW, kTestFrameH, outW, outH));
        EXPECT(outW == (700 - kTestFrameW));
        EXPECT(outH == 480);

        // 9e. Sub-640x480 bogus monitor + workArea fails cleanly; missing workArea falls back to monitor - frame.
        const bw::MonitorMetrics bogusSmall{
            bw::WindowRect{0, 0, 320, 240},
            bw::WindowRect{0, 0, 320, 200}
        };
        EXPECT(!bw::ResolveTargetDisplayResolutionWithFrame(
            bw::DisplayMode::Windowed, 0, 0, bogusSmall, kTestFrameW, kTestFrameH, outW, outH));

        const bw::MonitorMetrics missingWorkArea{
            bw::WindowRect{0, 0, 1920, 1080},
            bw::WindowRect{0, 0, 0, 0}
        };
        EXPECT(bw::ResolveTargetDisplayResolutionWithFrame(
            bw::DisplayMode::Windowed, 0, 0, missingWorkArea, kTestFrameW, kTestFrameH, outW, outH));
        EXPECT(outW == (1920 - kTestFrameW));
        EXPECT(outH == (1080 - kTestFrameH));

        // 9f. Empty monitor with valid workArea still resolves cleanly in Windowed mode.
        EXPECT(bw::ResolveTargetDisplayResolutionWithFrame(
            bw::DisplayMode::Windowed, 0, 0, emptyMonitor, kTestFrameW, kTestFrameH, outW, outH));
        EXPECT(outW == (1920 - kTestFrameW));
        EXPECT(outH == (1040 - kTestFrameH));

        // 9g. End-to-end round-trip with live AdjustWindowRectEx + ComputeWindowCreateParams:
        //     outer WS_OVERLAPPEDWINDOW fits completely inside workArea (no taskbar clipping)
        //     and client dimensions match the synced DDraw/D3D7 surface resolution 1:1.
        const bw::MonitorMetrics bottomTaskbar1920{
            bw::WindowRect{0, 0, 1920, 1080},
            bw::WindowRect{0, 0, 1920, 1040}
        };
        int32_t liveFrameW = 0;
        int32_t liveFrameH = 0;
        bw::QueryWindowedNonClientFrame(liveFrameW, liveFrameH);
        EXPECT(liveFrameW > 0 && liveFrameH > 0);

        int32_t syncedW = 0;
        int32_t syncedH = 0;
        EXPECT(bw::ResolveTargetDisplayResolution(
            bw::DisplayMode::Windowed, 0, 0, bottomTaskbar1920, syncedW, syncedH));
        EXPECT(syncedW == 1920 - liveFrameW);
        EXPECT(syncedH == 1040 - liveFrameH);
        EXPECT(syncedW >= 640 && syncedH >= 480);

        bw::WindowCreateParams winIn{};
        winIn.exStyle = WS_EX_APPWINDOW;
        winIn.style = WS_OVERLAPPEDWINDOW;
        winIn.x = 0;
        winIn.y = 0;
        winIn.width = 800;
        winIn.height = 600;
        const bw::WindowCreateParams winOut = bw::ComputeWindowCreateParams(
            bw::DisplayMode::Windowed, winIn, bottomTaskbar1920, syncedW, syncedH, false);
        EXPECT(winOut.x == bottomTaskbar1920.workArea.left);
        EXPECT(winOut.y == bottomTaskbar1920.workArea.top);
        EXPECT(winOut.x + winOut.width <= bottomTaskbar1920.workArea.right);
        EXPECT(winOut.y + winOut.height <= bottomTaskbar1920.workArea.bottom);
        EXPECT(winOut.width == syncedW + liveFrameW);
        EXPECT(winOut.height == syncedH + liveFrameH);

        // ComputeWindowCreateParams must NOT silently shrink an explicit registry/DDraw surface size.
        const bw::WindowCreateParams explicitOut = bw::ComputeWindowCreateParams(
            bw::DisplayMode::Windowed, winIn, bottomTaskbar1920, 1920, 1080, false);
        EXPECT(explicitOut.width == 1920 + liveFrameW);
        EXPECT(explicitOut.height == 1080 + liveFrameH);
        EXPECT(explicitOut.x == bottomTaskbar1920.workArea.left);
        EXPECT(explicitOut.y == bottomTaskbar1920.workArea.top);

        EXPECT(bw::HasLegacyOptionsDialogFlag(L"soa.exe -o"));
        EXPECT(bw::HasLegacyOptionsDialogFlag(L"\"C:\\Games\\SoA\\soa.exe\" /O"));
        EXPECT(bw::HasLegacyOptionsDialogFlag(L"soa.exe   -o   -extra"));
        EXPECT(!bw::HasLegacyOptionsDialogFlag(L"\"C:\\Games -o\\soa.exe\""));
        EXPECT(!bw::HasLegacyOptionsDialogFlag(L"soa.exe -other"));
        EXPECT(!bw::HasLegacyOptionsDialogFlag(L"soa.exe"));
        EXPECT(!bw::HasLegacyOptionsDialogFlag(nullptr));
    }
}

void TestDdrawFrameLogic() {
    // 1. HRESULT classification: only transient refusals are excused.
    EXPECT(bw::IsTransientRefusedFrameError(bw::kDdErrWasStillDrawing));
    EXPECT(bw::IsTransientRefusedFrameError(bw::kDdErrNoDriverSupport));
    EXPECT(!bw::IsTransientRefusedFrameError(0)); // S_OK
    EXPECT(!bw::IsTransientRefusedFrameError(1)); // S_FALSE
    EXPECT(!bw::IsTransientRefusedFrameError(bw::kDdErrSurfaceLost));
    EXPECT(!bw::IsTransientRefusedFrameError(bw::kDdErrSurfaceBusy));
    EXPECT(!bw::IsTransientRefusedFrameError(static_cast<int32_t>(E_FAIL)));
    EXPECT(!bw::IsTransientRefusedFrameError(static_cast<int32_t>(0x88760000u)));

    // 2. Default cap sanity check.
    bw::RefusedFrameTracker defaultTracker{};
    EXPECT(defaultTracker.MaxConsecutive() == bw::kDefaultMaxConsecutiveRefusedFrames);
    EXPECT(defaultTracker.MaxConsecutive() == 600u);

    // 3. Suppression up to cap, preserving DDERR_SURFACELOST, and resetting on S_OK.
    bw::RefusedFrameTracker tracker(3);

    // S_OK passes through untouched.
    {
        const auto d = tracker.Evaluate(0);
        EXPECT(d.resultHr == 0);
        EXPECT(!d.suppressed);
        EXPECT(!d.logFirstSuppressed);
        EXPECT(!d.logCapExceeded);
        EXPECT(d.consecutiveCount == 0);
    }

    // DDERR_SURFACELOST passes through untouched for native recovery.
    {
        const auto d = tracker.Evaluate(bw::kDdErrSurfaceLost);
        EXPECT(d.resultHr == bw::kDdErrSurfaceLost);
        EXPECT(!d.suppressed);
        EXPECT(!d.logFirstSuppressed);
        EXPECT(!d.logCapExceeded);
        EXPECT(d.consecutiveCount == 0);
    }

    // First transient error: suppressed to S_OK, flags logFirstSuppressed.
    {
        const auto d = tracker.Evaluate(bw::kDdErrWasStillDrawing);
        EXPECT(d.resultHr == 0);
        EXPECT(d.suppressed);
        EXPECT(d.logFirstSuppressed);
        EXPECT(!d.logCapExceeded);
        EXPECT(d.consecutiveCount == 1);
    }

    // DDERR_SURFACELOST mid-streak: passes through untouched, neither increments nor resets counter.
    {
        const auto d = tracker.Evaluate(bw::kDdErrSurfaceLost);
        EXPECT(d.resultHr == bw::kDdErrSurfaceLost);
        EXPECT(!d.suppressed);
        EXPECT(!d.logFirstSuppressed);
        EXPECT(!d.logCapExceeded);
        EXPECT(d.consecutiveCount == 1);
        EXPECT(tracker.ConsecutiveCount() == 1);
    }

    // Second & third transient errors (mixed): suppressed without re-logging first.
    {
        const auto d2 = tracker.Evaluate(bw::kDdErrNoDriverSupport);
        EXPECT(d2.resultHr == 0);
        EXPECT(d2.suppressed);
        EXPECT(!d2.logFirstSuppressed);
        EXPECT(!d2.logCapExceeded);
        EXPECT(d2.consecutiveCount == 2);

        const auto d3 = tracker.Evaluate(bw::kDdErrWasStillDrawing);
        EXPECT(d3.resultHr == 0);
        EXPECT(d3.suppressed);
        EXPECT(!d3.logFirstSuppressed);
        EXPECT(!d3.logCapExceeded);
        EXPECT(d3.consecutiveCount == 3);
        EXPECT(tracker.TotalSuppressed() == 3);
    }

    // Fourth consecutive transient error: cap exceeded, propagates original HRESULT and logs once.
    {
        const auto d4 = tracker.Evaluate(bw::kDdErrNoDriverSupport);
        EXPECT(d4.resultHr == bw::kDdErrNoDriverSupport);
        EXPECT(!d4.suppressed);
        EXPECT(!d4.logFirstSuppressed);
        EXPECT(d4.logCapExceeded);
        EXPECT(d4.consecutiveCount == 4);

        const auto d5 = tracker.Evaluate(bw::kDdErrWasStillDrawing);
        EXPECT(d5.resultHr == bw::kDdErrWasStillDrawing);
        EXPECT(!d5.suppressed);
        EXPECT(!d5.logFirstSuppressed);
        EXPECT(!d5.logCapExceeded);
        EXPECT(d5.consecutiveCount == 5);
        EXPECT(tracker.TotalSuppressed() == 3);
    }

    // Successful RenderFrame result resets consecutive counter and allows suppression again.
    {
        const auto ok = tracker.Evaluate(0);
        EXPECT(ok.resultHr == 0);
        EXPECT(!ok.suppressed);
        EXPECT(ok.consecutiveCount == 0);
        EXPECT(tracker.ConsecutiveCount() == 0);

        const auto next = tracker.Evaluate(bw::kDdErrNoDriverSupport);
        EXPECT(next.resultHr == 0);
        EXPECT(next.suppressed);
        EXPECT(!next.logFirstSuppressed); // already logged once
        EXPECT(!next.logCapExceeded);
        EXPECT(next.consecutiveCount == 1);
        EXPECT(tracker.TotalSuppressed() == 4);
    }

    // Reset() clears all state including first-suppressed flag.
    tracker.Reset();
    EXPECT(tracker.ConsecutiveCount() == 0);
    EXPECT(tracker.TotalSuppressed() == 0);
    {
        const auto d = tracker.Evaluate(bw::kDdErrWasStillDrawing);
        EXPECT(d.resultHr == 0);
        EXPECT(d.suppressed);
        EXPECT(d.logFirstSuppressed);
    }

    // Zero-cap tracker immediately propagates the first transient error.
    bw::RefusedFrameTracker zeroCap(0);
    {
        const auto d = zeroCap.Evaluate(bw::kDdErrWasStillDrawing);
        EXPECT(d.resultHr == bw::kDdErrWasStillDrawing);
        EXPECT(!d.suppressed);
        EXPECT(d.logCapExceeded);
    }

    // Config toggle: FixRefusedFrames=0 installs nothing.
    bw::Config disabledCfg{};
    disabledCfg.fixRefusedFrames = false;
    EXPECT(!bw::InstallDdrawFramePatch(disabledCfg));
}

void TestSkipIntroLogic() {
    constexpr uintptr_t kExpectedIntroRet = 0x006D1D39u;

    // Exact match: SkipIntro=1, optionId==9, and returnAddress == INTRO_CHECK + 0x09.
    EXPECT(bw::ShouldSkipIntroOption(true, bw::kOptionIdIntro, kExpectedIntroRet, kExpectedIntroRet));

    // Disabled config toggle must never override.
    EXPECT(!bw::ShouldSkipIntroOption(false, bw::kOptionIdIntro, kExpectedIntroRet, kExpectedIntroRet));

    // Wrong option IDs must never override.
    EXPECT(!bw::ShouldSkipIntroOption(true, 0, kExpectedIntroRet, kExpectedIntroRet));
    EXPECT(!bw::ShouldSkipIntroOption(true, 8, kExpectedIntroRet, kExpectedIntroRet));
    EXPECT(!bw::ShouldSkipIntroOption(true, 10, kExpectedIntroRet, kExpectedIntroRet));
    EXPECT(!bw::ShouldSkipIntroOption(true, -1, kExpectedIntroRet, kExpectedIntroRet));

    // Wrong return addresses (other call sites or other Bink cutscenes) must never override.
    EXPECT(!bw::ShouldSkipIntroOption(true, bw::kOptionIdIntro, kExpectedIntroRet + 4, kExpectedIntroRet));
    EXPECT(!bw::ShouldSkipIntroOption(true, bw::kOptionIdIntro, kExpectedIntroRet - 1, kExpectedIntroRet));
    EXPECT(!bw::ShouldSkipIntroOption(true, bw::kOptionIdIntro, 0, kExpectedIntroRet));

    // Unresolved expected return address must never override.
    EXPECT(!bw::ShouldSkipIntroOption(true, bw::kOptionIdIntro, 0, 0));
    EXPECT(!bw::ShouldSkipIntroOption(true, bw::kOptionIdIntro, kExpectedIntroRet, 0));

    // Config toggle: SkipIntro=0 installs nothing.
    bw::Config disabledCfg{};
    disabledCfg.skipIntro = false;
    EXPECT(!bw::InstallSkipIntroPatch(disabledCfg));
}

void TestMissingSoundsLogic() {
    // 1. .wav path suffix matching (case-insensitive, non-.wav rejected).
    EXPECT(bw::IsWavPath("explosion_house_1.wav"));
    EXPECT(bw::IsWavPath("EXPLOSION_HOUSE_1.WAV"));
    EXPECT(bw::IsWavPath("sounds/InGame/explosionen/test.WaV"));
    EXPECT(bw::IsWavPath("sounds\\InGame\\SchussTreffer_K\xF6rper_1.wav"));
    EXPECT(!bw::IsWavPath(""));
    EXPECT(!bw::IsWavPath("wav"));
    EXPECT(!bw::IsWavPath("sounds/music.ogg"));
    EXPECT(!bw::IsWavPath("movies/SSE.bik"));
    EXPECT(!bw::IsWavPath("sounds/test.wav.bak"));
    EXPECT(!bw::IsWavPath("sounds/test.wav/"));
    EXPECT(!bw::IsWavPath("data/Buildings.olb"));

    // 2. Explosion house alias resolution for all 1..5 preserving directory prefix & case-insensitivity.
    for (int i = 1; i <= 5; ++i) {
        const std::string idx = std::to_string(i);

        const auto bare = bw::ResolveExplosionSoundAlias("explosion_house_" + idx + ".wav");
        EXPECT(bare.has_value() && *bare == "ex_stadthaus_gross_" + idx + ".wav");

        const auto slash = bw::ResolveExplosionSoundAlias(
            "sounds/InGame/explosionen/explosion_house_" + idx + ".wav");
        EXPECT(slash.has_value() && *slash == "sounds/InGame/explosionen/ex_stadthaus_gross_" + idx + ".wav");

        const auto backslash = bw::ResolveExplosionSoundAlias(
            "Sounds\\InGame\\Explosionen\\EXPLOSION_HOUSE_" + idx + ".WAV");
        EXPECT(backslash.has_value() &&
               *backslash == "Sounds\\InGame\\Explosionen\\ex_stadthaus_gross_" + idx + ".wav");
    }

    // Non-matching explosion names and out-of-range indices must return nullopt.
    EXPECT(!bw::ResolveExplosionSoundAlias("").has_value());
    EXPECT(!bw::ResolveExplosionSoundAlias("explosion_house_0.wav").has_value());
    EXPECT(!bw::ResolveExplosionSoundAlias("explosion_house_6.wav").has_value());
    EXPECT(!bw::ResolveExplosionSoundAlias("explosion_house_10.wav").has_value());
    EXPECT(!bw::ResolveExplosionSoundAlias("my_explosion_house_1.wav").has_value());
    EXPECT(!bw::ResolveExplosionSoundAlias("explosion_house_1.ogg").has_value());
    EXPECT(!bw::ResolveExplosionSoundAlias("sounds/ex_stadthaus_gross_1.wav").has_value());
    EXPECT(!bw::ResolveExplosionSoundAlias("sounds/explosion_house_1.wav/").has_value());

    // 3. CP1252 <-> CP437 German umlaut/eszett round-trip conversion.
    const std::string allCp1252 = "\xE4\xF6\xFC\xC4\xD6\xDC\xDF";
    const std::string allCp437 = "\x84\x94\x81\x8E\x99\x9A\xE1";

    const auto toCp437 = bw::BuildAlternateGermanEncoding(allCp1252);
    EXPECT(toCp437.has_value() && *toCp437 == allCp437);

    const auto backToCp1252 = bw::BuildAlternateGermanEncoding(*toCp437);
    EXPECT(backToCp1252.has_value() && *backToCp1252 == allCp1252);

    // Individual pair checks.
    for (size_t i = 0; i < allCp1252.size(); ++i) {
        const std::string one1252(1, allCp1252[i]);
        const std::string one437(1, allCp437[i]);
        const auto fwd = bw::BuildAlternateGermanEncoding(one1252);
        const auto rev = bw::BuildAlternateGermanEncoding(one437);
        EXPECT(fwd.has_value() && *fwd == one437);
        EXPECT(rev.has_value() && *rev == one1252);
    }

    // Retail body-hit sounds (SchussTreffer_Körper_1..5.wav) CP1252 <-> CP437.
    for (int i = 1; i <= 5; ++i) {
        const std::string idx = std::to_string(i);
        const std::string cp1252Path = "sounds/InGame/SchussTreffer_K\xF6rper_" + idx + ".wav";
        const std::string cp437Path = "sounds/InGame/SchussTreffer_K\x94rper_" + idx + ".wav";
        const auto to437 = bw::BuildAlternateGermanEncoding(cp1252Path);
        EXPECT(to437.has_value() && *to437 == cp437Path);
        const auto to1252 = bw::BuildAlternateGermanEncoding(cp437Path);
        EXPECT(to1252.has_value() && *to1252 == cp1252Path);
    }

    // Pure ASCII and non-German high bytes without German chars return nullopt.
    EXPECT(!bw::BuildAlternateGermanEncoding("").has_value());
    EXPECT(!bw::BuildAlternateGermanEncoding("sounds/InGame/rifle_shot.wav").has_value());
    EXPECT(!bw::BuildAlternateGermanEncoding("sounds/\xC0\xFF.wav").has_value());

    // Non-German bytes alongside a German byte are preserved verbatim.
    const auto mixed = bw::BuildAlternateGermanEncoding("a\xC0\xF6\xFF.wav");
    EXPECT(mixed.has_value() && *mixed == std::string("a\xC0\x94\xFF.wav"));

    // 4. Miss fallback orchestration: preserves self/allowFallback, enforces .wav filter & reentrancy guard.
    struct MockLookupCtx {
        void* expectedSelf = nullptr;
        uint32_t expectedAllowFallback = 0;
        std::string matchPath;
        void* matchResult = nullptr;
        bool triggerRecursion = false;
        int calls = 0;
        int nestedResultNonNull = 0;
        std::vector<std::string> attempted;
        bool selfMatched = true;
        bool allowFallbackMatched = true;
    };

    auto mockLookup = [](void* self, const char* filename, uint32_t allowFallback, void* rawCtx) -> void* {
        auto* ctx = static_cast<MockLookupCtx*>(rawCtx);
        ++ctx->calls;
        if (self != ctx->expectedSelf) ctx->selfMatched = false;
        if (allowFallback != ctx->expectedAllowFallback) ctx->allowFallbackMatched = false;
        ctx->attempted.emplace_back(filename ? filename : "");

        if (ctx->triggerRecursion) {
            ctx->triggerRecursion = false;
            const auto nested = bw::TryMissingSoundFallback(
                self,
                "sounds/InGame/explosionen/explosion_house_2.wav",
                allowFallback,
                +[](void*, const char*, uint32_t, void*) -> void* {
                    return reinterpret_cast<void*>(0xBEEF);
                },
                nullptr
            );
            if (nested.resource != nullptr) {
                ++ctx->nestedResultNonNull;
            }
        }

        if (filename && ctx->matchPath == filename) {
            return ctx->matchResult;
        }
        return nullptr;
    };

    void* const fakeSelf = reinterpret_cast<void*>(0x12345678);
    void* const fakeRes = reinterpret_cast<void*>(0x00ABCDEF);

    // 4a. Alias miss -> remapped hit preserves self & allowFallback and blocks nested recursion.
    {
        MockLookupCtx ctx{};
        ctx.expectedSelf = fakeSelf;
        ctx.expectedAllowFallback = 1u;
        ctx.matchPath = "sounds/InGame/explosionen/ex_stadthaus_gross_3.wav";
        ctx.matchResult = fakeRes;
        ctx.triggerRecursion = true;

        const auto res = bw::TryMissingSoundFallback(
            fakeSelf,
            "sounds/InGame/explosionen/explosion_house_3.wav",
            1u,
            mockLookup,
            &ctx
        );
        EXPECT(res.resource == fakeRes);
        EXPECT(res.kind == bw::MissingSoundRemapKind::ExplosionAlias);
        EXPECT(res.resolvedPath == ctx.matchPath);
        EXPECT(ctx.calls == 1);
        EXPECT(ctx.selfMatched && ctx.allowFallbackMatched);
        EXPECT(ctx.nestedResultNonNull == 0);
    }

    // 4b. CP1252 -> CP437 umlaut miss -> remapped hit preserves self & allowFallback.
    {
        MockLookupCtx ctx{};
        ctx.expectedSelf = fakeSelf;
        ctx.expectedAllowFallback = 0u;
        ctx.matchPath = "sounds/InGame/SchussTreffer_K\x94rper_1.wav";
        ctx.matchResult = fakeRes;

        const auto res = bw::TryMissingSoundFallback(
            fakeSelf,
            "sounds/InGame/SchussTreffer_K\xF6rper_1.wav",
            0u,
            mockLookup,
            &ctx
        );
        EXPECT(res.resource == fakeRes);
        EXPECT(res.kind == bw::MissingSoundRemapKind::GermanEncoding);
        EXPECT(res.resolvedPath == ctx.matchPath);
        EXPECT(ctx.calls == 1);
        EXPECT(ctx.selfMatched && ctx.allowFallbackMatched);
    }

    // 4c. Non-.wav passthrough (even with umlauts or explosion_house prefix) makes zero retries.
    {
        MockLookupCtx ctx{};
        ctx.expectedSelf = fakeSelf;
        ctx.expectedAllowFallback = 0u;

        const auto nonWav1 = bw::TryMissingSoundFallback(
            fakeSelf, "data/SchussTreffer_K\xF6rper_1.olb", 0u, mockLookup, &ctx);
        const auto nonWav2 = bw::TryMissingSoundFallback(
            fakeSelf, "sounds/explosion_house_1.ogg", 0u, mockLookup, &ctx);
        const auto nullPath = bw::TryMissingSoundFallback(
            fakeSelf, nullptr, 0u, mockLookup, &ctx);
        EXPECT(nonWav1.resource == nullptr && nonWav1.kind == bw::MissingSoundRemapKind::None);
        EXPECT(nonWav2.resource == nullptr && nonWav2.kind == bw::MissingSoundRemapKind::None);
        EXPECT(nullPath.resource == nullptr && nullPath.kind == bw::MissingSoundRemapKind::None);
        EXPECT(ctx.calls == 0);
    }

    // 4d. Miss on all candidates returns nullptr cleanly.
    {
        MockLookupCtx ctx{};
        ctx.expectedSelf = fakeSelf;
        ctx.expectedAllowFallback = 0u;

        const auto miss = bw::TryMissingSoundFallback(
            fakeSelf, "sounds/InGame/explosionen/explosion_house_5.wav", 0u, mockLookup, &ctx);
        EXPECT(miss.resource == nullptr && miss.kind == bw::MissingSoundRemapKind::None);
        EXPECT(ctx.calls == 1);
    }

    // 5. Config toggle: FixMissingSounds=0 installs nothing.
    bw::Config disabledCfg{};
    disabledCfg.fixMissingSounds = false;
    EXPECT(!bw::InstallMissingSoundsPatch(disabledCfg));
}

void TestCameraLogic() {
    constexpr float kMinZ = 1.5f;
    constexpr float kMaxZ = 150.0f;
    const bw::Vec3 downDir{0.3f, 0.6f, -0.8f};

    // 1. Boundary pre-check (ShouldSkipZoomRayAtBoundary).
    {
        // At or below minZ pushing further down (distance > 0 with dir.z < 0) -> skip.
        EXPECT(bw::ShouldSkipZoomRayAtBoundary({10.0f, 20.0f, 1.5f}, downDir, 8.0f, kMinZ, kMaxZ));
        EXPECT(bw::ShouldSkipZoomRayAtBoundary({10.0f, 20.0f, 1.0f}, downDir, 8.0f, kMinZ, kMaxZ));
        // At minZ zooming back out (distance < 0 with dir.z < 0 -> +z) -> allow.
        EXPECT(!bw::ShouldSkipZoomRayAtBoundary({10.0f, 20.0f, 1.5f}, downDir, -8.0f, kMinZ, kMaxZ));

        // At or above maxZ pushing further up (distance < 0 with dir.z < 0 -> +z) -> skip.
        EXPECT(bw::ShouldSkipZoomRayAtBoundary({10.0f, 20.0f, 150.0f}, downDir, -8.0f, kMinZ, kMaxZ));
        EXPECT(bw::ShouldSkipZoomRayAtBoundary({10.0f, 20.0f, 160.0f}, downDir, -8.0f, kMinZ, kMaxZ));
        // At maxZ zooming back in (distance > 0 with dir.z < 0 -> -z) -> allow.
        EXPECT(!bw::ShouldSkipZoomRayAtBoundary({10.0f, 20.0f, 150.0f}, downDir, 8.0f, kMinZ, kMaxZ));

        // Strictly inside (minZ, maxZ) -> allow both directions.
        EXPECT(!bw::ShouldSkipZoomRayAtBoundary({10.0f, 20.0f, 20.0f}, downDir, 8.0f, kMinZ, kMaxZ));
        EXPECT(!bw::ShouldSkipZoomRayAtBoundary({10.0f, 20.0f, 20.0f}, downDir, -8.0f, kMinZ, kMaxZ));

        // Zero distance, zero dir.z, inverted bounds, or NaN -> never skip.
        EXPECT(!bw::ShouldSkipZoomRayAtBoundary({10.0f, 20.0f, 1.5f}, downDir, 0.0f, kMinZ, kMaxZ));
        EXPECT(!bw::ShouldSkipZoomRayAtBoundary({10.0f, 20.0f, 1.5f}, {1.0f, 0.0f, 0.0f}, 8.0f, kMinZ, kMaxZ));
        EXPECT(!bw::ShouldSkipZoomRayAtBoundary({10.0f, 20.0f, 1.5f}, downDir, 8.0f, kMaxZ, kMinZ));
        EXPECT(!bw::ShouldSkipZoomRayAtBoundary(
            {10.0f, 20.0f, std::numeric_limits<float>::quiet_NaN()}, downDir, 8.0f, kMinZ, kMaxZ));
    }

    // 2. Ray-pullback math (CorrectZoomRayPosition).
    {
        // Inside bounds: untouched and returns false.
        bw::Vec3 inside{10.0f, 20.0f, 25.0f};
        EXPECT(!bw::CorrectZoomRayPosition(inside, {10.0f, 20.0f, 30.0f}, downDir, kMinZ, kMaxZ));
        EXPECT(std::fabs(inside.x - 10.0f) < 1e-5f);
        EXPECT(std::fabs(inside.y - 20.0f) < 1e-5f);
        EXPECT(std::fabs(inside.z - 25.0f) < 1e-5f);

        // Overshoot below minZ along non-unit view ray dir = (3, 4, -5).
        const bw::Vec3 before{100.0f, 200.0f, 3.5f};
        const bw::Vec3 dir{3.0f, 4.0f, -5.0f};
        const float len = std::sqrt(dir.x * dir.x + dir.y * dir.y + dir.z * dir.z);
        const float wheelDist = 8.0f;
        bw::Vec3 pos{
            before.x + (dir.x / len) * wheelDist,
            before.y + (dir.y / len) * wheelDist,
            before.z + (dir.z / len) * wheelDist
        };
        EXPECT(pos.z < kMinZ);
        EXPECT(bw::CorrectZoomRayPosition(pos, before, dir, kMinZ, kMaxZ));
        // Expected exact ray intersection at z = kMinZ: t = (kMinZ - before.z) / dir.z.
        const float tMin = (kMinZ - before.z) / dir.z;
        EXPECT(std::fabs(pos.x - (before.x + tMin * dir.x)) < 1e-4f);
        EXPECT(std::fabs(pos.y - (before.y + tMin * dir.y)) < 1e-4f);
        EXPECT(std::fabs(pos.z - kMinZ) < 1e-5f);

        // Overshoot above maxZ along diagonal view ray.
        const bw::Vec3 beforeHigh{50.0f, -20.0f, 148.0f};
        bw::Vec3 posHigh{
            beforeHigh.x + (dir.x / len) * (-8.0f),
            beforeHigh.y + (dir.y / len) * (-8.0f),
            beforeHigh.z + (dir.z / len) * (-8.0f)
        };
        EXPECT(posHigh.z > kMaxZ);
        EXPECT(bw::CorrectZoomRayPosition(posHigh, beforeHigh, dir, kMinZ, kMaxZ));
        const float tMax = (kMaxZ - beforeHigh.z) / dir.z;
        EXPECT(std::fabs(posHigh.x - (beforeHigh.x + tMax * dir.x)) < 1e-4f);
        EXPECT(std::fabs(posHigh.y - (beforeHigh.y + tMax * dir.y)) < 1e-4f);
        EXPECT(std::fabs(posHigh.z - kMaxZ) < 1e-5f);

        // Small |dir.z| guard (|dir.z| <= 1e-5f): restores (before.x, before.y) with zero NaN/Inf.
        const bw::Vec3 flatBefore{12.0f, 34.0f, 1.5f};
        for (float tinyDz : {0.0f, 1e-6f, -1e-6f, 1e-5f, -1e-5f}) {
            bw::Vec3 flatPos{99.0f, -88.0f, 0.5f};
            const bw::Vec3 flatDir{1.0f, 0.5f, tinyDz};
            EXPECT(bw::CorrectZoomRayPosition(flatPos, flatBefore, flatDir, kMinZ, kMaxZ));
            EXPECT(std::isfinite(flatPos.x) && std::isfinite(flatPos.y) && std::isfinite(flatPos.z));
            EXPECT(std::fabs(flatPos.x - flatBefore.x) < 1e-6f);
            EXPECT(std::fabs(flatPos.y - flatBefore.y) < 1e-6f);
            EXPECT(std::fabs(flatPos.z - kMinZ) < 1e-6f);
        }

        // Non-finite or inverted bounds do not corrupt pos.
        bw::Vec3 safePos{1.0f, 2.0f, 0.5f};
        EXPECT(!bw::CorrectZoomRayPosition(safePos, flatBefore, dir, kMaxZ, kMinZ));
        EXPECT(std::fabs(safePos.x - 1.0f) < 1e-6f && std::fabs(safePos.z - 0.5f) < 1e-6f);
    }

    // 3. Shift fast-pan/zoom guard predicate (ShouldBoostCamera).
    {
        bw::CameraBoostContext ok{};
        ok.fastMultiplier = 5.0f;
        ok.shiftHeld = true;
        ok.isActiveMissionCamera = true;
        ok.cameraMode = 0;
        ok.cameraInputBlocked = false;
        ok.missionInputAllowed = true;
        ok.modalUiOpen = false;
        EXPECT(bw::ShouldBoostCamera(ok));

        auto copy = ok; copy.fastMultiplier = 1.0f; EXPECT(!bw::ShouldBoostCamera(copy));
        copy = ok; copy.fastMultiplier = 0.5f; EXPECT(!bw::ShouldBoostCamera(copy));
        copy = ok; copy.fastMultiplier = std::numeric_limits<float>::quiet_NaN(); EXPECT(!bw::ShouldBoostCamera(copy));
        copy = ok; copy.shiftHeld = false; EXPECT(!bw::ShouldBoostCamera(copy));
        copy = ok; copy.isActiveMissionCamera = false; EXPECT(!bw::ShouldBoostCamera(copy));
        copy = ok; copy.cameraMode = 1; EXPECT(!bw::ShouldBoostCamera(copy));
        copy = ok; copy.cameraInputBlocked = true; EXPECT(!bw::ShouldBoostCamera(copy));
        copy = ok; copy.missionInputAllowed = false; EXPECT(!bw::ShouldBoostCamera(copy));
        copy = ok; copy.modalUiOpen = true; EXPECT(!bw::ShouldBoostCamera(copy));
        copy = ok; copy.anyEditFocused = true; EXPECT(!bw::ShouldBoostCamera(copy));
        // Null-safety guard before calling stock MissionInputAllowed(mission):
        // both *(mission + 0x260) and *(mission + 0x268) must be non-null.
        alignas(16) uint8_t fakeMission[0x280]{};
        void* const dummyObjA = reinterpret_cast<void*>(0x10010000);
        void* const dummyObjB = reinterpret_cast<void*>(0x10020000);
        EXPECT(!bw::HasValidMissionInputObjects(nullptr));
        EXPECT(!bw::HasValidMissionInputObjects(fakeMission));

        std::memcpy(fakeMission + bw::kMissionChatInputOffset, &dummyObjA, sizeof(dummyObjA));
        EXPECT(!bw::HasValidMissionInputObjects(fakeMission));

        std::memset(fakeMission, 0, sizeof(fakeMission));
        std::memcpy(fakeMission + bw::kMissionBlockingInputOffset, &dummyObjB, sizeof(dummyObjB));
        EXPECT(!bw::HasValidMissionInputObjects(fakeMission));

        std::memcpy(fakeMission + bw::kMissionChatInputOffset, &dummyObjA, sizeof(dummyObjA));
        EXPECT(bw::HasValidMissionInputObjects(fakeMission));
    }

    // 4. Shift dt scaling & uint32_t overflow clamping + wheel distance scaling.
    {
        EXPECT(bw::ScaleCameraDeltaMs(0u, 5.0f) == 0u);
        EXPECT(bw::ScaleCameraDeltaMs(16u, 5.0f) == 80u);
        EXPECT(bw::ScaleCameraDeltaMs(33u, 2.5f) == 83u);
        EXPECT(bw::ScaleCameraDeltaMs(1u, 1.2f) == 1u);
        EXPECT(bw::ScaleCameraDeltaMs(1u, 1.6f) == 2u);
        EXPECT(bw::ScaleCameraDeltaMs(16u, 1.0f) == 16u);
        EXPECT(bw::ScaleCameraDeltaMs(16u, 0.5f) == 16u);
        EXPECT(bw::ScaleCameraDeltaMs(16u, std::numeric_limits<float>::quiet_NaN()) == 16u);
        EXPECT(bw::ScaleCameraDeltaMs(16u, std::numeric_limits<float>::infinity()) == 16u);

        // Overflow clamp to UINT32_MAX (never wraps around).
        constexpr uint32_t kMaxU32 = std::numeric_limits<uint32_t>::max();
        EXPECT(bw::ScaleCameraDeltaMs(0x40000000u, 5.0f) == kMaxU32);
        EXPECT(bw::ScaleCameraDeltaMs(kMaxU32, 5.0f) == kMaxU32);
        EXPECT(bw::ScaleCameraDeltaMs(kMaxU32, 1.01f) == kMaxU32);

        // Mouse-wheel distance scaling.
        EXPECT(std::fabs(bw::ScaleCameraWheelDistance(8.0f, 5.0f) - 40.0f) < 1e-5f);
        EXPECT(std::fabs(bw::ScaleCameraWheelDistance(-8.0f, 5.0f) - (-40.0f)) < 1e-5f);
        EXPECT(std::fabs(bw::ScaleCameraWheelDistance(8.0f, 1.0f) - 8.0f) < 1e-5f);
        EXPECT(std::fabs(bw::ScaleCameraWheelDistance(8.0f, 0.5f) - 8.0f) < 1e-5f);
        EXPECT(bw::ScaleCameraWheelDistance(std::numeric_limits<float>::max(), 5.0f) ==
               std::numeric_limits<float>::max());
        EXPECT(bw::ScaleCameraWheelDistance(-std::numeric_limits<float>::max(), 5.0f) ==
               -std::numeric_limits<float>::max());
    }

    // 5. Shared mission lifecycle tracker state transitions.
    {
        static int s_cbCount = 0;
        static void* s_lastPrev = nullptr;
        static void* s_lastCurr = nullptr;
        s_cbCount = 0;
        s_lastPrev = nullptr;
        s_lastCurr = nullptr;

        auto cb = +[](void* prev, void* curr) {
            ++s_cbCount;
            s_lastPrev = prev;
            s_lastCurr = curr;
        };

        bw::ResetTrackedMission();
        EXPECT(bw::GetActiveMission() == nullptr);
        EXPECT(bw::RegisterMissionLifecycleCallback(cb));

        void* const m1 = reinterpret_cast<void*>(0x1000);
        void* const m2 = reinterpret_cast<void*>(0x2000);

        bw::TrackMissionTick(m1);
        EXPECT(bw::GetActiveMission() == m1);
        EXPECT(s_cbCount == 1 && s_lastPrev == nullptr && s_lastCurr == m1);

        // Repeated ticks for the same mission do not re-fire lifecycle callback.
        bw::TrackMissionTick(m1);
        EXPECT(s_cbCount == 1);

        // Switching to a new mission notifies with (m1, m2).
        bw::TrackMissionTick(m2);
        EXPECT(bw::GetActiveMission() == m2);
        EXPECT(s_cbCount == 2 && s_lastPrev == m1 && s_lastCurr == m2);

        // Stale cleanup for m1 does not clear m2.
        bw::TrackMissionEnded(m1);
        EXPECT(bw::GetActiveMission() == m2);
        EXPECT(s_cbCount == 2);

        // Cleanup for m2 clears active mission and fires (m2, nullptr).
        bw::TrackMissionEnded(m2);
        EXPECT(bw::GetActiveMission() == nullptr);
        EXPECT(s_cbCount == 3 && s_lastPrev == m2 && s_lastCurr == nullptr);

        bw::UnregisterMissionLifecycleCallback(cb);
        bw::TrackMissionTick(m1);
        EXPECT(s_cbCount == 3);
        bw::ResetTrackedMission();
        EXPECT(bw::GetActiveMission() == nullptr);
    }

    // 6. Config toggle: disabling all camera features installs nothing.
    bw::Config disabledCfg{};
    disabledCfg.cameraExpandLimits = false;
    disabledCfg.cameraFixZoomDrift = false;
    disabledCfg.cameraFastMultiplier = 1.0f;
    EXPECT(!bw::InstallCameraPatch(disabledCfg));
}

void TestActivePauseLogic() {
    constexpr uintptr_t kSpPauseRet = 0x005EA2AAu;
    constexpr uintptr_t kTimerPartialPauseRet = 0x004C2DADu;
    void* const m1 = reinterpret_cast<void*>(0x11110000);
    void* const m2 = reinterpret_cast<void*>(0x22220000);

    // 1. State machine: SP pause toggle on/off, scoping, MP guard, and full lifecycle resets.
    {
        bw::ActivePauseController ctrl{};
        EXPECT(!ctrl.IsPaused());
        EXPECT(ctrl.PausedMission() == nullptr);
        EXPECT(!ctrl.EvaluateEngaged(m1, false));

        // Feature disabled -> forward to stock without toggling.
        EXPECT(ctrl.HandlePauseCommand(false, bw::kPauseBreakCommandId, kSpPauseRet, kSpPauseRet, false, m1) ==
               bw::PauseCommandDecision::ForwardToStock);
        EXPECT(!ctrl.IsPaused());

        // Wrong command ID -> forward to stock without toggling.
        EXPECT(ctrl.HandlePauseCommand(true, 0x0Cu, kSpPauseRet, kSpPauseRet, false, m1) ==
               bw::PauseCommandDecision::ForwardToStock);
        EXPECT(ctrl.HandlePauseCommand(true, 0x0Eu, kSpPauseRet, kSpPauseRet, false, m1) ==
               bw::PauseCommandDecision::ForwardToStock);
        EXPECT(!ctrl.IsPaused());

        // Wrong return address or unresolved return address -> forward to stock without toggling.
        EXPECT(ctrl.HandlePauseCommand(true, bw::kPauseBreakCommandId, kSpPauseRet + 4, kSpPauseRet, false, m1) ==
               bw::PauseCommandDecision::ForwardToStock);
        EXPECT(ctrl.HandlePauseCommand(true, bw::kPauseBreakCommandId, 0, 0, false, m1) ==
               bw::PauseCommandDecision::ForwardToStock);
        EXPECT(!ctrl.IsPaused());

        // Null mission -> forward to stock safely.
        EXPECT(ctrl.HandlePauseCommand(true, bw::kPauseBreakCommandId, kSpPauseRet, kSpPauseRet, false, nullptr) ==
               bw::PauseCommandDecision::ForwardToStock);
        EXPECT(!ctrl.IsPaused());

        // Valid SP pause command toggles ON cleanly.
        EXPECT(ctrl.HandlePauseCommand(true, bw::kPauseBreakCommandId, kSpPauseRet, kSpPauseRet, false, m1) ==
               bw::PauseCommandDecision::ToggledOn);
        EXPECT(ctrl.IsPaused());
        EXPECT(ctrl.PausedMission() == m1);
        EXPECT(ctrl.EvaluateEngaged(m1, false));

        // Non-pause commands while paused still forward to stock and preserve active pause state.
        EXPECT(ctrl.HandlePauseCommand(true, 0x01u, kSpPauseRet + 0x10, kSpPauseRet, false, m1) ==
               bw::PauseCommandDecision::ForwardToStock);
        EXPECT(ctrl.IsPaused());
        EXPECT(ctrl.EvaluateEngaged(m1, false));

        // Second valid SP pause command toggles OFF cleanly.
        EXPECT(ctrl.HandlePauseCommand(true, bw::kPauseBreakCommandId, kSpPauseRet, kSpPauseRet, false, m1) ==
               bw::PauseCommandDecision::ToggledOff);
        EXPECT(!ctrl.IsPaused());
        EXPECT(ctrl.PausedMission() == nullptr);
        EXPECT(!ctrl.EvaluateEngaged(m1, false));

        // Multiplayer guard: MP pause command never intercepts and clears any lingering pause.
        EXPECT(ctrl.HandlePauseCommand(true, bw::kPauseBreakCommandId, kSpPauseRet, kSpPauseRet, false, m1) ==
               bw::PauseCommandDecision::ToggledOn);
        EXPECT(ctrl.IsPaused());
        EXPECT(ctrl.HandlePauseCommand(true, bw::kPauseBreakCommandId, kSpPauseRet, kSpPauseRet, true, m1) ==
               bw::PauseCommandDecision::ForwardToStock);
        EXPECT(!ctrl.IsPaused());
        EXPECT(!ctrl.EvaluateEngaged(m1, false));

        // MP transition during active pause auto-resets via EvaluateEngaged.
        EXPECT(ctrl.HandlePauseCommand(true, bw::kPauseBreakCommandId, kSpPauseRet, kSpPauseRet, false, m1) ==
               bw::PauseCommandDecision::ToggledOn);
        EXPECT(!ctrl.EvaluateEngaged(m1, true));
        EXPECT(!ctrl.IsPaused());

        // OnMissionStartFinal resets active pause EVEN when mission pointer is unchanged.
        EXPECT(ctrl.HandlePauseCommand(true, bw::kPauseBreakCommandId, kSpPauseRet, kSpPauseRet, false, m1) ==
               bw::PauseCommandDecision::ToggledOn);
        EXPECT(ctrl.OnMissionStartFinal(m1) == true);
        EXPECT(!ctrl.IsPaused());
        EXPECT(ctrl.OnMissionStartFinal(m1) == false);

        // Mission lifecycle change (switch m1 -> m2 or teardown m1 -> nullptr) resets active pause.
        EXPECT(ctrl.HandlePauseCommand(true, bw::kPauseBreakCommandId, kSpPauseRet, kSpPauseRet, false, m1) ==
               bw::PauseCommandDecision::ToggledOn);
        EXPECT(ctrl.OnMissionLifecycleChanged(m1, m2) == true);
        EXPECT(!ctrl.IsPaused());

        EXPECT(ctrl.HandlePauseCommand(true, bw::kPauseBreakCommandId, kSpPauseRet, kSpPauseRet, false, m2) ==
               bw::PauseCommandDecision::ToggledOn);
        EXPECT(ctrl.OnMissionLifecycleChanged(m2, nullptr) == true);
        EXPECT(!ctrl.IsPaused());

        // EvaluateEngaged auto-resets if activeMission changes or becomes null without callback.
        EXPECT(ctrl.HandlePauseCommand(true, bw::kPauseBreakCommandId, kSpPauseRet, kSpPauseRet, false, m1) ==
               bw::PauseCommandDecision::ToggledOn);
        EXPECT(!ctrl.EvaluateEngaged(m2, false));
        EXPECT(!ctrl.IsPaused());

        EXPECT(ctrl.HandlePauseCommand(true, bw::kPauseBreakCommandId, kSpPauseRet, kSpPauseRet, false, m1) ==
               bw::PauseCommandDecision::ToggledOn);
        EXPECT(!ctrl.EvaluateEngaged(nullptr, false));
        EXPECT(!ctrl.IsPaused());
    }

    // 2. Mission::IsPartialPaused caller scoping (CMissionTimerPanel ONLY; hotkeys unblocked).
    {
        EXPECT(bw::ShouldFreezePartialPauseQuery(true, kTimerPartialPauseRet, kTimerPartialPauseRet));
        EXPECT(!bw::ShouldFreezePartialPauseQuery(false, kTimerPartialPauseRet, kTimerPartialPauseRet));
        EXPECT(!bw::ShouldFreezePartialPauseQuery(true, kTimerPartialPauseRet, 0));
        EXPECT(!bw::ShouldFreezePartialPauseQuery(true, 0, 0));
        // Order/command hotkey call sites must NOT be frozen.
        EXPECT(!bw::ShouldFreezePartialPauseQuery(true, 0x005EA1D8u, kTimerPartialPauseRet));
        EXPECT(!bw::ShouldFreezePartialPauseQuery(true, 0x004BFD3Au, kTimerPartialPauseRet));
        EXPECT(!bw::ShouldFreezePartialPauseQuery(true, 0x004D3001u, kTimerPartialPauseRet));
        EXPECT(!bw::ShouldFreezePartialPauseQuery(true, 0x004D4ADEu, kTimerPartialPauseRet));
    }

    // 3. Landscape::Tick dt=0 split helper.
    {
        EXPECT(bw::EffectiveLandscapeDeltaMs(33u, true) == 0u);
        EXPECT(bw::EffectiveLandscapeDeltaMs(0u, true) == 0u);
        EXPECT(bw::EffectiveLandscapeDeltaMs(33u, false) == 33u);
        EXPECT(bw::EffectiveLandscapeDeltaMs(16u, false) == 16u);
    }

    // 4. ScopedKiMissionPartialPause RAII guard on kiMission + 0x11.
    {
        std::array<uint8_t, 0x40> fakeKi{};
        fakeKi[bw::kKiMissionPartialPauseOffset] = 0;

        // Engaged with stock flag == 0: sets to 1 inside scope, restores 0 on exit.
        EXPECT(bw::ScopedKiMissionPartialPause::ActiveGuardedKiMissionOnCurrentThread() == nullptr);
        {
            bw::ScopedKiMissionPartialPause guard(fakeKi.data(), true);
            EXPECT(guard.Modified());
            EXPECT(fakeKi[bw::kKiMissionPartialPauseOffset] == 1);
            EXPECT(bw::ScopedKiMissionPartialPause::ActiveGuardedKiMissionOnCurrentThread() == fakeKi.data());
        }
        EXPECT(fakeKi[bw::kKiMissionPartialPauseOffset] == 0);
        EXPECT(bw::ScopedKiMissionPartialPause::ActiveGuardedKiMissionOnCurrentThread() == nullptr);

        // Engaged when stock flag is ALREADY 1: does not modify and does NOT clear to 0 on exit.
        fakeKi[bw::kKiMissionPartialPauseOffset] = 1;
        {
            bw::ScopedKiMissionPartialPause guard(fakeKi.data(), true);
            EXPECT(!guard.Modified());
            EXPECT(fakeKi[bw::kKiMissionPartialPauseOffset] == 1);
            EXPECT(bw::ScopedKiMissionPartialPause::ActiveGuardedKiMissionOnCurrentThread() == nullptr);
        }
        EXPECT(fakeKi[bw::kKiMissionPartialPauseOffset] == 1);

        // Not engaged: leaves flag untouched.
        fakeKi[bw::kKiMissionPartialPauseOffset] = 0;
        {
            bw::ScopedKiMissionPartialPause guard(fakeKi.data(), false);
            EXPECT(!guard.Modified());
            EXPECT(fakeKi[bw::kKiMissionPartialPauseOffset] == 0);
        }
        EXPECT(fakeKi[bw::kKiMissionPartialPauseOffset] == 0);

        // Null pointer safety.
        {
            bw::ScopedKiMissionPartialPause guard(nullptr, true);
            EXPECT(!guard.Modified());
        }
    }

    // 5. Dynamic operand & E8 rel32 call target decoding helpers.
    {
        // Negative rel32: 0x005EA28B + 5 + (-0x001031F0) = 0x004E70A0 (Network::IsMultiplayer).
        const uint8_t negCall[5] = {0xE8, 0x10, 0xCE, 0xEF, 0xFF};
        const auto negTarget = bw::DecodeRel32CallTarget(negCall, sizeof(negCall), 0x005EA28Bu);
        EXPECT(negTarget.has_value() && *negTarget == 0x004E70A0u);

        // Positive rel32: 0x004C2DA8 + 5 + (+0x0012D903) = 0x005F06B0 (Mission::IsPartialPaused).
        const uint8_t posCall[5] = {0xE8, 0x03, 0xD9, 0x12, 0x00};
        const auto posTarget = bw::DecodeRel32CallTarget(posCall, sizeof(posCall), 0x004C2DA8u);
        EXPECT(posTarget.has_value() && *posTarget == 0x005F06B0u);

        // Invalid opcode, truncated buffer, null pointer, or underflow target -> nullopt.
        const uint8_t badOp[5] = {0xE9, 0x00, 0x00, 0x00, 0x00};
        EXPECT(!bw::DecodeRel32CallTarget(badOp, sizeof(badOp), 0x00401000u).has_value());
        EXPECT(!bw::DecodeRel32CallTarget(posCall, 4, 0x004C2DA8u).has_value());
        EXPECT(!bw::DecodeRel32CallTarget(nullptr, 5, 0x004C2DA8u).has_value());
        const uint8_t underflowCall[5] = {0xE8, 0x00, 0x00, 0x00, 0x80};
        EXPECT(!bw::DecodeRel32CallTarget(underflowCall, sizeof(underflowCall), 0x00401000u).has_value());

        // mov ecx, [0x008739AC]
        const uint8_t movEcx[6] = {0x8B, 0x0D, 0xAC, 0x39, 0x87, 0x00};
        const auto glob = bw::DecodeMovEcxIndirectGlobal(movEcx, sizeof(movEcx));
        EXPECT(glob.has_value() && *glob == 0x008739ACu);
        const uint8_t movZero[6] = {0x8B, 0x0D, 0x00, 0x00, 0x00, 0x00};
        EXPECT(!bw::DecodeMovEcxIndirectGlobal(movZero, sizeof(movZero)).has_value());
        EXPECT(!bw::DecodeMovEcxIndirectGlobal(movEcx, 5).has_value());
        const uint8_t badMov[6] = {0x8B, 0x05, 0xAC, 0x39, 0x87, 0x00};
        EXPECT(!bw::DecodeMovEcxIndirectGlobal(badMov, sizeof(badMov)).has_value());

        // Synthetic PAUSE_SP_MP_BRANCH buffer.
        const uint8_t synthBranch[19] = {
            0x81, 0x3F, 0x19, 0x04, 0x00, 0x00,
            0x75, 0x25,
            0x8B, 0x0D, 0xBC, 0x39, 0x87, 0x00,
            0xE8, 0x10, 0xCE, 0xEF, 0xFF
        };
        const auto spMp = bw::ResolvePauseSpMpTargets(synthBranch, sizeof(synthBranch), 0x005EA27Du);
        EXPECT(spMp.has_value());
        if (spMp) {
            EXPECT(spMp->networkGlobalPtrAddr == 0x008739BCu);
            EXPECT(spMp->isMultiplayerAddr == 0x004E70A0u);
        }
        EXPECT(!bw::ResolvePauseSpMpTargets(synthBranch, 18, 0x005EA27Du).has_value());

        // Synthetic MISSION_TIMER_PARTIAL_PAUSE buffer.
        const uint8_t synthTimer[11] = {
            0x8B, 0x0D, 0x94, 0x5A, 0x87, 0x00,
            0xE8, 0x03, 0xD9, 0x12, 0x00
        };
        const auto timer = bw::ResolveMissionTimerPauseTargets(synthTimer, sizeof(synthTimer), 0x004C2DA2u);
        EXPECT(timer.has_value());
        if (timer) {
            EXPECT(timer->isPartialPausedAddr == 0x005F06B0u);
            EXPECT(timer->timerReturnAddr == 0x004C2DADu);
        }
        EXPECT(!bw::ResolveMissionTimerPauseTargets(synthTimer, 10, 0x004C2DA2u).has_value());
    }

    // 6. Config toggle: ActivePause=0 installs nothing.
    bw::Config disabledCfg{};
    disabledCfg.activePause = false;
    EXPECT(!bw::InstallActivePausePatch(disabledCfg));

    // 7. Lazy MissionTracker gating (Slice 2 follow-up f1 + Stage 3 follow-up f2).
    {
        bw::Config none{};
        none.activePause = false;
        none.cameraExpandLimits = false;
        none.cameraFixZoomDrift = false;
        none.cameraFastMultiplier = 1.0f;
        none.pathfinding.enabled = false;
        none.graphics.dynamicLights = false;
        none.controls.lootHighlight = false;
        EXPECT(!bw::NeedsMissionTracker(none));

        auto onlyPause = none;
        onlyPause.activePause = true;
        EXPECT(bw::NeedsMissionTracker(onlyPause));

        auto onlyExpand = none;
        onlyExpand.cameraExpandLimits = true;
        EXPECT(bw::NeedsMissionTracker(onlyExpand));

        auto onlyDrift = none;
        onlyDrift.cameraFixZoomDrift = true;
        EXPECT(bw::NeedsMissionTracker(onlyDrift));

        auto onlyBoost = none;
        onlyBoost.cameraFastMultiplier = 2.0f;
        EXPECT(bw::NeedsMissionTracker(onlyBoost));

        auto onlyPathfinding = none;
        onlyPathfinding.pathfinding.enabled = true;
        EXPECT(bw::NeedsMissionTracker(onlyPathfinding));
    }
}

void TestWidescreenCoreLogic() {
    auto expectDesign = [&](const bw::DesignSpace& ds, float expW, float expH) {
        EXPECT(ds.w >= 800.0f && ds.h >= 600.0f);
        EXPECT(std::fabs(ds.w - expW) < 1e-4f);
        EXPECT(std::fabs(ds.h - expH) < 1e-4f);
        EXPECT(std::fabs(ds.invW - (1.0f / expW)) < 1e-6f);
        EXPECT(std::fabs(ds.invH - (1.0f / expH)) < 1e-6f);
        EXPECT(std::fabs(ds.halfW - (expW * 0.5f)) < 1e-4f);
        EXPECT(std::fabs(ds.halfH - (expH * 0.5f)) < 1e-4f);
        EXPECT(std::fabs(ds.invHalfW - (2.0f / expW)) < 1e-6f);
        EXPECT(std::fabs(ds.invHalfH - (2.0f / expH)) < 1e-6f);
        EXPECT(std::fabs(ds.maxX - (expW - 1.0f)) < 1e-4f);
        EXPECT(std::fabs(ds.maxY - (expH - 1.0f)) < 1e-4f);
        EXPECT(std::fabs(ds.edgeX - (expW - 20.0f)) < 1e-4f);
        EXPECT(std::fabs(ds.edgeY - (expH - 20.0f)) < 1e-4f);
        EXPECT(std::fabs(ds.threeQuarterW - (expW * 0.75f)) < 1e-4f);
        EXPECT(std::fabs(ds.threeQuarterH - (expH * 0.75f)) < 1e-4f);
        EXPECT(std::fabs(ds.invQuarterW - (4.0f / expW)) < 1e-6f);
        EXPECT(std::fabs(ds.invQuarterH - (4.0f / expH)) < 1e-6f);
    };

    // 1. DesignSpace math across 4:3, 5:4, 16:9, 16:10, 21:9, 32:9 + all 4 HudScale presets.
    {
        bw::DesignSpace ds{};
        expectDesign(ds, 800.0f, 600.0f);

        // 4:3 and narrower (5:4) always stay stock 800x600 across all HudScale presets.
        for (bw::HudScale scale : {bw::HudScale::Large, bw::HudScale::Medium, bw::HudScale::Small, bw::HudScale::Native}) {
            bw::UpdateDesignSpace(ds, 800, 600, scale, true);
            expectDesign(ds, 800.0f, 600.0f);
            bw::UpdateDesignSpace(ds, 1024, 768, scale, true);
            expectDesign(ds, 800.0f, 600.0f);
            bw::UpdateDesignSpace(ds, 1600, 1200, scale, true);
            expectDesign(ds, 800.0f, 600.0f);
            bw::UpdateDesignSpace(ds, 1280, 1024, scale, true);
            expectDesign(ds, 800.0f, 600.0f);
        }

        // Disabled WidescreenHud or zero dims keep stock 800x600.
        bw::UpdateDesignSpace(ds, 1920, 1080, bw::HudScale::Large, false);
        expectDesign(ds, 800.0f, 600.0f);
        bw::UpdateDesignSpace(ds, 0, 1080, bw::HudScale::Large, true);
        expectDesign(ds, 800.0f, 600.0f);
        bw::UpdateDesignSpace(ds, 1920, 0, bw::HudScale::Large, true);
        expectDesign(ds, 800.0f, 600.0f);

        // 16:9 (1920x1080 and 2560x1440)
        bw::UpdateDesignSpace(ds, 1920, 1080, bw::HudScale::Large, true);
        expectDesign(ds, 1067.0f, 600.0f);
        bw::UpdateDesignSpace(ds, 1920, 1080, bw::HudScale::Medium, true);
        expectDesign(ds, 1280.0f, 720.0f);
        bw::UpdateDesignSpace(ds, 1920, 1080, bw::HudScale::Small, true);
        expectDesign(ds, 1600.0f, 900.0f);
        bw::UpdateDesignSpace(ds, 1920, 1080, bw::HudScale::Native, true);
        expectDesign(ds, 1920.0f, 1080.0f);

        bw::UpdateDesignSpace(ds, 2560, 1440, bw::HudScale::Large, true);
        expectDesign(ds, 1067.0f, 600.0f);
        bw::UpdateDesignSpace(ds, 2560, 1440, bw::HudScale::Native, true);
        expectDesign(ds, 1920.0f, 1080.0f);

        // 16:10 (1920x1200)
        bw::UpdateDesignSpace(ds, 1920, 1200, bw::HudScale::Large, true);
        expectDesign(ds, 960.0f, 600.0f);
        bw::UpdateDesignSpace(ds, 1920, 1200, bw::HudScale::Medium, true);
        expectDesign(ds, 1152.0f, 720.0f);
        bw::UpdateDesignSpace(ds, 1920, 1200, bw::HudScale::Small, true);
        expectDesign(ds, 1440.0f, 900.0f);
        bw::UpdateDesignSpace(ds, 1920, 1200, bw::HudScale::Native, true);
        expectDesign(ds, 1728.0f, 1080.0f);

        // 21:9 (2560x1080 and 3440x1440)
        bw::UpdateDesignSpace(ds, 2560, 1080, bw::HudScale::Large, true);
        expectDesign(ds, 1422.0f, 600.0f);
        bw::UpdateDesignSpace(ds, 2560, 1080, bw::HudScale::Medium, true);
        expectDesign(ds, 1707.0f, 720.0f);
        bw::UpdateDesignSpace(ds, 2560, 1080, bw::HudScale::Small, true);
        expectDesign(ds, 2133.0f, 900.0f);
        bw::UpdateDesignSpace(ds, 2560, 1080, bw::HudScale::Native, true);
        expectDesign(ds, 2560.0f, 1080.0f);

        bw::UpdateDesignSpace(ds, 3440, 1440, bw::HudScale::Large, true);
        expectDesign(ds, 1433.0f, 600.0f);
        bw::UpdateDesignSpace(ds, 3440, 1440, bw::HudScale::Native, true);
        expectDesign(ds, 2580.0f, 1080.0f);

        // 32:9 (5120x1440)
        bw::UpdateDesignSpace(ds, 5120, 1440, bw::HudScale::Large, true);
        expectDesign(ds, 2133.0f, 600.0f);
        bw::UpdateDesignSpace(ds, 5120, 1440, bw::HudScale::Medium, true);
        expectDesign(ds, 2560.0f, 720.0f);
        bw::UpdateDesignSpace(ds, 5120, 1440, bw::HudScale::Small, true);
        expectDesign(ds, 3200.0f, 900.0f);
        bw::UpdateDesignSpace(ds, 5120, 1440, bw::HudScale::Native, true);
        expectDesign(ds, 3840.0f, 1080.0f);

        // Lower physical heights clamp dh cleanly without downscaling below 1:1 or breaking w>=800,h>=600.
        bw::UpdateDesignSpace(ds, 1280, 720, bw::HudScale::Native, true);
        expectDesign(ds, 1280.0f, 720.0f);
        bw::UpdateDesignSpace(ds, 960, 540, bw::HudScale::Native, true);
        expectDesign(ds, 1067.0f, 600.0f);

        // ResetDesignSpace restores exact stock 800x600.
        bw::ResetDesignSpace(ds);
        expectDesign(ds, 800.0f, 600.0f);

        // Verify field pointer lookup maps every DesignSpaceField to its exact member.
        EXPECT(bw::GetDesignSpaceFieldPtr(ds, bw::DesignSpaceField::W) == &ds.w);
        EXPECT(bw::GetDesignSpaceFieldPtr(ds, bw::DesignSpaceField::H) == &ds.h);
        EXPECT(bw::GetDesignSpaceFieldPtr(ds, bw::DesignSpaceField::InvW) == &ds.invW);
        EXPECT(bw::GetDesignSpaceFieldPtr(ds, bw::DesignSpaceField::InvH) == &ds.invH);
        EXPECT(bw::GetDesignSpaceFieldPtr(ds, bw::DesignSpaceField::HalfW) == &ds.halfW);
        EXPECT(bw::GetDesignSpaceFieldPtr(ds, bw::DesignSpaceField::HalfH) == &ds.halfH);
        EXPECT(bw::GetDesignSpaceFieldPtr(ds, bw::DesignSpaceField::InvHalfW) == &ds.invHalfW);
        EXPECT(bw::GetDesignSpaceFieldPtr(ds, bw::DesignSpaceField::InvHalfH) == &ds.invHalfH);
        EXPECT(bw::GetDesignSpaceFieldPtr(ds, bw::DesignSpaceField::MaxX) == &ds.maxX);
        EXPECT(bw::GetDesignSpaceFieldPtr(ds, bw::DesignSpaceField::MaxY) == &ds.maxY);
        EXPECT(bw::GetDesignSpaceFieldPtr(ds, bw::DesignSpaceField::EdgeX) == &ds.edgeX);
        EXPECT(bw::GetDesignSpaceFieldPtr(ds, bw::DesignSpaceField::EdgeY) == &ds.edgeY);
        EXPECT(bw::GetDesignSpaceFieldPtr(ds, bw::DesignSpaceField::ThreeQuarterW) == &ds.threeQuarterW);
        EXPECT(bw::GetDesignSpaceFieldPtr(ds, bw::DesignSpaceField::ThreeQuarterH) == &ds.threeQuarterH);
        EXPECT(bw::GetDesignSpaceFieldPtr(ds, bw::DesignSpaceField::InvQuarterW) == &ds.invQuarterW);
        EXPECT(bw::GetDesignSpaceFieldPtr(ds, bw::DesignSpaceField::InvQuarterH) == &ds.invQuarterH);
    }

    // 2. Font scaling across all 9 Tahoma sites, preserving sign and untouched non-matching callers.
    {
        constexpr uintptr_t kInitBase = 0x006DA330u;
        bw::DesignSpace ds1080Large{};
        bw::UpdateDesignSpace(ds1080Large, 1920, 1080, bw::HudScale::Large, true);

        // 1920/1067 = 1.799437..., 1080/600 = 1.8 -> min = 1.799437...
        const int expectedLarge[9] = {25, 25, 43, 43, 21, 21, 53, 34, 34};
        for (size_t i = 0; i < bw::kTahomaFontSites.size(); ++i) {
            const auto& site = bw::kTahomaFontSites[i];
            const uintptr_t ret = kInitBase + site.returnOffset;
            EXPECT(bw::ScaleCreateFontHeight(ret, kInitBase, site.baseHeight, 1920, 1080, ds1080Large) ==
                   expectedLarge[i]);
            // Negative height sign must be preserved.
            EXPECT(bw::ScaleCreateFontHeight(ret, kInitBase, -site.baseHeight, 1920, 1080, ds1080Large) ==
                   -expectedLarge[i]);
        }

        // Native 1920x1080 (scale = 1.0): exact base heights.
        bw::DesignSpace ds1080Native{};
        bw::UpdateDesignSpace(ds1080Native, 1920, 1080, bw::HudScale::Native, true);
        for (const auto& site : bw::kTahomaFontSites) {
            EXPECT(bw::ScaleCreateFontHeight(
                kInitBase + site.returnOffset, kInitBase, site.baseHeight, 1920, 1080, ds1080Native) ==
                site.baseHeight);
        }

        // Minimum clamp to 1 (and -1 for negative height) on extreme downscale.
        EXPECT(bw::ScaleCreateFontHeight(kInitBase + 0x343u, kInitBase, 12, 10, 10, ds1080Native) == 1);
        EXPECT(bw::ScaleCreateFontHeight(kInitBase + 0x343u, kInitBase, -12, 10, 10, ds1080Native) == -1);

        // Non-matching return address or invalid dimensions return original height untouched.
        EXPECT(bw::ScaleCreateFontHeight(kInitBase + 0x100u, kInitBase, 17, 1920, 1080, ds1080Large) == 17);
        EXPECT(bw::ScaleCreateFontHeight(0x00401000u, kInitBase, -22, 1920, 1080, ds1080Large) == -22);
        EXPECT(bw::ScaleCreateFontHeight(kInitBase + 0x19Bu, 0, 14, 1920, 1080, ds1080Large) == 14);
        EXPECT(bw::ScaleCreateFontHeight(kInitBase + 0x19Bu, kInitBase, 14, 0, 1080, ds1080Large) == 14);
    }

    // 3. Mouse EventDispatcher rescaling + non-mutating copy for double-dispatched wheel buffers.
    {
        constexpr uintptr_t kHmBase = 0x00628520u;
        const std::array<uintptr_t, 4> allowed{{
            kHmBase + 0x35Cu,
            kHmBase + 0x489u,
            kHmBase + 0x4D8u,
            kHmBase + 0x94Eu,
        }};

        bw::DesignSpace ds{};
        bw::UpdateDesignSpace(ds, 1920, 1080, bw::HudScale::Medium, true); // 1280 x 720 (1.6x, 1.2x)

        // Motion X & Y via type == 5.
        {
            bw::AxisEvent origX{bw::kMouseAxisX, 400.0f};
            bw::AxisEvent localAxis{};
            bw::ButtonEvent localBtn{};
            void* pX = bw::PrepareEventDispatcherPayload(
                bw::kEventTypeMouseAxis, &origX, allowed[0], allowed, ds, localAxis, localBtn);
            EXPECT(pX == &localAxis);
            EXPECT(std::fabs(localAxis.value - 640.0f) < 1e-4f);
            EXPECT(localAxis.axis == bw::kMouseAxisX);
            EXPECT(std::fabs(origX.value - 400.0f) < 1e-6f); // source buffer untouched

            bw::AxisEvent origY{bw::kMouseAxisY, 300.0f};
            void* pY = bw::PrepareEventDispatcherPayload(
                bw::kEventTypeMouseAxis, &origY, allowed[3], allowed, ds, localAxis, localBtn);
            EXPECT(pY == &localAxis);
            EXPECT(std::fabs(localAxis.value - 360.0f) < 1e-4f);
            EXPECT(std::fabs(origY.value - 300.0f) < 1e-6f);

            // Unknown axis passes through untouched.
            bw::AxisEvent otherAxis{0x00000002u, 123.0f};
            void* pOther = bw::PrepareEventDispatcherPayload(
                bw::kEventTypeMouseAxis, &otherAxis, allowed[3], allowed, ds, localAxis, localBtn);
            EXPECT(pOther == &otherAxis);
            EXPECT(std::fabs(otherAxis.value - 123.0f) < 1e-6f);
        }

        // Double-dispatched wheel stack buffer (+0x489 type 7, then +0x4D8 type 6) NEVER double-scales!
        {
            bw::ButtonEvent sharedWheelBuf{};
            sharedWheelBuf.button = 0x80000003u;
            sharedWheelBuf.x = 500.0f;
            sharedWheelBuf.y = 250.0f;
            sharedWheelBuf.state = 1u;

            bw::AxisEvent localAxis{};
            bw::ButtonEvent localBtn1{};
            void* p1 = bw::PrepareEventDispatcherPayload(
                7u, &sharedWheelBuf, allowed[1], allowed, ds, localAxis, localBtn1);
            EXPECT(p1 == &localBtn1);
            EXPECT(localBtn1.button == 0x80000003u);
            EXPECT(localBtn1.state == 1u);
            EXPECT(std::fabs(localBtn1.x - 800.0f) < 1e-4f);
            EXPECT(std::fabs(localBtn1.y - 300.0f) < 1e-4f);
            // Caller stack buffer must still hold original 800x600 coordinates!
            EXPECT(std::fabs(sharedWheelBuf.x - 500.0f) < 1e-6f);
            EXPECT(std::fabs(sharedWheelBuf.y - 250.0f) < 1e-6f);

            bw::ButtonEvent localBtn2{};
            void* p2 = bw::PrepareEventDispatcherPayload(
                6u, &sharedWheelBuf, allowed[2], allowed, ds, localAxis, localBtn2);
            EXPECT(p2 == &localBtn2);
            EXPECT(std::fabs(localBtn2.x - 800.0f) < 1e-4f);
            EXPECT(std::fabs(localBtn2.y - 300.0f) < 1e-4f);
            EXPECT(std::fabs(sharedWheelBuf.x - 500.0f) < 1e-6f);
            EXPECT(std::fabs(sharedWheelBuf.y - 250.0f) < 1e-6f);
        }

        // Physical-coordinate caller (e.g. 0x6D2E37 / 0x6D2E77) is NOT rescaled.
        {
            bw::ButtonEvent physBtn{1u, 500.0f, 250.0f, 1u, {}};
            bw::AxisEvent localAxis{};
            bw::ButtonEvent localBtn{};
            EXPECT(bw::PrepareEventDispatcherPayload(
                7u, &physBtn, 0x006D2E37u, allowed, ds, localAxis, localBtn) == &physBtn);
            EXPECT(bw::PrepareEventDispatcherPayload(
                7u, &physBtn, 0x006D2E77u, allowed, ds, localAxis, localBtn) == &physBtn);
            EXPECT(std::fabs(physBtn.x - 500.0f) < 1e-6f);
        }

        // Stock 800x600 DesignSpace passes through without copying/scaling.
        {
            bw::DesignSpace stockDs{};
            bw::ButtonEvent btn{1u, 400.0f, 300.0f, 1u, {}};
            bw::AxisEvent localAxis{};
            bw::ButtonEvent localBtn{};
            EXPECT(bw::PrepareEventDispatcherPayload(
                8u, &btn, allowed[3], allowed, stockDs, localAxis, localBtn) == &btn);
        }
    }

    // 4. X87Disp32Patcher atomic validate-all-before-write + clean restore round-trip.
    {
        bw::DesignSpace ds{};
        bw::UpdateDesignSpace(ds, 1920, 1080, bw::HudScale::Large, true);

        // Two synthetic 6-byte x87 instructions: fmul [1/800] (D8 0D) and fdivr [600.0] (D8 3D).
        std::array<uint8_t, 12> synthCode{};
        const uint32_t vaInvW = bw::ExpectedStockRdataVa(bw::DesignSpaceField::InvW);
        const uint32_t vaH = bw::ExpectedStockRdataVa(bw::DesignSpaceField::H);
        synthCode[0] = 0xD8u;
        synthCode[1] = 0x0Du;
        std::memcpy(synthCode.data() + 2, &vaInvW, sizeof(vaInvW));
        synthCode[6] = 0xD8u;
        synthCode[7] = 0x3Du;
        std::memcpy(synthCode.data() + 8, &vaH, sizeof(vaH));
        const std::array<uint8_t, 12> originalCopy = synthCode;

        const uintptr_t baseAddr = reinterpret_cast<uintptr_t>(synthCode.data());

        // Mismatch on second site must reject the ENTIRE batch and leave first site untouched!
        {
            bw::X87Disp32Patcher patcher{};
            const std::vector<bw::ResolvedX87Site> badBatch{
                {baseAddr + 0u, 0xD8u, 0x0Du, vaInvW, bw::DesignSpaceField::InvW},
                {baseAddr + 6u, 0xD8u, 0x3Du, vaH + 4u, bw::DesignSpaceField::H}, // wrong VA
            };
            EXPECT(!patcher.ApplyBatch(badBatch, ds));
            EXPECT(patcher.PatchedCount() == 0);
            EXPECT(synthCode == originalCopy);
        }

        // Valid batch rewrites both disp32 operands to &ds.invW / &ds.h and RestoreAll restores verbatim.
        {
            bw::X87Disp32Patcher patcher{};
            const std::vector<bw::ResolvedX87Site> goodBatch{
                {baseAddr + 0u, 0xD8u, 0x0Du, vaInvW, bw::DesignSpaceField::InvW},
                {baseAddr + 6u, 0xD8u, 0x3Du, vaH, bw::DesignSpaceField::H},
            };
            EXPECT(patcher.ApplyBatch(goodBatch, ds));
            EXPECT(patcher.PatchedCount() == 2);

            uint32_t patched0 = 0;
            uint32_t patched1 = 0;
            std::memcpy(&patched0, synthCode.data() + 2, sizeof(patched0));
            std::memcpy(&patched1, synthCode.data() + 8, sizeof(patched1));
            EXPECT(synthCode[0] == 0xD8u && synthCode[1] == 0x0Du);
            EXPECT(synthCode[6] == 0xD8u && synthCode[7] == 0x3Du);
            EXPECT(patched0 == static_cast<uint32_t>(reinterpret_cast<uintptr_t>(&ds.invW)));
            EXPECT(patched1 == static_cast<uint32_t>(reinterpret_cast<uintptr_t>(&ds.h)));

            patcher.RestoreAll();
            EXPECT(patcher.PatchedCount() == 0);
            EXPECT(synthCode == originalCopy);
        }
    }

    // 5. VerifyCreateFontMovSite & VerifyRenderClearPushSite helpers.
    {
        const uint8_t validMov[6] = {0x8Bu, 0x3Du, 0x54u, 0x60u, 0x7Bu, 0x00u};
        const auto iatVa = bw::VerifyCreateFontMovSite(validMov, sizeof(validMov));
        EXPECT(iatVa.has_value() && *iatVa == 0x007B6054u);
        const uint8_t badMov[6] = {0x8Bu, 0x35u, 0x54u, 0x60u, 0x7Bu, 0x00u};
        EXPECT(!bw::VerifyCreateFontMovSite(badMov, sizeof(badMov)).has_value());
        EXPECT(!bw::VerifyCreateFontMovSite(validMov, 5).has_value());

        const uint8_t validPush[2] = {0x6Au, 0x02u};
        const uint8_t alreadyPatched[2] = {0x6Au, 0x03u};
        EXPECT(bw::VerifyRenderClearPushSite(validPush, sizeof(validPush)));
        EXPECT(!bw::VerifyRenderClearPushSite(alreadyPatched, sizeof(alreadyPatched)));
        EXPECT(!bw::VerifyRenderClearPushSite(validPush, 1));
    }

    // 6. Borderless/non-exclusive resolution sync (REQ-10 P1) & RAII displayDevice guard.
    {
        // Non-exclusive (app+0xC5 == 0): registry/device holds 800x600 while borderless client
        // is 1920x1080 -> authoritative 1920x1080, overrideDisplayDevice=true, DesignSpace 1067x600.
        const auto borderlessRes = bw::ResolveEffectiveRenderResolution(false, 1920, 1080, 800, 600);
        EXPECT(borderlessRes.valid);
        EXPECT(borderlessRes.width == 1920u);
        EXPECT(borderlessRes.height == 1080u);
        EXPECT(borderlessRes.overrideDisplayDevice);

        bw::DesignSpace dsBorderless{};
        bw::UpdateDesignSpace(dsBorderless, borderlessRes.width, borderlessRes.height, bw::HudScale::Large, true);
        expectDesign(dsBorderless, 1067.0f, 600.0f);

        // Verify font height scaling uses the synced 1920x1080 client size (not stale 800x600).
        constexpr uintptr_t kInitBase = 0x006DA330u;
        EXPECT(bw::ScaleCreateFontHeight(
                   kInitBase + 0x19Bu, kInitBase, 14, borderlessRes.width, borderlessRes.height, dsBorderless) == 25);

        // Non-exclusive when device already matches client: valid without redundant device override.
        const auto matchedRes = bw::ResolveEffectiveRenderResolution(false, 1280, 720, 1280, 720);
        EXPECT(matchedRes.valid && matchedRes.width == 1280u && matchedRes.height == 720u);
        EXPECT(!matchedRes.overrideDisplayDevice);

        // Non-exclusive with unset/invalid client dimensions falls back cleanly to displayDevice.
        const auto fallbackZero = bw::ResolveEffectiveRenderResolution(false, 0, 0, 1280, 720);
        EXPECT(fallbackZero.valid && fallbackZero.width == 1280u && fallbackZero.height == 720u);
        EXPECT(!fallbackZero.overrideDisplayDevice);

        const auto fallbackNeg = bw::ResolveEffectiveRenderResolution(false, -1, 1080, 1280, 720);
        EXPECT(fallbackNeg.valid && fallbackNeg.width == 1280u && fallbackNeg.height == 720u);
        EXPECT(!fallbackNeg.overrideDisplayDevice);

        const auto fallbackHuge = bw::ResolveEffectiveRenderResolution(
            false, static_cast<int32_t>(bw::kMaxValidPhysicalDim + 1u), 1080, 1280, 720);
        EXPECT(fallbackHuge.valid && fallbackHuge.width == 1280u && fallbackHuge.height == 720u);
        EXPECT(!fallbackHuge.overrideDisplayDevice);

        // Non-exclusive with null/zero displayDevice still resolves valid client dimensions.
        const auto noDevRes = bw::ResolveEffectiveRenderResolution(false, 1920, 1080, 0, 0);
        EXPECT(noDevRes.valid && noDevRes.width == 1920u && noDevRes.height == 1080u);
        EXPECT(noDevRes.overrideDisplayDevice);

        // Exclusive fullscreen (app+0xC5 != 0): always preserves [app+0xB4]+0x20/+0x24 untouched.
        const auto fsRes1 = bw::ResolveEffectiveRenderResolution(true, 1920, 1080, 800, 600);
        EXPECT(fsRes1.valid && fsRes1.width == 800u && fsRes1.height == 600u);
        EXPECT(!fsRes1.overrideDisplayDevice);

        const auto fsRes2 = bw::ResolveEffectiveRenderResolution(true, 800, 600, 1920, 1080);
        EXPECT(fsRes2.valid && fsRes2.width == 1920u && fsRes2.height == 1080u);
        EXPECT(!fsRes2.overrideDisplayDevice);

        // Both invalid -> invalid resolution.
        const auto invalidRes = bw::ResolveEffectiveRenderResolution(false, 0, 0, 0, 0);
        EXPECT(!invalidRes.valid && !invalidRes.overrideDisplayDevice);

        const auto invalidFs = bw::ResolveEffectiveRenderResolution(true, 1920, 1080, 0, 0);
        EXPECT(!invalidFs.valid && !invalidFs.overrideDisplayDevice);

        // RAII ScopedDisplayDeviceSizeGuard temporarily overrides [displayDevice+0x20/+0x24]
        // and restores exact original values immediately on scope exit.
        alignas(16) uint8_t fakeDevice[0x40]{};
        auto readDevDim = [&](size_t off) -> int32_t {
            int32_t v = 0;
            std::memcpy(&v, fakeDevice + off, sizeof(v));
            return v;
        };
        const int32_t initW = 800;
        const int32_t initH = 600;
        std::memcpy(fakeDevice + bw::kDisplayWidthOffset, &initW, sizeof(initW));
        std::memcpy(fakeDevice + bw::kDisplayHeightOffset, &initH, sizeof(initH));

        {
            bw::ScopedDisplayDeviceSizeGuard guard(
                fakeDevice,
                borderlessRes.valid && borderlessRes.overrideDisplayDevice,
                static_cast<int32_t>(borderlessRes.width),
                static_cast<int32_t>(borderlessRes.height)
            );
            EXPECT(guard.Active());
            EXPECT(readDevDim(bw::kDisplayWidthOffset) == 1920);
            EXPECT(readDevDim(bw::kDisplayHeightOffset) == 1080);
        }
        EXPECT(readDevDim(bw::kDisplayWidthOffset) == 800);
        EXPECT(readDevDim(bw::kDisplayHeightOffset) == 600);

        // Fullscreen mode (apply=false) leaves [displayDevice+0x20/+0x24] untouched.
        {
            bw::ScopedDisplayDeviceSizeGuard guard(
                fakeDevice,
                fsRes1.valid && fsRes1.overrideDisplayDevice,
                1920,
                1080
            );
            EXPECT(!guard.Active());
            EXPECT(readDevDim(bw::kDisplayWidthOffset) == 800);
            EXPECT(readDevDim(bw::kDisplayHeightOffset) == 600);
        }

        // Null displayDevice or invalid dims are safe no-ops.
        {
            bw::ScopedDisplayDeviceSizeGuard nullGuard(nullptr, true, 1920, 1080);
            EXPECT(!nullGuard.Active());
            bw::ScopedDisplayDeviceSizeGuard badDimGuard(fakeDevice, true, 0, 1080);
            EXPECT(!badDimGuard.Active());
            EXPECT(readDevDim(bw::kDisplayWidthOffset) == 800);
            EXPECT(readDevDim(bw::kDisplayHeightOffset) == 600);
        }
    }

    // 7. Runtime dependency gating for WidescreenUi & WidescreenLayout.
    {
        bw::Config enabledCfg{};
        enabledCfg.widescreenHud = true;
        bw::Config disabledCfg{};
        disabledCfg.widescreenHud = false;

        EXPECT(bw::ShouldInstallWidescreenDependents(enabledCfg, true));
        EXPECT(!bw::ShouldInstallWidescreenDependents(enabledCfg, false));
        EXPECT(!bw::ShouldInstallWidescreenDependents(disabledCfg, true));
        EXPECT(!bw::ShouldInstallWidescreenDependents(disabledCfg, false));
    }

    // 7b. ComputeFullscreenBinkRect: Fit (4:3 aspect-preserving) & Center (1:1 native).
    {
        auto toPhys = [](const bw::BinkVideoRectF& r, uint32_t physW, uint32_t physH, const bw::DesignSpace& ds) {
            return bw::BinkVideoRectF{
                r.left * static_cast<float>(physW) * ds.invW,
                r.top * static_cast<float>(physH) * ds.invH,
                r.right * static_cast<float>(physW) * ds.invW,
                r.bottom * static_cast<float>(physH) * ds.invH,
            };
        };

        // 1920x1080 across both Large (1067x600) and Native (1920x1080) HUD scales.
        for (bw::HudScale scale : {bw::HudScale::Large, bw::HudScale::Medium, bw::HudScale::Small, bw::HudScale::Native}) {
            bw::DesignSpace ds{};
            bw::UpdateDesignSpace(ds, 1920u, 1080u, scale, true);

            // Fit 640x480 -> 1440x1080 centered at X=[240, 1680], Y=[0, 1080].
            const auto fitRect = bw::ComputeFullscreenBinkRect(bw::VideoScaling::Fit, 640u, 480u, 1920u, 1080u, ds);
            const auto fitPx = toPhys(fitRect, 1920u, 1080u, ds);
            EXPECT(std::fabs(fitPx.left - 240.0f) < 0.05f);
            EXPECT(std::fabs(fitPx.top - 0.0f) < 0.05f);
            EXPECT(std::fabs(fitPx.right - 1680.0f) < 0.05f);
            EXPECT(std::fabs(fitPx.bottom - 1080.0f) < 0.05f);

            // Center 640x480 -> native 1:1 pixels centered at X=[640, 1280], Y=[300, 780].
            const auto ctrRect = bw::ComputeFullscreenBinkRect(bw::VideoScaling::Center, 640u, 480u, 1920u, 1080u, ds);
            const auto ctrPx = toPhys(ctrRect, 1920u, 1080u, ds);
            EXPECT(std::fabs(ctrPx.left - 640.0f) < 0.05f);
            EXPECT(std::fabs(ctrPx.top - 300.0f) < 0.05f);
            EXPECT(std::fabs(ctrPx.right - 1280.0f) < 0.05f);
            EXPECT(std::fabs(ctrPx.bottom - 780.0f) < 0.05f);
        }

        // 5:4 monitor (1280x1024): Fit letterboxes 640x480 -> 1280x960 at Y=[32, 992].
        {
            bw::DesignSpace ds{};
            bw::UpdateDesignSpace(ds, 1280u, 1024u, bw::HudScale::Large, true);
            const auto fitRect = bw::ComputeFullscreenBinkRect(bw::VideoScaling::Fit, 640u, 480u, 1280u, 1024u, ds);
            const auto fitPx = toPhys(fitRect, 1280u, 1024u, ds);
            EXPECT(std::fabs(fitPx.left - 0.0f) < 0.05f);
            EXPECT(std::fabs(fitPx.top - 32.0f) < 0.05f);
            EXPECT(std::fabs(fitPx.right - 1280.0f) < 0.05f);
            EXPECT(std::fabs(fitPx.bottom - 992.0f) < 0.05f);
        }

        // Screen smaller than 640x480: Center clamps gracefully without overflowing.
        {
            bw::DesignSpace ds{};
            bw::UpdateDesignSpace(ds, 512u, 384u, bw::HudScale::Large, true);
            const auto ctrRect = bw::ComputeFullscreenBinkRect(bw::VideoScaling::Center, 640u, 480u, 512u, 384u, ds);
            const auto ctrPx = toPhys(ctrRect, 512u, 384u, ds);
            EXPECT(std::fabs(ctrPx.left - 0.0f) < 0.05f);
            EXPECT(std::fabs(ctrPx.top - 0.0f) < 0.05f);
            EXPECT(std::fabs(ctrPx.right - 512.0f) < 0.05f);
            EXPECT(std::fabs(ctrPx.bottom - 384.0f) < 0.05f);
        }
    }

    // 8. BuildFontGlyphXOriginPatch: exact 31-byte transform preserving floor rel32 (+3 delta).
    {
        // Stock RU bytes at 0x00631ED5 (floor rel32 = +0x001291CE -> target 0x0075B0BB).
        const uint8_t stockRu[31] = {
            0xDBu, 0x43u, 0x10u,
            0x83u, 0xECu, 0x08u,
            0xD8u, 0x84u, 0x24u, 0x88u, 0x00u, 0x00u, 0x00u,
            0xD8u, 0x76u, 0x74u,
            0xDDu, 0x1Cu, 0x24u,
            0xE8u, 0xCEu, 0x91u, 0x12u, 0x00u,
            0xD8u, 0x4Eu, 0x74u,
            0xD9u, 0x5Cu, 0x24u, 0x38u,
        };
        std::array<uint8_t, bw::kFontGlyphXOriginPatchSize> patched{};
        EXPECT(bw::BuildFontGlyphXOriginPatch(stockRu, sizeof(stockRu), patched));
        // Verify head: sub esp,8; fld [esp+0x88]; fdiv [esi+0x74]; fstp [esp]; call <rel32+3>
        EXPECT(patched[0] == 0x83u && patched[1] == 0xECu && patched[2] == 0x08u);
        EXPECT(patched[3] == 0xD9u && patched[4] == 0x84u && patched[5] == 0x24u && patched[6] == 0x88u);
        EXPECT(patched[16] == 0xE8u);
        int32_t newRel32 = 0;
        std::memcpy(&newRel32, patched.data() + 17u, sizeof(newRel32));
        EXPECT(newRel32 == 0x001291D1); // 0x00631EE5 + 5 + 0x001291D1 == 0x0075B0BB
        // Verify fiadd [ebx+0x10] after call floor, followed by fmul [esi+0x74]; fstp [esp+0x38]
        EXPECT(patched[21] == 0xDAu && patched[22] == 0x43u && patched[23] == 0x10u);
        EXPECT(patched[24] == 0xD8u && patched[25] == 0x4Eu && patched[26] == 0x74u);
        EXPECT(patched[27] == 0xD9u && patched[28] == 0x5Cu && patched[29] == 0x24u && patched[30] == 0x38u);

        // Negative rel32 also preserves exact target.
        uint8_t negStock[31];
        std::memcpy(negStock, stockRu, sizeof(stockRu));
        const int32_t negRel = -0x100;
        std::memcpy(negStock + 20u, &negRel, sizeof(negRel));
        EXPECT(bw::BuildFontGlyphXOriginPatch(negStock, sizeof(negStock), patched));
        int32_t negNewRel = 0;
        std::memcpy(&negNewRel, patched.data() + 17u, sizeof(negNewRel));
        EXPECT(negNewRel == -0xFD);

        // Reject null, short buffer, or corrupted byte.
        EXPECT(!bw::BuildFontGlyphXOriginPatch(nullptr, 31, patched));
        EXPECT(!bw::BuildFontGlyphXOriginPatch(stockRu, 30, patched));
        uint8_t badStock[31];
        std::memcpy(badStock, stockRu, sizeof(stockRu));
        badStock[0] = 0x90u;
        EXPECT(!bw::BuildFontGlyphXOriginPatch(badStock, sizeof(badStock), patched));
    }

    // 9. Config toggle: WidescreenHud=0 installs nothing.
    bw::Config disabledCfg{};
    disabledCfg.widescreenHud = false;
    EXPECT(!bw::InstallWidescreenCorePatch(disabledCfg));
}

struct FakeUiNode {
    void* const* vtable = nullptr;
    uint8_t raw[0x150]{};
    int setSizeCalls = 0;
    int setPosCalls = 0;
    int lastOpOrder = 0;
    int setSizeOrder = 0;
    int setPosOrder = 0;
    float lastW = 0.0f;
    float lastH = 0.0f;
    float lastX = 0.0f;
    float lastY = 0.0f;
    FakeUiNode* child = nullptr;
};
static_assert(offsetof(FakeUiNode, raw) == sizeof(void*), "FakeUiNode vtable offset must be 0");

template <typename T>
void WriteFakeUiField(FakeUiNode& node, size_t offset, const T& value) {
    std::memcpy(reinterpret_cast<uint8_t*>(&node) + offset, &value, sizeof(value));
}

template <typename T>
T ReadFakeUiField(const FakeUiNode& node, size_t offset) {
    T value{};
    std::memcpy(&value, reinterpret_cast<const uint8_t*>(&node) + offset, sizeof(value));
    return value;
}

void __fastcall FakeUiSetPos(FakeUiNode* self, void* /*edx*/, float x, float y) {
    ++self->setPosCalls;
    self->setPosOrder = ++self->lastOpOrder;
    const float dx = x - self->lastX;
    const float dy = y - self->lastY;
    self->lastX = x;
    self->lastY = y;
    WriteFakeUiField<float>(*self, bw::kUiLocalXOffset, x);
    WriteFakeUiField<float>(*self, bw::kUiLocalYOffset, y);
    WriteFakeUiField<float>(*self, bw::kUiAbsXOffset, ReadFakeUiField<float>(*self, bw::kUiAbsXOffset) + dx);
    WriteFakeUiField<float>(*self, bw::kUiAbsYOffset, ReadFakeUiField<float>(*self, bw::kUiAbsYOffset) + dy);
    // Simulate engine MoveBy propagating parent offset to child (e.g. Start -> Credits).
    if (self->child) {
        WriteFakeUiField<float>(
            *self->child, bw::kUiAbsXOffset, ReadFakeUiField<float>(*self->child, bw::kUiAbsXOffset) + dx);
        WriteFakeUiField<float>(
            *self->child, bw::kUiAbsYOffset, ReadFakeUiField<float>(*self->child, bw::kUiAbsYOffset) + dy);
    }
}

void __fastcall FakeUiSetSize(FakeUiNode* self, void* /*edx*/, float w, float h) {
    ++self->setSizeCalls;
    self->setSizeOrder = ++self->lastOpOrder;
    self->lastW = w;
    self->lastH = h;
    WriteFakeUiField<float>(*self, bw::kUiWidthOffset, w);
    WriteFakeUiField<float>(*self, bw::kUiHeightOffset, h);
}

void TestWidescreenUiLogic() {
    static void* const kFakeVtable[6] = {
        nullptr,
        nullptr,
        nullptr,
        reinterpret_cast<void*>(&FakeUiSetPos),  // slot 3 (+0x0C)
        reinterpret_cast<void*>(&FakeUiSetSize), // slot 4 (+0x10)
        nullptr,
    };

    // 1. IsWidescreenDesignSpace checks.
    {
        bw::DesignSpace dsStock{};
        bw::ResetDesignSpace(dsStock);
        EXPECT(!bw::IsWidescreenDesignSpace(dsStock));

        bw::DesignSpace dsWide{};
        bw::UpdateDesignSpace(dsWide, 1920, 1080, bw::HudScale::Large, true);
        EXPECT(bw::IsWidescreenDesignSpace(dsWide));

        bw::DesignSpace dsTaller = dsStock;
        dsTaller.h = 720.0f;
        EXPECT(bw::IsWidescreenDesignSpace(dsTaller));

        bw::DesignSpace dsTooSmall = dsStock;
        dsTooSmall.w = 640.0f;
        dsTooSmall.h = 720.0f;
        EXPECT(!bw::IsWidescreenDesignSpace(dsTooSmall));

        bw::DesignSpace dsNan = dsWide;
        dsNan.w = std::numeric_limits<float>::quiet_NaN();
        EXPECT(!bw::IsWidescreenDesignSpace(dsNan));
    }

    // 2. VerifyRootInitCallSite checks (positive rel32, negative rel32, bad opcode, bad target).
    {
        // Forward call: retVa = 0x005E8840, target = 0x006AA680 -> rel32 = +0x000C1E40
        const uint8_t forwardCall[5] = {0xE8u, 0x40u, 0x1Eu, 0x0Cu, 0x00u};
        EXPECT(bw::VerifyRootInitCallSite(forwardCall, sizeof(forwardCall), 0x005E8840u, 0x006AA680u));
        EXPECT(!bw::VerifyRootInitCallSite(forwardCall, sizeof(forwardCall), 0x005E8840u, 0x006AA684u));
        EXPECT(!bw::VerifyRootInitCallSite(forwardCall, 4, 0x005E8840u, 0x006AA680u));
        EXPECT(!bw::VerifyRootInitCallSite(nullptr, 5, 0x005E8840u, 0x006AA680u));

        // Backward call: retVa = 0x006AA700, target = 0x006AA680 -> rel32 = -0x80 (0xFFFFFF80)
        const uint8_t backwardCall[5] = {0xE8u, 0x80u, 0xFFu, 0xFFu, 0xFFu};
        EXPECT(bw::VerifyRootInitCallSite(backwardCall, sizeof(backwardCall), 0x006AA700u, 0x006AA680u));

        // Wrong opcode (JMP E9 instead of CALL E8).
        const uint8_t jmpNotCall[5] = {0xE9u, 0x40u, 0x1Eu, 0x0Cu, 0x00u};
        EXPECT(!bw::VerifyRootInitCallSite(jmpNotCall, sizeof(jmpNotCall), 0x005E8840u, 0x006AA680u));
    }

    // 3. ClassifyRootInitReturn classifies all 5 screens and rejects unknown/zero return addresses.
    {
        const bw::ResolvedRootInitSites sites{
            0x005E8840u,
            0x006091D7u,
            0x00516162u,
            0x005FB7C3u,
            0x0053921Fu,
        };
        EXPECT(bw::ClassifyRootInitReturn(0x005E8840u, sites) == bw::RootScreenKind::Mission);
        EXPECT(bw::ClassifyRootInitReturn(0x006091D7u, sites) == bw::RootScreenKind::Start);
        EXPECT(bw::ClassifyRootInitReturn(0x00516162u, sites) == bw::RootScreenKind::Bunker);
        EXPECT(bw::ClassifyRootInitReturn(0x005FB7C3u, sites) == bw::RootScreenKind::Loading);
        EXPECT(bw::ClassifyRootInitReturn(0x0053921Fu, sites) == bw::RootScreenKind::Editor);
        EXPECT(bw::ClassifyRootInitReturn(0x00600000u, sites) == bw::RootScreenKind::Unknown);
        EXPECT(bw::ClassifyRootInitReturn(0u, sites) == bw::RootScreenKind::Unknown);
    }

    // 4. ComputeRootContainerLayout: 4:3 centering & Mission full-width across aspect ratios & scales.
    {
        bw::DesignSpace ds1080Large{};
        bw::UpdateDesignSpace(ds1080Large, 1920, 1080, bw::HudScale::Large, true); // 1067x600

        const auto missionLayout = bw::ComputeRootContainerLayout(bw::RootScreenKind::Mission, ds1080Large);
        EXPECT(missionLayout.apply);
        EXPECT(std::fabs(missionLayout.x - 0.0f) < 1e-6f);
        EXPECT(std::fabs(missionLayout.y - 0.0f) < 1e-6f);
        EXPECT(std::fabs(missionLayout.width - 1067.0f) < 1e-5f);
        EXPECT(std::fabs(missionLayout.height - 600.0f) < 1e-5f);
        EXPECT(missionLayout.resizeFadeLayer);

        for (bw::RootScreenKind kind : {
                 bw::RootScreenKind::Start,
                 bw::RootScreenKind::Bunker,
                 bw::RootScreenKind::Loading,
                 bw::RootScreenKind::Editor}) {
            const auto centered = bw::ComputeRootContainerLayout(kind, ds1080Large);
            EXPECT(centered.apply);
            EXPECT(std::fabs(centered.x - 133.5f) < 1e-5f);
            EXPECT(std::fabs(centered.y - 0.0f) < 1e-5f);
            EXPECT(std::fabs(centered.width - 800.0f) < 1e-5f);
            EXPECT(std::fabs(centered.height - 600.0f) < 1e-5f);
            EXPECT(!centered.resizeFadeLayer);
        }

        // 2560x1440 Medium -> 1280x720: centered at ((1280-800)/2, (720-600)/2) = (240, 60).
        bw::DesignSpace ds1440Med{};
        bw::UpdateDesignSpace(ds1440Med, 2560, 1440, bw::HudScale::Medium, true);
        const auto bunkerMed = bw::ComputeRootContainerLayout(bw::RootScreenKind::Bunker, ds1440Med);
        EXPECT(bunkerMed.apply);
        EXPECT(std::fabs(bunkerMed.x - 240.0f) < 1e-5f);
        EXPECT(std::fabs(bunkerMed.y - 60.0f) < 1e-5f);
        EXPECT(std::fabs(bunkerMed.width - 800.0f) < 1e-5f);
        EXPECT(std::fabs(bunkerMed.height - 600.0f) < 1e-5f);

        // 21:9 3440x1440 Large -> 1433x600: centered at (316.5, 0).
        bw::DesignSpace dsUltrawide{};
        bw::UpdateDesignSpace(dsUltrawide, 3440, 1440, bw::HudScale::Large, true);
        const auto startUw = bw::ComputeRootContainerLayout(bw::RootScreenKind::Start, dsUltrawide);
        EXPECT(startUw.apply);
        EXPECT(std::fabs(startUw.x - 316.5f) < 1e-5f);
        EXPECT(std::fabs(startUw.y - 0.0f) < 1e-5f);

        // 4:3 1024x768 -> 800x600: never mutates any root container.
        bw::DesignSpace ds43{};
        bw::UpdateDesignSpace(ds43, 1024, 768, bw::HudScale::Large, true);
        EXPECT(!bw::ComputeRootContainerLayout(bw::RootScreenKind::Mission, ds43).apply);
        EXPECT(!bw::ComputeRootContainerLayout(bw::RootScreenKind::Start, ds43).apply);
        EXPECT(!bw::ComputeRootContainerLayout(bw::RootScreenKind::Unknown, ds1440Med).apply);
    }

    // 5. ApplyRootContainerLayout virtual dispatch (+0x10 SetSize, +0x0C SetPos, +0x138 fade layer,
    //    and Start child Credits inheriting offset without double-offsetting).
    {
        bw::DesignSpace ds1440Med{};
        bw::UpdateDesignSpace(ds1440Med, 2560, 1440, bw::HudScale::Medium, true); // 1280x720

        // Mission with non-null fade layer at +0x138.
        FakeUiNode missionRoot{};
        missionRoot.vtable = kFakeVtable;
        FakeUiNode fadeLayer{};
        fadeLayer.vtable = kFakeVtable;
        WriteFakeUiField<void*>(missionRoot, bw::kRootFadeLayerOffset, &fadeLayer);

        const auto missionLayout = bw::ComputeRootContainerLayout(bw::RootScreenKind::Mission, ds1440Med);
        bw::ApplyRootContainerLayout(&missionRoot, missionLayout);
        EXPECT(missionRoot.setSizeCalls == 1);
        EXPECT(missionRoot.setPosCalls == 1);
        EXPECT(missionRoot.setSizeOrder < missionRoot.setPosOrder);
        EXPECT(std::fabs(missionRoot.lastW - 1280.0f) < 1e-5f);
        EXPECT(std::fabs(missionRoot.lastH - 720.0f) < 1e-5f);
        EXPECT(std::fabs(missionRoot.lastX - 0.0f) < 1e-5f);
        EXPECT(std::fabs(missionRoot.lastY - 0.0f) < 1e-5f);
        EXPECT(fadeLayer.setSizeCalls == 1);
        EXPECT(fadeLayer.setPosCalls == 0);
        EXPECT(std::fabs(fadeLayer.lastW - 1280.0f) < 1e-5f);
        EXPECT(std::fabs(fadeLayer.lastH - 720.0f) < 1e-5f);

        // Mission with null fade layer at +0x138 succeeds safely.
        FakeUiNode missionNoFade{};
        missionNoFade.vtable = kFakeVtable;
        bw::ApplyRootContainerLayout(&missionNoFade, missionLayout);
        EXPECT(missionNoFade.setSizeCalls == 1 && missionNoFade.setPosCalls == 1);

        // Start screen with Credits child: Start is centered once, child inherits offset once (no double offset).
        FakeUiNode startRoot{};
        startRoot.vtable = kFakeVtable;
        FakeUiNode creditsChild{};
        creditsChild.vtable = kFakeVtable;
        FakeUiNode startFade{};
        startFade.vtable = kFakeVtable;
        startRoot.child = &creditsChild;
        WriteFakeUiField<void*>(startRoot, bw::kRootFadeLayerOffset, &startFade);

        const auto startLayout = bw::ComputeRootContainerLayout(bw::RootScreenKind::Start, ds1440Med);
        bw::ApplyRootContainerLayout(&startRoot, startLayout);
        EXPECT(startRoot.setSizeCalls == 1 && startRoot.setPosCalls == 1);
        EXPECT(std::fabs(startRoot.lastW - 800.0f) < 1e-5f);
        EXPECT(std::fabs(startRoot.lastH - 600.0f) < 1e-5f);
        EXPECT(std::fabs(startRoot.lastX - 240.0f) < 1e-5f);
        EXPECT(std::fabs(startRoot.lastY - 60.0f) < 1e-5f);
        EXPECT(startFade.setSizeCalls == 0);
        EXPECT(creditsChild.setPosCalls == 0);
        EXPECT(std::fabs(ReadFakeUiField<float>(creditsChild, bw::kUiAbsXOffset) - 240.0f) < 1e-5f);
        EXPECT(std::fabs(ReadFakeUiField<float>(creditsChild, bw::kUiAbsYOffset) - 60.0f) < 1e-5f);
    }

    // 6. PrepareRootClipRect: expands HARDCODED_ROOT_CLIP+0x2F to (0, 0, dw, dh).
    {
        bw::DesignSpace dsWide{};
        bw::UpdateDesignSpace(dsWide, 1920, 1080, bw::HudScale::Large, true); // 1067x600
        bw::DesignSpace dsStock{};
        bw::ResetDesignSpace(dsStock);

        bw::UiRectF stockClip{0.0f, 0.0f, 800.0f, 600.0f};
        bw::UiRectF expanded{};
        constexpr uintptr_t kClipRet = 0x006AC61Du;

        bw::UiRectF* outMatch = bw::PrepareRootClipRect(&stockClip, kClipRet, kClipRet, dsWide, expanded);
        EXPECT(outMatch == &expanded);
        EXPECT(std::fabs(outMatch->left - 0.0f) < 1e-6f);
        EXPECT(std::fabs(outMatch->top - 0.0f) < 1e-6f);
        EXPECT(std::fabs(outMatch->right - 1067.0f) < 1e-5f);
        EXPECT(std::fabs(outMatch->bottom - 600.0f) < 1e-5f);
        // Original caller stack buffer must remain untouched.
        EXPECT(std::fabs(stockClip.right - 800.0f) < 1e-5f);

        // Wrong caller or 4:3 or null clip must pass through untouched.
        EXPECT(bw::PrepareRootClipRect(&stockClip, kClipRet + 4, kClipRet, dsWide, expanded) == &stockClip);
        EXPECT(bw::PrepareRootClipRect(&stockClip, kClipRet, kClipRet, dsStock, expanded) == &stockClip);
        EXPECT(bw::PrepareRootClipRect(nullptr, kClipRet, kClipRet, dsWide, expanded) == nullptr);
    }

    // 7. ResolveUiSetSizeArgs: Mission overlays (+0x264/+0x268) & DragLayer (+0x140).
    {
        bw::DesignSpace dsMed{};
        bw::UpdateDesignSpace(dsMed, 2560, 1440, bw::HudScale::Medium, true); // 1280x720
        bw::DesignSpace dsStock{};
        bw::ResetDesignSpace(dsStock);

        constexpr uintptr_t kRetO264 = 0x005EE812u;
        constexpr uintptr_t kRetO268 = 0x005EE859u;
        constexpr uintptr_t kRetDrag = 0x006AADFBu;

        // Both Mission overlays expand to (dw, dh).
        const auto o264 = bw::ResolveUiSetSizeArgs(nullptr, 800.0f, 600.0f, kRetO264, kRetO264, kRetO268, kRetDrag, dsMed);
        EXPECT(std::fabs(o264.x - 1280.0f) < 1e-5f && std::fabs(o264.y - 720.0f) < 1e-5f);

        const auto o268 = bw::ResolveUiSetSizeArgs(nullptr, 800.0f, 600.0f, kRetO268, kRetO264, kRetO268, kRetDrag, dsMed);
        EXPECT(std::fabs(o268.x - 1280.0f) < 1e-5f && std::fabs(o268.y - 720.0f) < 1e-5f);

        // DragLayer owned by Bunker root (800x600) takes root's +0x6C/+0x70 = (800, 600).
        FakeUiNode bunkerRoot{};
        FakeUiNode bunkerDragLayer{};
        WriteFakeUiField<float>(bunkerRoot, bw::kUiWidthOffset, 800.0f);
        WriteFakeUiField<float>(bunkerRoot, bw::kUiHeightOffset, 600.0f);
        WriteFakeUiField<void*>(bunkerRoot, bw::kRootDragLayerOffset, &bunkerDragLayer);
        WriteFakeUiField<void*>(bunkerDragLayer, bw::kUiParentOffset, &bunkerRoot);

        const auto dlBunker = bw::ResolveUiSetSizeArgs(
            &bunkerDragLayer, 800.0f, 600.0f, kRetDrag, kRetO264, kRetO268, kRetDrag, dsMed);
        EXPECT(std::fabs(dlBunker.x - 800.0f) < 1e-5f && std::fabs(dlBunker.y - 600.0f) < 1e-5f);

        // DragLayer owned by Mission root (1280x720) takes root's +0x6C/+0x70 = (1280, 720).
        FakeUiNode missionRoot{};
        FakeUiNode missionDragLayer{};
        WriteFakeUiField<float>(missionRoot, bw::kUiWidthOffset, 1280.0f);
        WriteFakeUiField<float>(missionRoot, bw::kUiHeightOffset, 720.0f);
        WriteFakeUiField<void*>(missionRoot, bw::kRootDragLayerOffset, &missionDragLayer);
        WriteFakeUiField<void*>(missionDragLayer, bw::kUiParentOffset, &missionRoot);

        const auto dlMission = bw::ResolveUiSetSizeArgs(
            &missionDragLayer, 800.0f, 600.0f, kRetDrag, kRetO264, kRetO268, kRetDrag, dsMed);
        EXPECT(std::fabs(dlMission.x - 1280.0f) < 1e-5f && std::fabs(dlMission.y - 720.0f) < 1e-5f);

        // DragLayer fallback to (dw, dh) when parent is null or root dimensions are unset (0x0).
        FakeUiNode orphanDragLayer{};
        const auto dlOrphan = bw::ResolveUiSetSizeArgs(
            &orphanDragLayer, 800.0f, 600.0f, kRetDrag, kRetO264, kRetO268, kRetDrag, dsMed);
        EXPECT(std::fabs(dlOrphan.x - 1280.0f) < 1e-5f && std::fabs(dlOrphan.y - 720.0f) < 1e-5f);

        WriteFakeUiField<float>(missionRoot, bw::kUiWidthOffset, 0.0f);
        const auto dlZeroRoot = bw::ResolveUiSetSizeArgs(
            &missionDragLayer, 800.0f, 600.0f, kRetDrag, kRetO264, kRetO268, kRetDrag, dsMed);
        EXPECT(std::fabs(dlZeroRoot.x - 1280.0f) < 1e-5f && std::fabs(dlZeroRoot.y - 720.0f) < 1e-5f);

        // Non-matching caller or 4:3 leaves original (w, h) untouched.
        const auto other = bw::ResolveUiSetSizeArgs(
            &missionDragLayer, 320.0f, 240.0f, 0x00601234u, kRetO264, kRetO268, kRetDrag, dsMed);
        EXPECT(std::fabs(other.x - 320.0f) < 1e-5f && std::fabs(other.y - 240.0f) < 1e-5f);

        const auto stockRes = bw::ResolveUiSetSizeArgs(
            &missionDragLayer, 800.0f, 600.0f, kRetO264, kRetO264, kRetO268, kRetDrag, dsStock);
        EXPECT(std::fabs(stockRes.x - 800.0f) < 1e-5f && std::fabs(stockRes.y - 600.0f) < 1e-5f);
    }

    // 8. AdjustDragItemSetPos: both DRAG_INIT_SETPOS+0x27 and DRAG_MOVE_SETPOS+0x27 paths.
    {
        bw::DesignSpace dsMed{};
        bw::UpdateDesignSpace(dsMed, 2560, 1440, bw::HudScale::Medium, true); // 1280x720
        bw::DesignSpace dsStock{};
        bw::ResetDesignSpace(dsStock);

        constexpr uintptr_t kRetDragInit = 0x006AAED4u;
        constexpr uintptr_t kRetDragMove = 0x006AAC41u;

        FakeUiNode root{};
        FakeUiNode dragLayer{};
        FakeUiNode item{};
        FakeUiNode otherItem{};

        WriteFakeUiField<void*>(item, bw::kUiParentOffset, &dragLayer);
        WriteFakeUiField<void*>(dragLayer, bw::kUiParentOffset, &root);
        WriteFakeUiField<void*>(root, bw::kRootDragLayerOffset, &dragLayer);
        WriteFakeUiField<void*>(root, bw::kRootDraggedItemOffset, &item);
        WriteFakeUiField<float>(dragLayer, bw::kUiAbsXOffset, 240.0f);
        WriteFakeUiField<float>(dragLayer, bw::kUiAbsYOffset, 60.0f);

        // BeginDrag path subtracts (240, 60).
        float x1 = 500.0f;
        float y1 = 310.0f;
        EXPECT(bw::AdjustDragItemSetPos(&item, x1, y1, kRetDragInit, kRetDragInit, kRetDragMove, dsMed));
        EXPECT(std::fabs(x1 - 260.0f) < 1e-5f);
        EXPECT(std::fabs(y1 - 250.0f) < 1e-5f);

        // MouseMove path subtracts (240, 60).
        float x2 = 415.5f;
        float y2 = 180.25f;
        EXPECT(bw::AdjustDragItemSetPos(&item, x2, y2, kRetDragMove, kRetDragInit, kRetDragMove, dsMed));
        EXPECT(std::fabs(x2 - 175.5f) < 1e-5f);
        EXPECT(std::fabs(y2 - 120.25f) < 1e-5f);

        // Mission drag layer at origin (0, 0): returns true and subtracts 0.
        WriteFakeUiField<float>(dragLayer, bw::kUiAbsXOffset, 0.0f);
        WriteFakeUiField<float>(dragLayer, bw::kUiAbsYOffset, 0.0f);
        float mx = 300.0f;
        float my = 200.0f;
        EXPECT(bw::AdjustDragItemSetPos(&item, mx, my, kRetDragMove, kRetDragInit, kRetDragMove, dsMed));
        EXPECT(std::fabs(mx - 300.0f) < 1e-5f && std::fabs(my - 200.0f) < 1e-5f);

        // Restore non-zero origin and verify every link-validation guard rejects mismatches.
        WriteFakeUiField<float>(dragLayer, bw::kUiAbsXOffset, 133.5f);
        WriteFakeUiField<float>(dragLayer, bw::kUiAbsYOffset, 12.0f);

        // Wrong return address.
        float gx = 400.0f, gy = 300.0f;
        EXPECT(!bw::AdjustDragItemSetPos(&item, gx, gy, 0x006A9999u, kRetDragInit, kRetDragMove, dsMed));
        EXPECT(std::fabs(gx - 400.0f) < 1e-5f && std::fabs(gy - 300.0f) < 1e-5f);

        // 4:3 DesignSpace.
        EXPECT(!bw::AdjustDragItemSetPos(&item, gx, gy, kRetDragInit, kRetDragInit, kRetDragMove, dsStock));
        EXPECT(std::fabs(gx - 400.0f) < 1e-5f && std::fabs(gy - 300.0f) < 1e-5f);

        // root+0x11C != item.
        WriteFakeUiField<void*>(root, bw::kRootDraggedItemOffset, &otherItem);
        EXPECT(!bw::AdjustDragItemSetPos(&item, gx, gy, kRetDragInit, kRetDragInit, kRetDragMove, dsMed));
        EXPECT(std::fabs(gx - 400.0f) < 1e-5f && std::fabs(gy - 300.0f) < 1e-5f);
        WriteFakeUiField<void*>(root, bw::kRootDraggedItemOffset, &item);

        // root+0x140 != layer.
        WriteFakeUiField<void*>(root, bw::kRootDragLayerOffset, &otherItem);
        EXPECT(!bw::AdjustDragItemSetPos(&item, gx, gy, kRetDragMove, kRetDragInit, kRetDragMove, dsMed));
        EXPECT(std::fabs(gx - 400.0f) < 1e-5f && std::fabs(gy - 300.0f) < 1e-5f);
        WriteFakeUiField<void*>(root, bw::kRootDragLayerOffset, &dragLayer);

        // Null root (layer+0x40 == nullptr).
        WriteFakeUiField<void*>(dragLayer, bw::kUiParentOffset, nullptr);
        EXPECT(!bw::AdjustDragItemSetPos(&item, gx, gy, kRetDragMove, kRetDragInit, kRetDragMove, dsMed));
        WriteFakeUiField<void*>(dragLayer, bw::kUiParentOffset, &root);

        // Null layer (item+0x40 == nullptr) or null item.
        WriteFakeUiField<void*>(item, bw::kUiParentOffset, nullptr);
        EXPECT(!bw::AdjustDragItemSetPos(&item, gx, gy, kRetDragInit, kRetDragInit, kRetDragMove, dsMed));
        EXPECT(!bw::AdjustDragItemSetPos(nullptr, gx, gy, kRetDragInit, kRetDragInit, kRetDragMove, dsMed));
    }

    // 9. AdjustMovieStripeOutSetPos: replaces hardcoded 600.0f with ds.h for MovieStripeOut return site.
    {
        bw::DesignSpace dsSmall{};
        bw::UpdateDesignSpace(dsSmall, 3840, 2160, bw::HudScale::Small, true); // 1600x900
        bw::DesignSpace dsStock{};
        bw::ResetDesignSpace(dsStock);

        constexpr uintptr_t kRetMovieOut = 0x004E33B2u;
        float y = 600.0f;
        EXPECT(bw::AdjustMovieStripeOutSetPos(y, kRetMovieOut, kRetMovieOut, dsSmall));
        EXPECT(std::fabs(y - 900.0f) < 1e-5f);

        // Non-matching caller or 4:3 leaves y untouched.
        float y2 = 600.0f;
        EXPECT(!bw::AdjustMovieStripeOutSetPos(y2, kRetMovieOut + 4u, kRetMovieOut, dsSmall));
        EXPECT(std::fabs(y2 - 600.0f) < 1e-5f);
        EXPECT(!bw::AdjustMovieStripeOutSetPos(y2, kRetMovieOut, kRetMovieOut, dsStock));
        EXPECT(std::fabs(y2 - 600.0f) < 1e-5f);
    }

    // 10. ComputeSlideAnimStartPos & RebaseSlideAnimToParentBounds (cutscene bars & Mission panels).
    {
        bw::UiVec2 start{};
        // Mode 1 (from right), Mode 3 (from bottom), Mode 5 (out to bottom) on 1600x900 Mission root.
        EXPECT(bw::ComputeSlideAnimStartPos(1u, 1200.0f, 50.0f, 300.0f, 100.0f, 1600.0f, 900.0f, start));
        EXPECT(std::fabs(start.x - 1600.0f) < 1e-5f && std::fabs(start.y - 50.0f) < 1e-5f);

        EXPECT(bw::ComputeSlideAnimStartPos(3u, 0.0f, 840.0f, 1600.0f, 60.0f, 1600.0f, 900.0f, start));
        EXPECT(std::fabs(start.x - 0.0f) < 1e-5f && std::fabs(start.y - 900.0f) < 1e-5f);

        EXPECT(bw::ComputeSlideAnimStartPos(5u, 0.0f, 900.0f, 1600.0f, 60.0f, 1600.0f, 900.0f, start));
        EXPECT(std::fabs(start.x - 0.0f) < 1e-5f && std::fabs(start.y - 840.0f) < 1e-5f);

        // Modes 0, 2, 4 and stock 800x600 container are untouched.
        EXPECT(!bw::ComputeSlideAnimStartPos(0u, 0.0f, 0.0f, 100.0f, 60.0f, 1600.0f, 900.0f, start));
        EXPECT(!bw::ComputeSlideAnimStartPos(2u, 0.0f, 0.0f, 1600.0f, 60.0f, 1600.0f, 900.0f, start));
        EXPECT(!bw::ComputeSlideAnimStartPos(4u, 0.0f, -60.0f, 1600.0f, 60.0f, 1600.0f, 900.0f, start));
        EXPECT(!bw::ComputeSlideAnimStartPos(3u, 0.0f, 540.0f, 800.0f, 60.0f, 800.0f, 600.0f, start));

        // End-to-end RebaseSlideAnimToParentBounds for MovieStripeIn (mode 3, 250ms) and Out (mode 5, 250ms).
        FakeUiNode missionRoot{};
        missionRoot.vtable = kFakeVtable;
        WriteFakeUiField<float>(missionRoot, bw::kUiWidthOffset, 1600.0f);
        WriteFakeUiField<float>(missionRoot, bw::kUiHeightOffset, 900.0f);

        FakeUiNode movieCut2{};
        movieCut2.vtable = kFakeVtable;
        WriteFakeUiField<void*>(movieCut2, bw::kUiParentOffset, &missionRoot);
        WriteFakeUiField<float>(movieCut2, bw::kUiWidthOffset, 1600.0f);
        WriteFakeUiField<float>(movieCut2, bw::kUiHeightOffset, 60.0f);

        // Simulate state right after orig StartSlideAnim(mode=3, 250ms) for target (0, 840):
        // orig put it at (0, 600) with remaining=250.
        WriteFakeUiField<int32_t>(movieCut2, bw::kUiAnimRemainingMsOffset, 250);
        WriteFakeUiField<float>(movieCut2, bw::kUiAnimTargetXOffset, 0.0f);
        WriteFakeUiField<float>(movieCut2, bw::kUiAnimTargetYOffset, 840.0f);
        WriteFakeUiField<float>(movieCut2, bw::kUiLocalXOffset, 0.0f);
        WriteFakeUiField<float>(movieCut2, bw::kUiLocalYOffset, 600.0f);

        EXPECT(bw::RebaseSlideAnimToParentBounds(&movieCut2, 3u, 250u, 0));
        EXPECT(movieCut2.setPosCalls == 1);
        EXPECT(std::fabs(movieCut2.lastX - 0.0f) < 1e-5f);
        EXPECT(std::fabs(movieCut2.lastY - 900.0f) < 1e-5f);
        EXPECT(std::fabs(ReadFakeUiField<float>(movieCut2, bw::kUiAnimVelXOffset) - 0.0f) < 1e-6f);
        EXPECT(std::fabs(ReadFakeUiField<float>(movieCut2, bw::kUiAnimVelYOffset) - (-60.0f / 250.0f)) < 1e-6f);

        // Simulate MovieStripeOut (mode=5, 250ms) for target (0, 900):
        WriteFakeUiField<int32_t>(movieCut2, bw::kUiAnimRemainingMsOffset, 250);
        WriteFakeUiField<float>(movieCut2, bw::kUiAnimTargetYOffset, 900.0f);
        WriteFakeUiField<float>(movieCut2, bw::kUiLocalYOffset, 540.0f);
        EXPECT(bw::RebaseSlideAnimToParentBounds(&movieCut2, 5u, 250u, 0));
        EXPECT(std::fabs(movieCut2.lastY - 840.0f) < 1e-5f);
        EXPECT(std::fabs(ReadFakeUiField<float>(movieCut2, bw::kUiAnimVelYOffset) - (60.0f / 250.0f)) < 1e-6f);

        // Guard: already animating (remainingBefore > 0) or centered 4:3 Bunker root (800x600) is no-op.
        EXPECT(!bw::RebaseSlideAnimToParentBounds(&movieCut2, 3u, 250u, 100));
        WriteFakeUiField<float>(missionRoot, bw::kUiWidthOffset, 800.0f);
        WriteFakeUiField<float>(missionRoot, bw::kUiHeightOffset, 600.0f);
        EXPECT(!bw::RebaseSlideAnimToParentBounds(&movieCut2, 3u, 250u, 0));
    }

    // 11. Config toggle: WidescreenHud=0 installs nothing.
    bw::Config disabledCfg{};
    disabledCfg.widescreenHud = false;
    EXPECT(!bw::InstallWidescreenUiPatch(disabledCfg));
}

void TestWidescreenLayoutLogic() {
    // 1. Verify runtime LayoutRecord binary layout (0x30 bytes, L,R,T,B field order).
    {
        bw::LayoutRecord rec{};
        rec.vtable = reinterpret_cast<void*>(0x007D0001u);
        rec.left = 10.0f;
        rec.right = 110.0f;
        rec.top = 20.0f;
        rec.bottom = 70.0f;
        rec.stringData = 0x11111111u;
        rec.name = "LAY_MISSION_MINIMAP";
        rec.nameLength = 19u;
        rec.stringAux = 31u;
        rec.id = 21u;
        rec.resource = 7u;
        rec.auxiliary = 9u;

        const auto* raw = reinterpret_cast<const uint8_t*>(&rec);
        auto readF32 = [&](size_t off) -> float {
            float v = 0.0f;
            std::memcpy(&v, raw + off, sizeof(v));
            return v;
        };
        auto readU32 = [&](size_t off) -> uint32_t {
            uint32_t v = 0;
            std::memcpy(&v, raw + off, sizeof(v));
            return v;
        };

        EXPECT(sizeof(bw::LayoutRecord) == 0x30u);
        EXPECT(std::fabs(readF32(0x04u) - 10.0f) < 1e-6f);  // left
        EXPECT(std::fabs(readF32(0x08u) - 110.0f) < 1e-6f); // right (BEFORE top!)
        EXPECT(std::fabs(readF32(0x0Cu) - 20.0f) < 1e-6f);  // top
        EXPECT(std::fabs(readF32(0x10u) - 70.0f) < 1e-6f);  // bottom
        EXPECT(readU32(0x1Cu) == 19u);                      // nameLength
        EXPECT(readU32(0x24u) == 21u);                      // id
    }

    // 2. Verify complete 42-element rule table: exact names, uniqueness, and expected categories.
    struct ExpectedRuleSpec {
        const char* name;
        bw::MissionLayoutRule rule;
    };
    static constexpr ExpectedRuleSpec kExpected42[] = {
        // TL (5)
        {"LAY_MISSION_MINIMAP", bw::MissionLayoutRule::TopLeft},
        {"LAY_MISSION_TIMEBOMBPANEL", bw::MissionLayoutRule::TopLeft},
        {"LAY_MISSION_RADIOBOMBPANEL", bw::MissionLayoutRule::TopLeft},
        {"LAY_MISSION_KAMERAMODE", bw::MissionLayoutRule::TopLeft},
        {"LAY_MISSION_TIMEPANEL", bw::MissionLayoutRule::TopLeft},
        // TR (3)
        {"LAY_MISSION_CHATEMPFANGEN", bw::MissionLayoutRule::TopRight},
        {"LAY_MISSION_REPLAYTIME", bw::MissionLayoutRule::TopRight},
        {"LAY_MISSION_DIALOG_POS1", bw::MissionLayoutRule::TopRight},
        // TC (2)
        {"LAY_MISSION_DIALOG_POS2", bw::MissionLayoutRule::TopCenter},
        {"LAY_MISSION_PAUSEMODUS", bw::MissionLayoutRule::TopCenter},
        // BL (9)
        {"LAY_MISSION_INVENTORYPANEL", bw::MissionLayoutRule::BottomLeft},
        {"LAY_MISSION_SELECTION_SOLDIER", bw::MissionLayoutRule::BottomLeft},
        {"LAY_MISSION_SELECTION_UNIT", bw::MissionLayoutRule::BottomLeft},
        {"LAY_MISSION_LUFTSCHLAGPANEL", bw::MissionLayoutRule::BottomLeft},
        {"LAY_MISSION_LUFTSCHLAGBUTTONFELD", bw::MissionLayoutRule::BottomLeft},
        {"LAY_MISSION_SELECTION_INFO_SOLDIER", bw::MissionLayoutRule::BottomLeft},
        {"LAY_MISSION_SELECTION_UNBORNKNIGHT", bw::MissionLayoutRule::BottomLeft},
        {"LAY_MISSION_INVENTORYPANEL_UNBORNKNIGHT", bw::MissionLayoutRule::BottomLeft},
        {"LAY_MISSION_BOXINFO", bw::MissionLayoutRule::BottomLeft},
        // BC (1)
        {"LAY_MISSION_QUICKSELECTION", bw::MissionLayoutRule::BottomCenter},
        // BR (1)
        {"LAY_MISSION_MISSIONSNAME", bw::MissionLayoutRule::BottomRight},
        // RC (1)
        {"LAY_MISSION_VIDEOPANEL", bw::MissionLayoutRule::RightCenter},
        // C (14, including exact retail spelling LAY_MISSION_MISSIONTARGEST)
        {"LAY_MISSION_FILEDIALOG", bw::MissionLayoutRule::Center},
        {"LAY_MISSION_OPTIONS", bw::MissionLayoutRule::Center},
        {"LAY_MISSION_EXIT", bw::MissionLayoutRule::Center},
        {"LAY_MISSION_SECURITY", bw::MissionLayoutRule::Center},
        {"LAY_MISSION_KEYHELP", bw::MissionLayoutRule::Center},
        {"LAY_MISSION_TRACKLIST", bw::MissionLayoutRule::Center},
        {"LAY_MISSION_PAUSE", bw::MissionLayoutRule::Center},
        {"LAY_MISSION_MISSIONTARGEST", bw::MissionLayoutRule::Center},
        {"LAY_MISSION_OPTIONSKEYHELP", bw::MissionLayoutRule::Center},
        {"LAY_MISSION_MISSIONCOMPLETE", bw::MissionLayoutRule::Center},
        {"LAY_MISSION_MISSIONFAILED", bw::MissionLayoutRule::Center},
        {"LAY_MISSION_DIALOGHISTORY", bw::MissionLayoutRule::Center},
        {"LAY_MISSION_MULTIPLAYER_WAITING", bw::MissionLayoutRule::Center},
        {"LAY_MISSION_ICONHELP", bw::MissionLayoutRule::Center},
        // Untouched dynamic popups (2)
        {"LAY_MISSION_KONTEXTMENUE", bw::MissionLayoutRule::Untouched},
        {"LAY_MISSION_ATTACKCONTEXT", bw::MissionLayoutRule::Untouched},
        // Special stretch rules (4)
        {"LAY_MISSION_MOVIECUT1", bw::MissionLayoutRule::StretchTopBar},
        {"LAY_MISSION_MOVIECUT2", bw::MissionLayoutRule::StretchBottomBar},
        {"LAY_MISSION_CHATSENDEN", bw::MissionLayoutRule::StretchBottomBar},
        {"LAY_MISSION_MULTIPLAYER_STATISTIK", bw::MissionLayoutRule::StretchRightColumn},
    };
    static_assert(sizeof(kExpected42) / sizeof(kExpected42[0]) == 42u, "Expected 42 mission layout rules");

    const auto rules = bw::GetMissionLayoutRules();
    EXPECT(rules.size() == 42u);
    {
        std::map<std::string_view, bw::MissionLayoutRule> seen;
        for (const auto& entry : rules) {
            EXPECT(!entry.name.empty());
            EXPECT(seen.emplace(entry.name, entry.rule).second);
        }
        EXPECT(seen.size() == 42u);
        for (const auto& exp : kExpected42) {
            const auto found = bw::LookupMissionLayoutRule(exp.name);
            EXPECT(found.has_value() && *found == exp.rule);
        }
        // Misspelled target or unknown names must NOT match.
        EXPECT(!bw::LookupMissionLayoutRule("LAY_MISSION_MISSIONTARGETS").has_value());
        EXPECT(!bw::LookupMissionLayoutRule("lay_mission_minimap").has_value());
        EXPECT(!bw::LookupMissionLayoutRule("").has_value());
        EXPECT(!bw::LookupMissionLayoutRule("LAY_OTHER_PANEL").has_value());
    }

    // 3. Verify all 42 elements across 4:3 (800x600), 16:9 (1067x600), 21:9 (1400x600), and Medium (1280x720).
    bw::DesignSpace ds43{};
    bw::UpdateDesignSpace(ds43, 1024, 768, bw::HudScale::Large, true);
    EXPECT(std::fabs(ds43.w - 800.0f) < 1e-5f && std::fabs(ds43.h - 600.0f) < 1e-5f);

    bw::DesignSpace ds169{};
    bw::UpdateDesignSpace(ds169, 1920, 1080, bw::HudScale::Large, true);
    EXPECT(std::fabs(ds169.w - 1067.0f) < 1e-5f && std::fabs(ds169.h - 600.0f) < 1e-5f);

    bw::DesignSpace ds219{};
    bw::UpdateDesignSpace(ds219, 2520, 1080, bw::HudScale::Large, true);
    EXPECT(std::fabs(ds219.w - 1400.0f) < 1e-5f && std::fabs(ds219.h - 600.0f) < 1e-5f);

    bw::DesignSpace dsMed{};
    bw::UpdateDesignSpace(dsMed, 1920, 1080, bw::HudScale::Medium, true);
    EXPECT(std::fabs(dsMed.w - 1280.0f) < 1e-5f && std::fabs(dsMed.h - 720.0f) < 1e-5f);

    struct AspectCase {
        float dw;
        float dh;
        size_t expectedModifiedCount;
    };
    const AspectCase cases[] = {
        {ds43.w, ds43.h, 0u},      // 800x600: exact no-op on all 42
        {ds169.w, ds169.h, 26u},   // 1067x600 (dy=0): TL(5)+Untouched(2)+BL(9)=16 unchanged -> 26 modified
        {ds219.w, ds219.h, 26u},   // 1400x600 (dy=0): same 26 modified
        {dsMed.w, dsMed.h, 35u},   // 1280x720 (dx=480,dy=120): TL(5)+Untouched(2)=7 unchanged -> 35 modified
    };

    for (const AspectCase& ac : cases) {
        const float dx = ac.dw - 800.0f;
        const float dy = ac.dh - 600.0f;
        size_t modifiedCount = 0;

        for (const auto& exp : kExpected42) {
            bw::LayoutRecord rec{};
            rec.left = 100.0f;
            rec.right = 300.0f;
            rec.top = 50.0f;
            rec.bottom = 150.0f;
            rec.name = exp.name;
            rec.nameLength = static_cast<uint32_t>(std::strlen(exp.name));
            rec.id = 21u; // intentionally identical ID across all records

            const bool modified = bw::ReflowMissionLayoutRecord(rec, exp.name, ac.dw, ac.dh);
            if (modified) {
                ++modifiedCount;
            }

            float expL = 100.0f;
            float expR = 300.0f;
            float expT = 50.0f;
            float expB = 150.0f;

            if (ac.dw > 800.0f || ac.dh > 600.0f) {
                switch (exp.rule) {
                    case bw::MissionLayoutRule::TopLeft:
                    case bw::MissionLayoutRule::Untouched:
                        break;
                    case bw::MissionLayoutRule::TopRight:
                        expL += dx;
                        expR += dx;
                        break;
                    case bw::MissionLayoutRule::TopCenter:
                        expL += dx * 0.5f;
                        expR += dx * 0.5f;
                        break;
                    case bw::MissionLayoutRule::BottomLeft:
                        expT += dy;
                        expB += dy;
                        break;
                    case bw::MissionLayoutRule::BottomCenter:
                        expL += dx * 0.5f;
                        expR += dx * 0.5f;
                        expT += dy;
                        expB += dy;
                        break;
                    case bw::MissionLayoutRule::BottomRight:
                        expL += dx;
                        expR += dx;
                        expT += dy;
                        expB += dy;
                        break;
                    case bw::MissionLayoutRule::RightCenter:
                        expL += dx;
                        expR += dx;
                        expT += dy * 0.5f;
                        expB += dy * 0.5f;
                        break;
                    case bw::MissionLayoutRule::Center:
                        expL += dx * 0.5f;
                        expR += dx * 0.5f;
                        expT += dy * 0.5f;
                        expB += dy * 0.5f;
                        break;
                    case bw::MissionLayoutRule::StretchTopBar:
                        expR += dx;
                        break;
                    case bw::MissionLayoutRule::StretchBottomBar:
                        expR += dx;
                        expT += dy;
                        expB += dy;
                        break;
                    case bw::MissionLayoutRule::StretchRightColumn:
                        expL += dx;
                        expR += dx;
                        expB += dy;
                        break;
                }
            }

            EXPECT(std::fabs(rec.left - expL) < 1e-5f);
            EXPECT(std::fabs(rec.right - expR) < 1e-5f);
            EXPECT(std::fabs(rec.top - expT) < 1e-5f);
            EXPECT(std::fabs(rec.bottom - expB) < 1e-5f);
        }

        EXPECT(modifiedCount == ac.expectedModifiedCount);
    }

    // 4. Synthetic Layout object test: duplicate numeric IDs (21, 28, 30, 31, 37, 41),
    // non-null-terminated string buffers sliced strictly by +0x1C nameLength, and unknown/null names.
    {
        // Deliberately non-null-terminated packed buffer with trailing junk characters.
        const char packed[] =
            "LAY_MISSION_MINIMAPXXX"
            "LAY_MISSION_MISSIONSNAMEYYY"
            "LAY_MISSION_MISSIONTARGESTZZZ"
            "LAY_MISSION_KONTEXTMENUEQQQ"
            "LAY_MISSION_ATTACKCONTEXTRRR"
            "LAY_MISSION_MOVIECUT1SSS"
            "LAY_MISSION_MOVIECUT2TTT"
            "LAY_MISSION_CHATSENDENUUU"
            "LAY_MISSION_MULTIPLAYER_STATISTIKVVV";

        std::vector<bw::LayoutRecord> records(11);
        auto initRec = [&](size_t idx, const char* ptr, uint32_t len, uint32_t dupId) {
            records[idx].left = 10.0f;
            records[idx].right = 210.0f;
            records[idx].top = 20.0f;
            records[idx].bottom = 120.0f;
            records[idx].name = ptr;
            records[idx].nameLength = len;
            records[idx].id = dupId;
        };

        size_t off = 0;
        initRec(0, packed + off, 19u, 21u); off += 22u; // LAY_MISSION_MINIMAP (TL, id=21)
        initRec(1, packed + off, 24u, 21u); off += 27u; // LAY_MISSION_MISSIONSNAME (BR, duplicate id=21!)
        initRec(2, packed + off, 26u, 28u); off += 29u; // LAY_MISSION_MISSIONTARGEST (C, id=28)
        initRec(3, packed + off, 24u, 28u); off += 27u; // LAY_MISSION_KONTEXTMENUE (Untouched, id=28)
        initRec(4, packed + off, 25u, 30u); off += 28u; // LAY_MISSION_ATTACKCONTEXT (Untouched, id=30)
        initRec(5, packed + off, 21u, 30u); off += 24u; // LAY_MISSION_MOVIECUT1 (StretchTopBar, id=30)
        initRec(6, packed + off, 21u, 31u); off += 24u; // LAY_MISSION_MOVIECUT2 (StretchBottomBar, id=31)
        initRec(7, packed + off, 22u, 37u); off += 25u; // LAY_MISSION_CHATSENDEN (StretchBottomBar, id=37)
        initRec(8, packed + off, 33u, 41u);             // LAY_MISSION_MULTIPLAYER_STATISTIK (StretchRightColumn, id=41)
        initRec(9, nullptr, 10u, 41u);                  // null name -> safely skipped
        initRec(10, "LAY_UNKNOWN_PANEL", 17u, 41u);     // unknown name -> safely skipped

        alignas(16) uint8_t fakeLayout[0x20]{};
        bw::LayoutRecord* beginPtr = records.data();
        bw::LayoutRecord* endPtr = records.data() + records.size();
        std::memcpy(fakeLayout + bw::kLayoutRecordsBeginOffset, &beginPtr, sizeof(beginPtr));
        std::memcpy(fakeLayout + bw::kLayoutRecordsEndOffset, &endPtr, sizeof(endPtr));

        // At 800x600: exact no-op (zero records mutated, validSpan=true, totalRecords=11).
        const auto noopStats = bw::ReflowMissionLayoutObject(fakeLayout, 800.0f, 600.0f);
        EXPECT(noopStats.validSpan);
        EXPECT(noopStats.totalRecords == 11u);
        EXPECT(noopStats.matchedRecords == 0u);
        EXPECT(noopStats.modifiedRecords == 0u);
        for (const auto& r : records) {
            EXPECT(std::fabs(r.left - 10.0f) < 1e-6f);
            EXPECT(std::fabs(r.right - 210.0f) < 1e-6f);
            EXPECT(std::fabs(r.top - 20.0f) < 1e-6f);
            EXPECT(std::fabs(r.bottom - 120.0f) < 1e-6f);
        }

        // At 1280x720 (dx = 480, dy = 120):
        const auto stats = bw::ReflowMissionLayoutObject(fakeLayout, 1280.0f, 720.0f);
        EXPECT(stats.validSpan);
        EXPECT(stats.totalRecords == 11u);
        EXPECT(stats.matchedRecords == 9u);
        EXPECT(stats.modifiedRecords == 6u); // MINIMAP, KONTEXTMENUE, ATTACKCONTEXT untouched
        EXPECT(stats.unknownRecords == 2u);

        // [0] MINIMAP (TL): unchanged
        EXPECT(std::fabs(records[0].left - 10.0f) < 1e-5f && std::fabs(records[0].right - 210.0f) < 1e-5f);
        EXPECT(std::fabs(records[0].top - 20.0f) < 1e-5f && std::fabs(records[0].bottom - 120.0f) < 1e-5f);
        // [1] MISSIONSNAME (BR, same id=21): +480 X, +120 Y
        EXPECT(std::fabs(records[1].left - 490.0f) < 1e-5f && std::fabs(records[1].right - 690.0f) < 1e-5f);
        EXPECT(std::fabs(records[1].top - 140.0f) < 1e-5f && std::fabs(records[1].bottom - 240.0f) < 1e-5f);
        // [2] MISSIONTARGEST (C): +240 X, +60 Y
        EXPECT(std::fabs(records[2].left - 250.0f) < 1e-5f && std::fabs(records[2].right - 450.0f) < 1e-5f);
        EXPECT(std::fabs(records[2].top - 80.0f) < 1e-5f && std::fabs(records[2].bottom - 180.0f) < 1e-5f);
        // [3] KONTEXTMENUE & [4] ATTACKCONTEXT: untouched
        for (size_t idx : {3u, 4u}) {
            EXPECT(std::fabs(records[idx].left - 10.0f) < 1e-5f && std::fabs(records[idx].right - 210.0f) < 1e-5f);
            EXPECT(std::fabs(records[idx].top - 20.0f) < 1e-5f && std::fabs(records[idx].bottom - 120.0f) < 1e-5f);
        }
        // [5] MOVIECUT1: right += 480 only
        EXPECT(std::fabs(records[5].left - 10.0f) < 1e-5f && std::fabs(records[5].right - 690.0f) < 1e-5f);
        EXPECT(std::fabs(records[5].top - 20.0f) < 1e-5f && std::fabs(records[5].bottom - 120.0f) < 1e-5f);
        // [6] MOVIECUT2 & [7] CHATSENDEN: right += 480, top += 120, bottom += 120
        for (size_t idx : {6u, 7u}) {
            EXPECT(std::fabs(records[idx].left - 10.0f) < 1e-5f && std::fabs(records[idx].right - 690.0f) < 1e-5f);
            EXPECT(std::fabs(records[idx].top - 140.0f) < 1e-5f && std::fabs(records[idx].bottom - 240.0f) < 1e-5f);
        }
        // [8] MULTIPLAYER_STATISTIK: left += 480, right += 480, bottom += 120 (top unchanged)
        EXPECT(std::fabs(records[8].left - 490.0f) < 1e-5f && std::fabs(records[8].right - 690.0f) < 1e-5f);
        EXPECT(std::fabs(records[8].top - 20.0f) < 1e-5f && std::fabs(records[8].bottom - 240.0f) < 1e-5f);
        // [9] null name & [10] unknown name: unchanged
        for (size_t idx : {9u, 10u}) {
            EXPECT(std::fabs(records[idx].left - 10.0f) < 1e-5f && std::fabs(records[idx].right - 210.0f) < 1e-5f);
            EXPECT(std::fabs(records[idx].top - 20.0f) < 1e-5f && std::fabs(records[idx].bottom - 120.0f) < 1e-5f);
        }
    }

    // 5. Span validation, invalid dimensions, hook scoping predicate, and E8 target decoder.
    {
        bw::LayoutRecord arr[2]{};
        size_t count = 99;
        EXPECT(bw::ValidateLayoutRecordSpan(&arr[0], &arr[2], count) && count == 2u);
        EXPECT(bw::ValidateLayoutRecordSpan(&arr[0], &arr[0], count) && count == 0u);
        EXPECT(!bw::ValidateLayoutRecordSpan(nullptr, &arr[2], count));
        EXPECT(!bw::ValidateLayoutRecordSpan(&arr[0], nullptr, count));
        EXPECT(!bw::ValidateLayoutRecordSpan(&arr[2], &arr[0], count));

        // Misaligned end pointer (not a multiple of 0x30 bytes).
        const auto* misalignedEnd = reinterpret_cast<const bw::LayoutRecord*>(
            reinterpret_cast<const uint8_t*>(&arr[0]) + 4u);
        EXPECT(!bw::ValidateLayoutRecordSpan(&arr[0], misalignedEnd, count));

        // Misaligned begin pointer (even when end - begin == 0x30 bytes) must be rejected (f2).
        alignas(bw::LayoutRecord) uint8_t rawSpanBuf[sizeof(bw::LayoutRecord) * 2u + alignof(bw::LayoutRecord)]{};
        for (size_t misalign = 1u; misalign < alignof(bw::LayoutRecord); ++misalign) {
            auto* unalignedBegin = reinterpret_cast<bw::LayoutRecord*>(rawSpanBuf + misalign);
            auto* unalignedEnd = reinterpret_cast<bw::LayoutRecord*>(rawSpanBuf + misalign + sizeof(bw::LayoutRecord));
            count = 77u;
            EXPECT(!bw::ValidateLayoutRecordSpan(unalignedBegin, unalignedEnd, count));
            EXPECT(count == 0u);
            EXPECT(!bw::ReflowMissionLayoutRecords(unalignedBegin, unalignedEnd, 1280.0f, 720.0f).validSpan);
        }

        // Excessive count above defensive cap.
        const auto* hugeEnd = reinterpret_cast<const bw::LayoutRecord*>(
            reinterpret_cast<uintptr_t>(&arr[0]) + (bw::kMaxLayoutRecordCount + 1u) * sizeof(bw::LayoutRecord));
        EXPECT(!bw::ValidateLayoutRecordSpan(&arr[0], hugeEnd, count));

        // Null layout object fails safely.
        EXPECT(!bw::ReflowMissionLayoutObject(nullptr, 1067.0f, 600.0f).validSpan);

        // Non-finite / sub-stock dimensions are strict no-ops.
        bw::LayoutRecord rec{};
        rec.left = 10.0f;
        rec.right = 50.0f;
        rec.top = 20.0f;
        rec.bottom = 60.0f;
        EXPECT(!bw::ReflowMissionLayoutRecord(rec, "LAY_MISSION_MISSIONSNAME", 640.0f, 480.0f));
        EXPECT(!bw::ReflowMissionLayoutRecord(rec, "LAY_MISSION_MISSIONSNAME", 800.0f, 599.0f));
        EXPECT(!bw::ReflowMissionLayoutRecord(
            rec, "LAY_MISSION_MISSIONSNAME", std::numeric_limits<float>::quiet_NaN(), 600.0f));
        EXPECT(!bw::ReflowMissionLayoutRecord(
            rec, "LAY_MISSION_MISSIONSNAME", 1067.0f, std::numeric_limits<float>::infinity()));
        EXPECT(std::fabs(rec.left - 10.0f) < 1e-6f && std::fabs(rec.bottom - 60.0f) < 1e-6f);

        // Hook return-address and HRESULT scoping.
        int dummyLayout = 0;
        constexpr uintptr_t kExpectedRet = 0x005FAE19u;
        EXPECT(bw::ShouldReflowLayoutLoad(S_OK, kExpectedRet, kExpectedRet, &dummyLayout));
        EXPECT(bw::ShouldReflowLayoutLoad(S_FALSE, kExpectedRet, kExpectedRet, &dummyLayout));
        EXPECT(!bw::ShouldReflowLayoutLoad(E_FAIL, kExpectedRet, kExpectedRet, &dummyLayout));
        EXPECT(!bw::ShouldReflowLayoutLoad(S_OK, kExpectedRet + 4u, kExpectedRet, &dummyLayout));
        EXPECT(!bw::ShouldReflowLayoutLoad(S_OK, 0u, kExpectedRet, &dummyLayout));
        EXPECT(!bw::ShouldReflowLayoutLoad(S_OK, kExpectedRet, 0u, &dummyLayout));
        EXPECT(!bw::ShouldReflowLayoutLoad(S_OK, kExpectedRet, kExpectedRet, nullptr));

        // E8 rel32 decoding at MISSION_LAYOUT_LOAD_CALL + 0x07 -> 0x006A0F60.
        uint8_t fakeSite[16]{};
        fakeSite[bw::sig::kMissionLayoutLoadCallOffset] = 0xE8u;
        const int32_t rel = static_cast<int32_t>(0x006A0F60u - 0x005FAE19u);
        std::memcpy(fakeSite + bw::sig::kMissionLayoutLoadCallOffset + 1u, &rel, sizeof(rel));

        const auto decoded = bw::ResolveMissionLayoutLoadTargets(fakeSite, sizeof(fakeSite), 0x005FAE0Du);
        EXPECT(decoded.has_value());
        if (decoded) {
            EXPECT(decoded->layoutLoadAddr == 0x006A0F60u);
            EXPECT(decoded->returnAddr == 0x005FAE19u);
        }
        EXPECT(!bw::ResolveMissionLayoutLoadTargets(fakeSite, 11u, 0x005FAE0Du).has_value());
        fakeSite[bw::sig::kMissionLayoutLoadCallOffset] = 0xE9u;
        EXPECT(!bw::ResolveMissionLayoutLoadTargets(fakeSite, sizeof(fakeSite), 0x005FAE0Du).has_value());
        EXPECT(!bw::ResolveMissionLayoutLoadTargets(nullptr, sizeof(fakeSite), 0x005FAE0Du).has_value());
    }

    // 6. Stage 1 Polish (S1-12): ComputeStartMenuViewportRect across 4:3, 16:9, 4K, 21:9,
    //    all HudScale modes, sub-viewport origin clamping, dvMinZ/dvMaxZ preservation, and edge cases.
    {
        auto makeVp = [](uint32_t x, uint32_t y, uint32_t w, uint32_t h, float minZ = 0.0f, float maxZ = 1.0f) {
            bw::D3DViewport7 vp{};
            vp.dwX = x;
            vp.dwY = y;
            vp.dwWidth = w;
            vp.dwHeight = h;
            vp.dvMinZ = minZ;
            vp.dvMaxZ = maxZ;
            return vp;
        };

        // 4:3 (800x600 & 1024x768): exact no-shrink (returns std::nullopt).
        {
            bw::DesignSpace ds{};
            bw::UpdateDesignSpace(ds, 800, 600, bw::HudScale::Large, true);
            EXPECT(!bw::ComputeStartMenuViewportRect(makeVp(0, 0, 800, 600), ds).has_value());

            bw::UpdateDesignSpace(ds, 1024, 768, bw::HudScale::Medium, true);
            EXPECT(!bw::ComputeStartMenuViewportRect(makeVp(0, 0, 1024, 768), ds).has_value());
        }

        // 16:9 1920x1080 across Large, Medium, Small, Native.
        struct VpExpect {
            uint32_t physW;
            uint32_t physH;
            bw::HudScale scale;
            uint32_t expX;
            uint32_t expY;
            uint32_t expW;
            uint32_t expH;
        };
        const VpExpect kVpCases[] = {
            // 16:9 1080p
            {1920, 1080, bw::HudScale::Large,   240,   0, 1440, 1080},
            {1920, 1080, bw::HudScale::Medium,  360,  90, 1200,  900},
            {1920, 1080, bw::HudScale::Small,   480, 180,  960,  720},
            {1920, 1080, bw::HudScale::Native,  560, 240,  800,  600},
            // 16:9 4K (3840x2160)
            {3840, 2160, bw::HudScale::Large,   480,   0, 2880, 2160},
            {3840, 2160, bw::HudScale::Medium,  720, 180, 2400, 1800},
            {3840, 2160, bw::HudScale::Small,   960, 360, 1920, 1440},
            {3840, 2160, bw::HudScale::Native, 1120, 480, 1600, 1200},
            // 21:9 UWQHD (3440x1440)
            {3440, 1440, bw::HudScale::Large,   760,   0, 1920, 1440},
            {3440, 1440, bw::HudScale::Medium,  920, 120, 1600, 1200},
            {3440, 1440, bw::HudScale::Small,  1080, 240, 1280,  960},
            {3440, 1440, bw::HudScale::Native, 1187, 320, 1066,  800},
        };

        for (const VpExpect& tc : kVpCases) {
            bw::DesignSpace ds{};
            bw::UpdateDesignSpace(ds, tc.physW, tc.physH, tc.scale, true);
            const bw::D3DViewport7 saved = makeVp(0, 0, tc.physW, tc.physH, 0.125f, 0.875f);
            const auto out = bw::ComputeStartMenuViewportRect(saved, ds);
            EXPECT(out.has_value());
            if (out) {
                EXPECT(out->dwX == tc.expX);
                EXPECT(out->dwY == tc.expY);
                EXPECT(out->dwWidth == tc.expW);
                EXPECT(out->dwHeight == tc.expH);
                EXPECT(std::fabs(out->dvMinZ - 0.125f) < 1e-6f);
                EXPECT(std::fabs(out->dvMaxZ - 0.875f) < 1e-6f);
                // Strictly inside savedVp bounds.
                EXPECT(out->dwX >= saved.dwX);
                EXPECT(out->dwY >= saved.dwY);
                EXPECT(out->dwX + out->dwWidth <= saved.dwX + saved.dwWidth);
                EXPECT(out->dwY + out->dwHeight <= saved.dwY + saved.dwHeight);
                EXPECT(out->dwWidth < saved.dwWidth || out->dwHeight < saved.dwHeight);
            }
        }

        // Non-zero savedVp origin (dwX=100, dwY=50) preserves offset and stays clamped inside savedVp.
        {
            bw::DesignSpace ds{};
            bw::UpdateDesignSpace(ds, 1920, 1080, bw::HudScale::Large, true);
            const bw::D3DViewport7 saved = makeVp(100, 50, 1920, 1080, 0.25f, 0.75f);
            const auto out = bw::ComputeStartMenuViewportRect(saved, ds);
            EXPECT(out.has_value());
            if (out) {
                EXPECT(out->dwX == 340u);
                EXPECT(out->dwY == 50u);
                EXPECT(out->dwWidth == 1440u);
                EXPECT(out->dwHeight == 1080u);
                EXPECT(std::fabs(out->dvMinZ - 0.25f) < 1e-6f);
                EXPECT(std::fabs(out->dvMaxZ - 0.75f) < 1e-6f);
            }
        }

        // Invalid / degenerate inputs return std::nullopt.
        {
            bw::DesignSpace wideDs{};
            bw::UpdateDesignSpace(wideDs, 1920, 1080, bw::HudScale::Large, true);
            EXPECT(!bw::ComputeStartMenuViewportRect(makeVp(0, 0, 0, 1080), wideDs).has_value());
            EXPECT(!bw::ComputeStartMenuViewportRect(makeVp(0, 0, 1920, 0), wideDs).has_value());
            EXPECT(!bw::ComputeStartMenuViewportRect(makeVp(0, 0, 1, 1), wideDs).has_value());
            EXPECT(!bw::ComputeStartMenuViewportRect(
                makeVp(std::numeric_limits<uint32_t>::max() - 10u, 0, 1920, 1080), wideDs).has_value());

            bw::DesignSpace badDs{};
            badDs.w = std::numeric_limits<float>::quiet_NaN();
            badDs.h = 600.0f;
            EXPECT(!bw::ComputeStartMenuViewportRect(makeVp(0, 0, 1920, 1080), badDs).has_value());

            badDs.w = 640.0f;
            badDs.h = 480.0f;
            EXPECT(!bw::ComputeStartMenuViewportRect(makeVp(0, 0, 1920, 1080), badDs).has_value());
        }
    }

    // 7. Stage 1 Polish (S1-12): Mock COM IDirect3DDevice7 vtable RAII clip & restore tests.
    {
        struct FakeD3DDevice7 {
            void* const* vtable = nullptr;
            bw::D3DViewport7 current{};
            long getResult = S_OK;
            long setResult = S_OK;
            int getCalls = 0;
            int setCalls = 0;
            std::vector<bw::D3DViewport7> setHistory;

            static long __stdcall MockSetViewport(void* self, bw::D3DViewport7* vp) {
                auto* dev = static_cast<FakeD3DDevice7*>(self);
                ++dev->setCalls;
                if (dev->setResult < 0 || !vp) {
                    return dev->setResult < 0 ? dev->setResult : E_INVALIDARG;
                }
                dev->current = *vp;
                dev->setHistory.push_back(*vp);
                return S_OK;
            }

            static long __stdcall MockGetViewport(void* self, bw::D3DViewport7* vp) {
                auto* dev = static_cast<FakeD3DDevice7*>(self);
                ++dev->getCalls;
                if (dev->getResult < 0 || !vp) {
                    return dev->getResult < 0 ? dev->getResult : E_INVALIDARG;
                }
                *vp = dev->current;
                return S_OK;
            }
        };

        void* fakeVtable[20]{};
        fakeVtable[bw::kD3DDevice7VtableSlotSetViewport] =
            reinterpret_cast<void*>(&FakeD3DDevice7::MockSetViewport);
        fakeVtable[bw::kD3DDevice7VtableSlotGetViewport] =
            reinterpret_cast<void*>(&FakeD3DDevice7::MockGetViewport);

        struct FakeSky {
            FakeD3DDevice7* dev = nullptr;
            bw::D3DViewport7 observedVp{};
            long returnHr = S_OK;
            int renderCalls = 0;

            static long __thiscall Render(void* self) {
                auto* sky = static_cast<FakeSky*>(self);
                ++sky->renderCalls;
                if (sky->dev) {
                    sky->observedVp = sky->dev->current;
                }
                return sky->returnHr;
            }
        };

        bw::DesignSpace skyWideDs{};
        bw::UpdateDesignSpace(skyWideDs, 1920, 1080, bw::HudScale::Large, true);

        // 7a. Widescreen S_OK: clips to {240, 0, 1440, 1080} during Render and restores {0, 0, 1920, 1080}.
        {
            FakeD3DDevice7 dev{};
            dev.vtable = fakeVtable;
            dev.current = bw::D3DViewport7{0, 0, 1920, 1080, 0.0f, 1.0f};
            FakeSky sky{};
            sky.dev = &dev;
            sky.returnHr = S_OK;

            const long hr = bw::ExecuteStartSkyRenderWithViewportClip(&sky, &FakeSky::Render, &dev, skyWideDs);
            EXPECT(hr == S_OK);
            EXPECT(sky.renderCalls == 1);
            EXPECT(dev.getCalls == 1);
            EXPECT(dev.setCalls == 2);
            EXPECT(sky.observedVp.dwX == 240u && sky.observedVp.dwY == 0u);
            EXPECT(sky.observedVp.dwWidth == 1440u && sky.observedVp.dwHeight == 1080u);
            EXPECT(dev.current.dwX == 0u && dev.current.dwY == 0u);
            EXPECT(dev.current.dwWidth == 1920u && dev.current.dwHeight == 1080u);
        }

        // 7b. Error HRESULT from orig: still restores saved viewport and propagates hr.
        {
            FakeD3DDevice7 dev{};
            dev.vtable = fakeVtable;
            dev.current = bw::D3DViewport7{0, 0, 1920, 1080, 0.1f, 0.9f};
            FakeSky sky{};
            sky.dev = &dev;
            sky.returnHr = E_FAIL;

            const long hr = bw::ExecuteStartSkyRenderWithViewportClip(&sky, &FakeSky::Render, &dev, skyWideDs);
            EXPECT(hr == E_FAIL);
            EXPECT(sky.renderCalls == 1);
            EXPECT(dev.setCalls == 2);
            EXPECT(dev.current.dwX == 0u && dev.current.dwWidth == 1920u);
            EXPECT(std::fabs(dev.current.dvMinZ - 0.1f) < 1e-6f);
            EXPECT(std::fabs(dev.current.dvMaxZ - 0.9f) < 1e-6f);
        }

        // 7c. 4:3 DesignSpace: never invokes SetViewport.
        {
            bw::DesignSpace skyStockDs{};
            bw::UpdateDesignSpace(skyStockDs, 800, 600, bw::HudScale::Large, true);
            FakeD3DDevice7 dev{};
            dev.vtable = fakeVtable;
            dev.current = bw::D3DViewport7{0, 0, 800, 600, 0.0f, 1.0f};
            FakeSky sky{};
            sky.dev = &dev;

            const long hr = bw::ExecuteStartSkyRenderWithViewportClip(&sky, &FakeSky::Render, &dev, skyStockDs);
            EXPECT(hr == S_OK);
            EXPECT(sky.renderCalls == 1);
            EXPECT(dev.getCalls == 1);
            EXPECT(dev.setCalls == 0);
        }

        // 7d. Fail-safe on null device, GetViewport failure, and SetViewport failure.
        {
            FakeSky sky{};
            EXPECT(bw::ExecuteStartSkyRenderWithViewportClip(&sky, &FakeSky::Render, nullptr, skyWideDs) == S_OK);
            EXPECT(sky.renderCalls == 1);

            FakeD3DDevice7 dev{};
            dev.vtable = fakeVtable;
            dev.current = bw::D3DViewport7{0, 0, 1920, 1080, 0.0f, 1.0f};
            dev.getResult = E_FAIL;
            sky.dev = &dev;
            EXPECT(bw::ExecuteStartSkyRenderWithViewportClip(&sky, &FakeSky::Render, &dev, skyWideDs) == S_OK);
            EXPECT(dev.setCalls == 0);

            dev.getResult = S_OK;
            dev.setResult = E_FAIL;
            EXPECT(bw::ExecuteStartSkyRenderWithViewportClip(&sky, &FakeSky::Render, &dev, skyWideDs) == S_OK);
            EXPECT(dev.setCalls == 1); // failed SetViewport does not trigger spurious restore
        }
    }

    // 8. Stage 1 Polish (S1-12): Synthetic positive + negative tampered-buffer tests for ResolveStartSkyBindings.
    {
        constexpr uintptr_t kFakeTextBase = 0x00600000u;
        constexpr size_t kStartOff = 0x0010u;
        constexpr size_t kSkyOff = 0x0100u;
        constexpr uint32_t kFakeDeviceGlobal = 0x00875B04u;

        std::vector<uint8_t> synth(0x0300u, 0x90u);
        // Simulate MinHook E9 detour overwriting CY2KStart::Render +0x00..+0x04!
        synth[kStartOff + 0u] = 0xE9u;
        synth[kStartOff + 1u] = 0xAAu;
        synth[kStartOff + 2u] = 0xBBu;
        synth[kStartOff + 3u] = 0xCCu;
        synth[kStartOff + 4u] = 0xDDu;
        // E8 rel32 call at +0x07 -> kSkyOff.
        synth[kStartOff + bw::sig::kStartRenderSkyCallOffset] = 0xE8u;
        const int32_t rel = static_cast<int32_t>(kSkyOff - (kStartOff + bw::sig::kStartRenderSkyReturnOffset));
        std::memcpy(synth.data() + kStartOff + bw::sig::kStartRenderSkyCallOffset + 1u, &rel, sizeof(rel));

        // CStartSky::Render prologue + 3 IDirect3DDevice7* loads.
        const uint8_t prologue[12] = {0x83, 0xEC, 0x64, 0x53, 0x8B, 0xD9, 0x56, 0x8D, 0x44, 0x24, 0x08, 0x57};
        const uint8_t viewTail[13] = {0x8D, 0x54, 0x24, 0x30, 0x52, 0x6A, 0x02, 0x8B, 0x08, 0x50, 0xFF, 0x51, 0x2C};
        const uint8_t texTail[18] = {
            0x8B, 0x93, 0x44, 0x17, 0x00, 0x00, 0x52, 0x6A, 0x00,
            0x8B, 0x08, 0x50, 0xFF, 0x91, 0x8C, 0x00, 0x00, 0x00
        };
        const uint8_t dipTail[6] = {0x8D, 0xBB, 0x44, 0x14, 0x00, 0x00};

        std::memcpy(synth.data() + kSkyOff, prologue, sizeof(prologue));
        synth[kSkyOff + 0x76u] = 0xA1u;
        std::memcpy(synth.data() + kSkyOff + 0x77u, &kFakeDeviceGlobal, sizeof(kFakeDeviceGlobal));
        std::memcpy(synth.data() + kSkyOff + 0x7Bu, viewTail, sizeof(viewTail));

        synth[kSkyOff + 0x171u] = 0xA1u;
        std::memcpy(synth.data() + kSkyOff + 0x172u, &kFakeDeviceGlobal, sizeof(kFakeDeviceGlobal));
        std::memcpy(synth.data() + kSkyOff + 0x176u, texTail, sizeof(texTail));

        synth[kSkyOff + 0x192u] = 0xA1u;
        std::memcpy(synth.data() + kSkyOff + 0x193u, &kFakeDeviceGlobal, sizeof(kFakeDeviceGlobal));
        std::memcpy(synth.data() + kSkyOff + 0x197u, dipTail, sizeof(dipTail));

        const auto ok = bw::ResolveStartSkyBindings(
            synth.data(), synth.size(), kFakeTextBase, kFakeTextBase + kStartOff);
        EXPECT(ok.has_value());
        if (ok) {
            EXPECT(ok->startSkyRenderAddr == kFakeTextBase + kSkyOff);
            EXPECT(ok->d3dDeviceGlobalAddr == kFakeDeviceGlobal);
        }

        // Negative checks: null/empty/out-of-range/truncated.
        EXPECT(!bw::ResolveStartSkyBindings(nullptr, synth.size(), kFakeTextBase, kFakeTextBase + kStartOff).has_value());
        EXPECT(!bw::ResolveStartSkyBindings(synth.data(), 0u, kFakeTextBase, kFakeTextBase + kStartOff).has_value());
        EXPECT(!bw::ResolveStartSkyBindings(synth.data(), synth.size(), kFakeTextBase, kFakeTextBase - 4u).has_value());
        EXPECT(!bw::ResolveStartSkyBindings(synth.data(), kSkyOff + 0x190u, kFakeTextBase, kFakeTextBase + kStartOff).has_value());

        // Tampered E8 opcode.
        {
            auto bad = synth;
            bad[kStartOff + bw::sig::kStartRenderSkyCallOffset] = 0xE9u;
            EXPECT(!bw::ResolveStartSkyBindings(bad.data(), bad.size(), kFakeTextBase, kFakeTextBase + kStartOff).has_value());
        }
        // Tampered CStartSky::Render prologue.
        {
            auto bad = synth;
            bad[kSkyOff + 2u] = 0x40u;
            EXPECT(!bw::ResolveStartSkyBindings(bad.data(), bad.size(), kFakeTextBase, kFakeTextBase + kStartOff).has_value());
        }
        // Tampered A1 opcode at +0x76.
        {
            auto bad = synth;
            bad[kSkyOff + 0x76u] = 0xB8u;
            EXPECT(!bw::ResolveStartSkyBindings(bad.data(), bad.size(), kFakeTextBase, kFakeTextBase + kStartOff).has_value());
        }
        // Mismatched global address across the 3 loads.
        {
            auto bad = synth;
            const uint32_t wrongGlobal = kFakeDeviceGlobal + 0x10u;
            std::memcpy(bad.data() + kSkyOff + 0x172u, &wrongGlobal, sizeof(wrongGlobal));
            EXPECT(!bw::ResolveStartSkyBindings(bad.data(), bad.size(), kFakeTextBase, kFakeTextBase + kStartOff).has_value());
        }
        // Zero global address across all 3 loads.
        {
            auto bad = synth;
            const uint32_t zeroGlobal = 0u;
            std::memcpy(bad.data() + kSkyOff + 0x77u, &zeroGlobal, sizeof(zeroGlobal));
            std::memcpy(bad.data() + kSkyOff + 0x172u, &zeroGlobal, sizeof(zeroGlobal));
            std::memcpy(bad.data() + kSkyOff + 0x193u, &zeroGlobal, sizeof(zeroGlobal));
            EXPECT(!bw::ResolveStartSkyBindings(bad.data(), bad.size(), kFakeTextBase, kFakeTextBase + kStartOff).has_value());
        }
        // Tampered SetTransform vtable offset byte.
        {
            auto bad = synth;
            bad[kSkyOff + 0x7Bu + 12u] = 0x30u;
            EXPECT(!bw::ResolveStartSkyBindings(bad.data(), bad.size(), kFakeTextBase, kFakeTextBase + kStartOff).has_value());
        }
    }

    // 9. Config toggle: WidescreenHud=0 installs nothing.
    bw::Config disabledCfg{};
    disabledCfg.widescreenHud = false;
    EXPECT(!bw::InstallWidescreenLayoutPatch(disabledCfg));
}

void TestBuildClassifier() {
    EXPECT(bw::ClassifyBuild(0x0035CEBCu, false) == bw::GameBuild::Retail_112178_RU);
    EXPECT(bw::ClassifyBuild(0x0035CEFCu, true) == bw::GameBuild::Retail_112178_EN);
    EXPECT(bw::ClassifyBuild(0x0035CEBCu, true) == bw::GameBuild::Unknown);
    EXPECT(bw::ClassifyBuild(0x00123456u, false) == bw::GameBuild::Unknown);
}

void TestLiveLogHelpersAndHook() {
    // Basename matching
    EXPECT(bw::IsTraceLogPath("tracefile.log"));
    EXPECT(bw::IsTraceLogPath("TRACEFILE.LOG"));
    EXPECT(bw::IsTraceLogPath("TraceFile.Log"));
    EXPECT(bw::IsTraceLogPath("C:\\Games\\SoA\\tracefile.log"));
    EXPECT(bw::IsTraceLogPath("C:/Games/SoA/TRACEFILE.LOG"));
    EXPECT(bw::IsTraceLogPath(".\\tracefile.log"));
    EXPECT(!bw::IsTraceLogPath(""));
    EXPECT(!bw::IsTraceLogPath("tracefile.prev.log"));
    EXPECT(!bw::IsTraceLogPath("my_tracefile.log"));
    EXPECT(!bw::IsTraceLogPath("tracefile.log.bak"));
    EXPECT(!bw::IsTraceLogPath("C:\\Games\\SoA\\tracefile.log\\"));

    // Sibling prev-log path construction
    EXPECT(bw::BuildPrevLogPath("tracefile.log") == "tracefile.prev.log");
    EXPECT(bw::BuildPrevLogPath("TRACEFILE.LOG") == "tracefile.prev.log");
    EXPECT(bw::BuildPrevLogPath("C:\\Games\\SoA\\tracefile.log") == "C:\\Games\\SoA\\tracefile.prev.log");
    EXPECT(bw::BuildPrevLogPath("C:/Games/SoA/TraceFile.Log") == "C:/Games/SoA/tracefile.prev.log");
    EXPECT(bw::BuildPrevLogPath(".\\tracefile.log") == ".\\tracefile.prev.log");

    // CreateFileA filter predicate
    EXPECT(bw::ShouldInterceptTraceLogCreate("tracefile.log", GENERIC_WRITE, 0, CREATE_ALWAYS));
    EXPECT(bw::ShouldInterceptTraceLogCreate(
        "C:\\Games\\SoA\\TraceFile.Log", GENERIC_READ | GENERIC_WRITE, 0, CREATE_ALWAYS));
    EXPECT(!bw::ShouldInterceptTraceLogCreate("tracefile.log", GENERIC_WRITE, FILE_SHARE_READ, CREATE_ALWAYS));
    EXPECT(!bw::ShouldInterceptTraceLogCreate("tracefile.log", GENERIC_WRITE, 0, OPEN_EXISTING));
    EXPECT(!bw::ShouldInterceptTraceLogCreate("tracefile.log", GENERIC_WRITE, 0, OPEN_ALWAYS));
    EXPECT(!bw::ShouldInterceptTraceLogCreate("tracefile.log", GENERIC_READ, 0, CREATE_ALWAYS));
    EXPECT(!bw::ShouldInterceptTraceLogCreate("other.log", GENERIC_WRITE, 0, CREATE_ALWAYS));
    EXPECT(!bw::ShouldInterceptTraceLogCreate(nullptr, GENERIC_WRITE, 0, CREATE_ALWAYS));

    // Config toggle: LiveLog=0 must not install hook.
    bw::Config disabledCfg{};
    disabledCfg.liveLog = false;
    EXPECT(!bw::InstallLiveLogPatch(disabledCfg));

    // End-to-end IAT hook check on this test executable's KERNEL32!CreateFileA slot.
    const auto dir = MakeUniqueTempDir(L"livelog");
    const std::string logPath = (dir / "tracefile.log").string();
    const std::string prevPath = (dir / "tracefile.prev.log").string();

    {
        std::ofstream ofs(logPath, std::ios::binary);
        ofs << "previous-run-log\n";
    }

    bw::Config enabledCfg{};
    enabledCfg.liveLog = true;
    const bool installed = bw::InstallLiveLogPatch(enabledCfg);
    EXPECT(installed);

    if (installed) {
        HANDLE hLog = CreateFileA(
            logPath.c_str(),
            GENERIC_WRITE,
            0, // stock game passes dwShareMode = 0
            nullptr,
            CREATE_ALWAYS,
            FILE_ATTRIBUTE_NORMAL,
            nullptr
        );
        EXPECT(hLog != INVALID_HANDLE_VALUE);

        if (hLog != INVALID_HANDLE_VALUE) {
            const char msg[] = "live-run-log\n";
            DWORD written = 0;
            EXPECT(WriteFile(hLog, msg, static_cast<DWORD>(sizeof(msg) - 1), &written, nullptr) != FALSE);

            // External reader must be able to read live while hLog is still open.
            HANDLE hReader = CreateFileA(
                logPath.c_str(),
                GENERIC_READ,
                FILE_SHARE_READ | FILE_SHARE_WRITE,
                nullptr,
                OPEN_EXISTING,
                FILE_ATTRIBUTE_NORMAL,
                nullptr
            );
            EXPECT(hReader != INVALID_HANDLE_VALUE);
            if (hReader != INVALID_HANDLE_VALUE) {
                char buf[64]{};
                DWORD bytesRead = 0;
                EXPECT(ReadFile(hReader, buf, sizeof(buf) - 1, &bytesRead, nullptr) != FALSE);
                EXPECT(std::string(buf, bytesRead) == "live-run-log\n");
                CloseHandle(hReader);
            }

            CloseHandle(hLog);
        }

        // Previous log must have been rotated to sibling tracefile.prev.log.
        EXPECT(std::filesystem::exists(prevPath));
        EXPECT(ReadTextFile(prevPath) == "previous-run-log\n");

        // Second creation in the same process must NOT re-rotate tracefile.prev.log.
        HANDLE hSecond = CreateFileA(
            logPath.c_str(),
            GENERIC_WRITE,
            0,
            nullptr,
            CREATE_ALWAYS,
            FILE_ATTRIBUTE_NORMAL,
            nullptr
        );
        EXPECT(hSecond != INVALID_HANDLE_VALUE);
        if (hSecond != INVALID_HANDLE_VALUE) {
            CloseHandle(hSecond);
        }
        EXPECT(ReadTextFile(prevPath) == "previous-run-log\n");

        bw::UninstallLiveLogPatch();
    }

    // Verify fresh run without pre-existing tracefile.log does not fail on missing prev copy.
    std::error_code ec;
    std::filesystem::remove(logPath, ec);
    std::filesystem::remove(prevPath, ec);
    if (bw::InstallLiveLogPatch(enabledCfg)) {
        HANDLE hFresh = CreateFileA(
            logPath.c_str(),
            GENERIC_WRITE,
            0,
            nullptr,
            CREATE_ALWAYS,
            FILE_ATTRIBUTE_NORMAL,
            nullptr
        );
        EXPECT(hFresh != INVALID_HANDLE_VALUE);
        if (hFresh != INVALID_HANDLE_VALUE) {
            CloseHandle(hFresh);
        }
        EXPECT(!std::filesystem::exists(prevPath));
        bw::UninstallLiveLogPatch();
    }

    // Verify UninstallLiveLogPatch restores a chained CreateFileA IAT target verbatim.
    {
        void* origSlot = nullptr;
        void* const selfMod = GetModuleHandleW(nullptr);
        const bool chainInstalled = bw::PatchIatSlot(
            selfMod,
            "KERNEL32.dll",
            "CreateFileA",
            reinterpret_cast<void*>(&TestChainedCreateFileA),
            &origSlot
        );
        EXPECT(chainInstalled && origSlot != nullptr);

        if (chainInstalled && origSlot != nullptr) {
            g_chainedOrigCreateFileA = reinterpret_cast<TestCreateFileAFn>(origSlot);
            g_chainedCreateFileACalls = 0;

            EXPECT(bw::InstallLiveLogPatch(enabledCfg));
            HANDLE hChained = CreateFileA(
                logPath.c_str(),
                GENERIC_WRITE,
                0,
                nullptr,
                CREATE_ALWAYS,
                FILE_ATTRIBUTE_NORMAL,
                nullptr
            );
            EXPECT(hChained != INVALID_HANDLE_VALUE);
            if (hChained != INVALID_HANDLE_VALUE) {
                CloseHandle(hChained);
            }
            EXPECT(g_chainedCreateFileACalls >= 1);

            bw::UninstallLiveLogPatch();

            void* restoredSlot = nullptr;
            const bool restoredOk = bw::PatchIatSlot(
                selfMod,
                "KERNEL32.dll",
                "CreateFileA",
                origSlot,
                &restoredSlot
            );
            EXPECT(restoredOk);
            EXPECT(restoredSlot == reinterpret_cast<void*>(&TestChainedCreateFileA));
            g_chainedOrigCreateFileA = nullptr;
        }
    }

    std::filesystem::remove_all(dir, ec);
}

void VerifyRetailBinarySignatures(const wchar_t* envName, const char* buildLabel, bool expectSimonSchusterLogo) {
    const wchar_t* envVal = _wgetenv(envName);
    if (!envVal || envVal[0] == L'\0') {
        std::printf("[SKIP] %ls is not set; skipping offline PE32 AoB verification for %s.\n", envName, buildLabel);
        return;
    }

    const std::filesystem::path exePath(envVal);
    std::printf("[CHECK] Verifying %zu registered AoB signatures against %s...\n",
                bw::sig::kAllSignatures.size(), buildLabel);

    // Verify all primary PE32 sections load cleanly.
    const auto textSec = bw::LoadPeFileSection(exePath, ".text");
    const auto rdataSec = bw::LoadPeFileSection(exePath, ".rdata");
    const auto dataSec = bw::LoadPeFileSection(exePath, ".data");
    EXPECT(textSec.has_value() && !textSec->bytes.empty());
    EXPECT(rdataSec.has_value() && !rdataSec->bytes.empty());
    EXPECT(dataSec.has_value() && !dataSec->bytes.empty());
    if (!textSec || !rdataSec || !dataSec) {
        return;
    }

    std::map<std::string, const bw::PeFileSection*> secCache;
    secCache[".text"] = &(*textSec);
    secCache[".rdata"] = &(*rdataSec);
    secCache[".data"] = &(*dataSec);

    std::set<uint32_t> stage1And2TextVas;
    for (size_t i = 0; i < bw::sig::kAllSignatures.size(); ++i) {
        const auto& sig = bw::sig::kAllSignatures[i];
        const auto it = secCache.find(sig.section);
        bw::PeFileSection dynamicSec{};
        const bw::PeFileSection* targetSec = nullptr;
        if (it != secCache.end()) {
            targetSec = it->second;
        } else {
            auto loaded = bw::LoadPeFileSection(exePath, sig.section);
            if (loaded) {
                dynamicSec = std::move(*loaded);
                targetSec = &dynamicSec;
            }
        }

        if (!targetSec) {
            std::fprintf(stderr, "FAIL: [%s] could not load section %s for %s\n",
                         buildLabel, sig.section, sig.name);
            ++g_failures;
            continue;
        }

        const auto count = bw::CountPeFileSectionMatches(*targetSec, sig.pattern);
        const auto va = bw::ScanPeFileSectionUnique(*targetSec, sig.pattern);
        if (!count || *count != 1 || !va) {
            std::fprintf(stderr, "FAIL: [%s] signature %s in %s expected 1 match, got %s\n",
                         buildLabel, sig.name, sig.section,
                         count ? std::to_string(*count).c_str() : "invalid");
            ++g_failures;
        } else if (i < bw::sig::kStage1And2SignatureCount && std::string(sig.section) == ".text") {
            stage1And2TextVas.insert(*va);
        }
    }

    // Exercise path-based overloads directly.
    const auto pathCount = bw::CountPeFileSectionMatches(
        exePath, bw::sig::kTraceFileCreateCall.section, bw::sig::kTraceFileCreateCall.pattern);
    EXPECT(pathCount.has_value() && *pathCount == 1);
    const auto pathVa = bw::ScanPeFileSectionUnique(
        exePath, bw::sig::kTraceFileCreateCall.section, bw::sig::kTraceFileCreateCall.pattern);
    EXPECT(pathVa.has_value());

    // Verify window/focus call-site return offsets point immediately past a 6-byte FF 15 IAT call.
    auto verifyIatCallSite = [&](const bw::sig::SignatureSpec& sigSpec, uintptr_t callOff, uintptr_t retOff) {
        const auto siteVa = bw::ScanPeFileSectionUnique(*textSec, sigSpec.pattern);
        EXPECT(siteVa.has_value());
        EXPECT(retOff == callOff + 6);
        if (!siteVa) return;
        const uint64_t secBaseVa =
            static_cast<uint64_t>(textSec->imageBase) + static_cast<uint64_t>(textSec->virtualAddress);
        EXPECT(*siteVa >= secBaseVa);
        const size_t callIdx = static_cast<size_t>((*siteVa - secBaseVa) + callOff);
        EXPECT(callIdx + 6 <= textSec->bytes.size());
        if (callIdx + 6 <= textSec->bytes.size()) {
            EXPECT(textSec->bytes[callIdx] == 0xFF && textSec->bytes[callIdx + 1] == 0x15);
        }
    };

    EXPECT(bw::ScanPeFileSectionUnique(*textSec, bw::sig::kWindowSetup.pattern).has_value());
    verifyIatCallSite(
        bw::sig::kCreateWindowSite,
        bw::sig::kCreateWindowCallOffset,
        bw::sig::kCreateWindowReturnOffset
    );
    verifyIatCallSite(
        bw::sig::kMessageHandlerMinimize1,
        bw::sig::kMessageHandlerMinimize1CallOffset,
        bw::sig::kMessageHandlerMinimize1ReturnOffset
    );
    verifyIatCallSite(
        bw::sig::kMinimize2,
        bw::sig::kMinimize2CallOffset,
        bw::sig::kMinimize2ReturnOffset
    );
    verifyIatCallSite(
        bw::sig::kWmSizeStyle,
        bw::sig::kWmSizeStyleCallOffset,
        bw::sig::kWmSizeStyleReturnOffset
    );
    verifyIatCallSite(
        bw::sig::kWmActivateAppStyle,
        bw::sig::kWmActivateAppStyleCallOffset,
        bw::sig::kWmActivateAppStyleReturnOffset
    );
    // Verify exact RU == EN return VAs and matching SetWindowLongA IAT slot for both WS_SYSMENU sites.
    {
        const auto sizeSiteVa = bw::ScanPeFileSectionUnique(*textSec, bw::sig::kWmSizeStyle.pattern);
        const auto actSiteVa = bw::ScanPeFileSectionUnique(*textSec, bw::sig::kWmActivateAppStyle.pattern);
        EXPECT(sizeSiteVa.has_value() && actSiteVa.has_value());
        if (sizeSiteVa && actSiteVa) {
            EXPECT(*sizeSiteVa + static_cast<uint32_t>(bw::sig::kWmSizeStyleReturnOffset) == 0x006285F6u);
            EXPECT(*actSiteVa + static_cast<uint32_t>(bw::sig::kWmActivateAppStyleReturnOffset) == 0x00628641u);
            const uint64_t secBaseVa =
                static_cast<uint64_t>(textSec->imageBase) + static_cast<uint64_t>(textSec->virtualAddress);
            const size_t sizeIatOff =
                static_cast<size_t>((*sizeSiteVa - secBaseVa) + bw::sig::kWmSizeStyleCallOffset + 2u);
            const size_t actIatOff =
                static_cast<size_t>((*actSiteVa - secBaseVa) + bw::sig::kWmActivateAppStyleCallOffset + 2u);
            EXPECT(sizeIatOff + 4u <= textSec->bytes.size() && actIatOff + 4u <= textSec->bytes.size());
            if (sizeIatOff + 4u <= textSec->bytes.size() && actIatOff + 4u <= textSec->bytes.size()) {
                uint32_t sizeIatSlot = 0u;
                uint32_t actIatSlot = 0u;
                std::memcpy(&sizeIatSlot, textSec->bytes.data() + sizeIatOff, sizeof(sizeIatSlot));
                std::memcpy(&actIatSlot, textSec->bytes.data() + actIatOff, sizeof(actIatSlot));
                EXPECT(sizeIatSlot != 0u && sizeIatSlot == actIatSlot);
            }
        }
    }

    // Verify RenderFrame, OptionGetter, and IntroCheck signatures and that INTRO_CHECK+0x04
    // is a rel32 E8 CALL directly targeting OPTION_GETTER (returning to INTRO_CHECK+0x09).
    const auto renderFrameVa = bw::ScanPeFileSectionUnique(*textSec, bw::sig::kRenderFrame.pattern);
    const auto optionGetterVa = bw::ScanPeFileSectionUnique(*textSec, bw::sig::kOptionGetter.pattern);
    const auto introCheckVa = bw::ScanPeFileSectionUnique(*textSec, bw::sig::kIntroCheck.pattern);
    EXPECT(renderFrameVa.has_value());
    EXPECT(optionGetterVa.has_value());
    EXPECT(introCheckVa.has_value());
    EXPECT(bw::sig::kIntroCheckReturnOffset == bw::sig::kIntroCheckCallOffset + 5);
    if (optionGetterVa && introCheckVa) {
        const uint64_t secBaseVa =
            static_cast<uint64_t>(textSec->imageBase) + static_cast<uint64_t>(textSec->virtualAddress);
        EXPECT(*introCheckVa >= secBaseVa);
        const size_t callIdx = static_cast<size_t>((*introCheckVa - secBaseVa) + bw::sig::kIntroCheckCallOffset);
        EXPECT(callIdx + 5 <= textSec->bytes.size());
        if (callIdx + 5 <= textSec->bytes.size()) {
            EXPECT(textSec->bytes[callIdx] == 0xE8);
            int32_t rel32 = 0;
            std::memcpy(&rel32, textSec->bytes.data() + callIdx + 1, sizeof(rel32));
            const uint32_t nextVa =
                *introCheckVa + static_cast<uint32_t>(bw::sig::kIntroCheckReturnOffset);
            const uint32_t decodedTarget =
                static_cast<uint32_t>(static_cast<int64_t>(nextVa) + static_cast<int64_t>(rel32));
            EXPECT(decodedTarget == *optionGetterVa);
        }
    }

    // Verify ARCHIVE_OPEN (OpenResource) and SOUND_LOOKUP_CALL signatures, and that
    // SOUND_LOOKUP_CALL+0x06 is a rel32 E8 CALL directly targeting ARCHIVE_OPEN.
    const auto archiveOpenVa = bw::ScanPeFileSectionUnique(*textSec, bw::sig::kArchiveOpen.pattern);
    const auto soundLookupCallVa = bw::ScanPeFileSectionUnique(*textSec, bw::sig::kSoundLookupCall.pattern);
    EXPECT(archiveOpenVa.has_value());
    EXPECT(soundLookupCallVa.has_value());
    EXPECT(bw::sig::kSoundLookupReturnOffset == bw::sig::kSoundLookupCallOffset + 5);
    if (archiveOpenVa && soundLookupCallVa) {
        const uint64_t secBaseVa =
            static_cast<uint64_t>(textSec->imageBase) + static_cast<uint64_t>(textSec->virtualAddress);
        EXPECT(*soundLookupCallVa >= secBaseVa);
        const size_t callIdx =
            static_cast<size_t>((*soundLookupCallVa - secBaseVa) + bw::sig::kSoundLookupCallOffset);
        EXPECT(callIdx + 5 <= textSec->bytes.size());
        if (callIdx + 5 <= textSec->bytes.size()) {
            EXPECT(textSec->bytes[callIdx] == 0xE8);
            int32_t rel32 = 0;
            std::memcpy(&rel32, textSec->bytes.data() + callIdx + 1, sizeof(rel32));
            const uint32_t nextVa =
                *soundLookupCallVa + static_cast<uint32_t>(bw::sig::kSoundLookupReturnOffset);
            const uint32_t decodedTarget =
                static_cast<uint32_t>(static_cast<int64_t>(nextVa) + static_cast<int64_t>(rel32));
            EXPECT(decodedTarget == *archiveOpenVa);
        }
    }

    // Verify all REQ-8 camera & shared mission signatures resolve uniquely and that
    // CAM_INTEGRATE calls CAM_CONTINUOUS_RAY via a rel32 E8 call instruction.
    const auto camTickVa = bw::ScanPeFileSectionUnique(*textSec, bw::sig::kCamTick.pattern);
    const auto camWheelRayVa = bw::ScanPeFileSectionUnique(*textSec, bw::sig::kCamWheelRay.pattern);
    const auto camContinuousRayVa = bw::ScanPeFileSectionUnique(*textSec, bw::sig::kCamContinuousRay.pattern);
    const auto camIntegrateVa = bw::ScanPeFileSectionUnique(*textSec, bw::sig::kCamIntegrate.pattern);
    const auto missionInputAllowedVa = bw::ScanPeFileSectionUnique(*textSec, bw::sig::kMissionInputAllowed.pattern);
    const auto uiModalQueryVa = bw::ScanPeFileSectionUnique(*textSec, bw::sig::kUiModalQuery.pattern);
    const auto missionTickVa = bw::ScanPeFileSectionUnique(*textSec, bw::sig::kMissionTick.pattern);
    const auto missionCleanupVa = bw::ScanPeFileSectionUnique(*textSec, bw::sig::kMissionCleanup.pattern);
    const auto missionDestructorVa = bw::ScanPeFileSectionUnique(*textSec, bw::sig::kMissionDestructor.pattern);
    EXPECT(camTickVa.has_value());
    EXPECT(camWheelRayVa.has_value());
    EXPECT(camContinuousRayVa.has_value());
    EXPECT(camIntegrateVa.has_value());
    EXPECT(missionInputAllowedVa.has_value());
    EXPECT(uiModalQueryVa.has_value());
    EXPECT(missionTickVa.has_value());
    EXPECT(missionCleanupVa.has_value());
    EXPECT(missionDestructorVa.has_value());

    if (camIntegrateVa && camContinuousRayVa) {
        const uint64_t secBaseVa =
            static_cast<uint64_t>(textSec->imageBase) + static_cast<uint64_t>(textSec->virtualAddress);
        EXPECT(*camIntegrateVa >= secBaseVa);
        const size_t startIdx = static_cast<size_t>(*camIntegrateVa - secBaseVa);
        const size_t scanEnd = std::min(textSec->bytes.size(), startIdx + 0x140);
        bool foundContinuousCall = false;
        for (size_t i = startIdx; i + 5 <= scanEnd; ++i) {
            if (textSec->bytes[i] == 0xE8) {
                int32_t rel32 = 0;
                std::memcpy(&rel32, textSec->bytes.data() + i + 1, sizeof(rel32));
                const uint32_t nextVa = static_cast<uint32_t>(secBaseVa + i + 5);
                const uint32_t decodedTarget =
                    static_cast<uint32_t>(static_cast<int64_t>(nextVa) + static_cast<int64_t>(rel32));
                if (decodedTarget == *camContinuousRayVa) {
                    foundContinuousCall = true;
                    break;
                }
            }
        }
        EXPECT(foundContinuousCall);
    }

    // Verify all REQ-9 active pause signatures resolve uniquely and dynamic operand decoding
    // resolves g_network (.data), Network::IsMultiplayer (.text), Mission::IsPartialPaused (.text),
    // and PAUSE_SP_CALL_BLOCK -> MISSION_COMMAND_FORWARD cleanly on both RU and EN builds.
    const auto pauseSpCallBlockVa = bw::ScanPeFileSectionUnique(*textSec, bw::sig::kPauseSpCallBlock.pattern);
    const auto pauseSpMpBranchVa = bw::ScanPeFileSectionUnique(*textSec, bw::sig::kPauseSpMpBranch.pattern);
    const auto missionCmdFwdVa = bw::ScanPeFileSectionUnique(*textSec, bw::sig::kMissionCommandForward.pattern);
    const auto missionTimerPauseVa = bw::ScanPeFileSectionUnique(*textSec, bw::sig::kMissionTimerPartialPause.pattern);
    const auto kiMissionTickVa = bw::ScanPeFileSectionUnique(*textSec, bw::sig::kKiMissionTick.pattern);
    const auto landscapeTickVa = bw::ScanPeFileSectionUnique(*textSec, bw::sig::kLandscapeTick.pattern);
    const auto weatherTickVa = bw::ScanPeFileSectionUnique(*textSec, bw::sig::kWeatherTick.pattern);
    const auto globalEffectsTickVa = bw::ScanPeFileSectionUnique(*textSec, bw::sig::kGlobalEffectsTick.pattern);
    const auto missionStartFinalVa = bw::ScanPeFileSectionUnique(*textSec, bw::sig::kMissionStartFinal.pattern);
    EXPECT(pauseSpCallBlockVa.has_value());
    EXPECT(pauseSpMpBranchVa.has_value());
    EXPECT(missionCmdFwdVa.has_value());
    EXPECT(missionTimerPauseVa.has_value());
    EXPECT(kiMissionTickVa.has_value());
    EXPECT(landscapeTickVa.has_value());
    EXPECT(weatherTickVa.has_value());
    EXPECT(globalEffectsTickVa.has_value());
    EXPECT(missionStartFinalVa.has_value());

    const uint64_t textBaseVa =
        static_cast<uint64_t>(textSec->imageBase) + static_cast<uint64_t>(textSec->virtualAddress);
    const uint64_t dataBaseVa =
        static_cast<uint64_t>(dataSec->imageBase) + static_cast<uint64_t>(dataSec->virtualAddress);

    if (pauseSpCallBlockVa && pauseSpMpBranchVa && missionCmdFwdVa) {
        EXPECT(*pauseSpCallBlockVa == *pauseSpMpBranchVa + static_cast<uint32_t>(bw::sig::kPauseSpMpSpBlockOffset));

        const size_t callIdx =
            static_cast<size_t>((*pauseSpCallBlockVa - textBaseVa) + bw::sig::kPauseSpCallOffset);
        EXPECT(callIdx + 5 <= textSec->bytes.size());
        if (callIdx + 5 <= textSec->bytes.size()) {
            const auto decodedFwd = bw::DecodeRel32CallTarget(
                textSec->bytes.data() + callIdx,
                textSec->bytes.size() - callIdx,
                static_cast<uintptr_t>(*pauseSpCallBlockVa + bw::sig::kPauseSpCallOffset)
            );
            EXPECT(decodedFwd.has_value() && *decodedFwd == static_cast<uintptr_t>(*missionCmdFwdVa));
        }

        const size_t branchIdx = static_cast<size_t>(*pauseSpMpBranchVa - textBaseVa);
        EXPECT(branchIdx + bw::sig::kPauseSpMpIsMultiplayerNextOffset <= textSec->bytes.size());
        if (branchIdx + bw::sig::kPauseSpMpIsMultiplayerNextOffset <= textSec->bytes.size()) {
            const auto spMp = bw::ResolvePauseSpMpTargets(
                textSec->bytes.data() + branchIdx,
                textSec->bytes.size() - branchIdx,
                static_cast<uintptr_t>(*pauseSpMpBranchVa)
            );
            EXPECT(spMp.has_value());
            if (spMp) {
                // g_network global pointer slot must lie in .data.
                EXPECT(spMp->networkGlobalPtrAddr >= dataBaseVa);
                EXPECT(spMp->networkGlobalPtrAddr < dataBaseVa + dataSec->bytes.size());

                // Network::IsMultiplayer must lie in .text and match "mov al, [ecx+0x5F1]; ret".
                EXPECT(spMp->isMultiplayerAddr >= textBaseVa);
                const size_t mpIdx = static_cast<size_t>(spMp->isMultiplayerAddr - textBaseVa);
                EXPECT(mpIdx + 7 <= textSec->bytes.size());
                if (mpIdx + 7 <= textSec->bytes.size()) {
                    const uint8_t expectedIsMp[7] = {0x8A, 0x81, 0xF1, 0x05, 0x00, 0x00, 0xC3};
                    EXPECT(std::memcmp(textSec->bytes.data() + mpIdx, expectedIsMp, sizeof(expectedIsMp)) == 0);
                }
            }
        }
    }

    if (missionTimerPauseVa) {
        const size_t timerIdx = static_cast<size_t>(*missionTimerPauseVa - textBaseVa);
        EXPECT(timerIdx + bw::sig::kMissionTimerPartialPauseReturnOffset <= textSec->bytes.size());
        if (timerIdx + bw::sig::kMissionTimerPartialPauseReturnOffset <= textSec->bytes.size()) {
            const auto timer = bw::ResolveMissionTimerPauseTargets(
                textSec->bytes.data() + timerIdx,
                textSec->bytes.size() - timerIdx,
                static_cast<uintptr_t>(*missionTimerPauseVa)
            );
            EXPECT(timer.has_value());
            if (timer) {
                EXPECT(timer->timerReturnAddr ==
                       static_cast<uintptr_t>(*missionTimerPauseVa + bw::sig::kMissionTimerPartialPauseReturnOffset));
                EXPECT(timer->isPartialPausedAddr >= textBaseVa);
                const size_t ppIdx = static_cast<size_t>(timer->isPartialPausedAddr - textBaseVa);
                EXPECT(ppIdx + 14 <= textSec->bytes.size());
                if (ppIdx + 14 <= textSec->bytes.size()) {
                    // mov eax, [ecx+0x250]; test eax, eax; jz +4; mov al, [eax+0x11]; ret
                    const uint8_t expectedIsPp[14] = {
                        0x8B, 0x81, 0x50, 0x02, 0x00, 0x00,
                        0x85, 0xC0, 0x74, 0x04,
                        0x8A, 0x40, 0x11, 0xC3
                    };
                    EXPECT(std::memcmp(textSec->bytes.data() + ppIdx, expectedIsPp, sizeof(expectedIsPp)) == 0);
                }
            }
        }
    }

    // Verify Slice 3A (REQ-10a): all 145 x87 disp32 sites (opcode + original .rdata VA + float value),
    // exclusion of 0x6418EF, HandleMessage -> EventDispatcher 4 call sites, InitializeFonts CreateFontA
    // mov + 9 Tahoma call sites, and RENDER_CLEAR_CALL D3DCLEAR_ZBUFFER byte (6A 02).
    {
        const uint64_t rdataBaseVa =
            static_cast<uint64_t>(rdataSec->imageBase) + static_cast<uint64_t>(rdataSec->virtualAddress);

        // 1. All 145 whitelisted x87 disp32 sites across all 22 groups.
        size_t verifiedX87Count = 0;
        for (const bw::WidescreenX87Group& group : bw::GetWidescreenX87Groups()) {
            const auto matchVa = bw::ScanPeFileSectionUnique(*textSec, group.signature->pattern);
            EXPECT(matchVa.has_value());
            if (!matchVa) continue;

            const uint32_t entryVa =
                static_cast<uint32_t>(static_cast<int64_t>(*matchVa) + static_cast<int64_t>(group.entryDelta));
            for (size_t i = 0; i < group.siteCount; ++i) {
                const bw::X87OperandSite& site = group.sites[i];
                const uint32_t instrVa = entryVa + site.offset;

                // Explicitly excluded site 0x6418EF must NEVER appear in the patch table.
                EXPECT(instrVa != bw::kExcludedPhysicalHeightScaleVa);
                EXPECT(instrVa >= textBaseVa);

                const size_t idx = static_cast<size_t>(instrVa - textBaseVa);
                EXPECT(idx + 6 <= textSec->bytes.size());
                if (idx + 6 > textSec->bytes.size()) continue;

                const uint32_t expectedRdataVa = bw::ExpectedStockRdataVa(site.field);
                const bool instrOk = bw::VerifyX87Disp32Instruction(
                    textSec->bytes.data() + idx,
                    textSec->bytes.size() - idx,
                    site.opcode0,
                    site.opcode1,
                    expectedRdataVa
                );
                if (!instrOk) {
                    std::fprintf(
                        stderr,
                        "FAIL: [%s] x87 mismatch at %s+0x%X (VA=0x%08X, expected %02X %02X [0x%08X])\n",
                        buildLabel,
                        group.name,
                        static_cast<unsigned>(site.offset),
                        static_cast<unsigned>(instrVa),
                        static_cast<unsigned>(site.opcode0),
                        static_cast<unsigned>(site.opcode1),
                        static_cast<unsigned>(expectedRdataVa)
                    );
                    ++g_failures;
                }

                // Verify the target .rdata float constant value itself.
                EXPECT(expectedRdataVa >= rdataBaseVa);
                const size_t rdataIdx = static_cast<size_t>(expectedRdataVa - rdataBaseVa);
                EXPECT(rdataIdx + 4 <= rdataSec->bytes.size());
                if (rdataIdx + 4 <= rdataSec->bytes.size()) {
                    float actualVal = 0.0f;
                    std::memcpy(&actualVal, rdataSec->bytes.data() + rdataIdx, sizeof(actualVal));
                    const float expectedVal = bw::ExpectedStockFloatValue(site.field);
                    EXPECT(std::fabs(actualVal - expectedVal) < 1e-6f);
                }

                ++verifiedX87Count;
            }
        }
        EXPECT(verifiedX87Count == 146u);

        // 1b. Font glyph X-origin bug site (CDXFont::FormatLine 0x00631ED5):
        //     unique match + BuildFontGlyphXOriginPatch preserves exact floor target.
        const auto fontGlyphVa = bw::ScanPeFileSectionUnique(*textSec, bw::sig::kFontGlyphXOrigin.pattern);
        EXPECT(fontGlyphVa.has_value());
        if (fontGlyphVa) {
            const size_t idx = static_cast<size_t>(*fontGlyphVa - textBaseVa);
            EXPECT(idx + bw::kFontGlyphXOriginPatchSize <= textSec->bytes.size());
            if (idx + bw::kFontGlyphXOriginPatchSize <= textSec->bytes.size()) {
                const uint8_t* const orig = textSec->bytes.data() + idx;
                std::array<uint8_t, bw::kFontGlyphXOriginPatchSize> patched{};
                EXPECT(bw::BuildFontGlyphXOriginPatch(orig, bw::kFontGlyphXOriginPatchSize, patched));

                const auto origTarget = bw::DecodeRel32CallTarget(
                    orig + 19u, 5u, static_cast<uintptr_t>(*fontGlyphVa + 19u));
                const auto patchedTarget = bw::DecodeRel32CallTarget(
                    patched.data() + 16u, 5u, static_cast<uintptr_t>(*fontGlyphVa + 16u));
                EXPECT(origTarget.has_value() && patchedTarget.has_value());
                EXPECT(*origTarget == *patchedTarget);
            }
        }

        // 2. All 4 HandleMessage -> EventDispatcher call sites decode directly to EVENT_DISPATCHER.
        const auto handleMsgVa = bw::ScanPeFileSectionUnique(*textSec, bw::sig::kMessageHandlerMinimize1.pattern);
        const auto eventDispVa = bw::ScanPeFileSectionUnique(*textSec, bw::sig::kEventDispatcher.pattern);
        EXPECT(handleMsgVa.has_value());
        EXPECT(eventDispVa.has_value());
        if (handleMsgVa && eventDispVa) {
            for (uintptr_t retOff : bw::sig::kHandleMessageEventDispatchReturnOffsets) {
                const uint32_t callVa = *handleMsgVa + static_cast<uint32_t>(retOff) - 5u;
                EXPECT(callVa >= textBaseVa);
                const size_t callIdx = static_cast<size_t>(callVa - textBaseVa);
                EXPECT(callIdx + 5 <= textSec->bytes.size());
                if (callIdx + 5 <= textSec->bytes.size()) {
                    const auto target = bw::DecodeRel32CallTarget(
                        textSec->bytes.data() + callIdx,
                        textSec->bytes.size() - callIdx,
                        static_cast<uintptr_t>(callVa)
                    );
                    EXPECT(target.has_value() && *target == static_cast<uintptr_t>(*eventDispVa));
                }
            }
        }

        // 3. InitializeFonts: +0x181 is "mov edi, [IAT CreateFontA]" and all 9 Tahoma return sites follow "FF D7".
        const auto initFontsVa = bw::ScanPeFileSectionUnique(*textSec, bw::sig::kInitializeFonts.pattern);
        EXPECT(initFontsVa.has_value());
        if (initFontsVa) {
            const size_t movIdx = static_cast<size_t>(
                (*initFontsVa - textBaseVa) + bw::sig::kInitializeFontsCreateFontMovOffset);
            EXPECT(movIdx + 6 <= textSec->bytes.size());
            if (movIdx + 6 <= textSec->bytes.size()) {
                const auto iatSlot = bw::VerifyCreateFontMovSite(
                    textSec->bytes.data() + movIdx, textSec->bytes.size() - movIdx);
                EXPECT(iatSlot.has_value() && *iatSlot == 0x007B6054u);
            }

            for (const bw::TahomaFontSite& site : bw::kTahomaFontSites) {
                const size_t callIdx = static_cast<size_t>(
                    (*initFontsVa - textBaseVa) + site.returnOffset - 2u);
                EXPECT(callIdx + 2 <= textSec->bytes.size());
                if (callIdx + 2 <= textSec->bytes.size()) {
                    EXPECT(textSec->bytes[callIdx] == 0xFFu && textSec->bytes[callIdx + 1] == 0xD7u);
                }
            }
        }

        // 4. RENDER_CLEAR_CALL + 0x11 is "6A 02" (push D3DCLEAR_ZBUFFER).
        const auto renderClearVa = bw::ScanPeFileSectionUnique(*textSec, bw::sig::kRenderClearCall.pattern);
        EXPECT(renderClearVa.has_value());
        if (renderClearVa) {
            const size_t pushIdx = static_cast<size_t>(
                (*renderClearVa - textBaseVa) + bw::sig::kRenderClearPushOpcodeOffset);
            EXPECT(pushIdx + 2 <= textSec->bytes.size());
            if (pushIdx + 2 <= textSec->bytes.size()) {
                EXPECT(bw::VerifyRenderClearPushSite(
                    textSec->bytes.data() + pushIdx, textSec->bytes.size() - pushIdx));
            }
        }
    }

    // Verify Slice 3B Parts 1 & 2 (REQ-10b): all 10 signatures, all 5 root CUIContainer::Init
    // E8 call-site RVAs resolving directly to CONTAINER_INIT, and indirect vtable call offsets.
    {
        const auto containerInitVa = bw::ScanPeFileSectionUnique(*textSec, bw::sig::kContainerInit.pattern);
        const auto rootRenderVa = bw::ScanPeFileSectionUnique(*textSec, bw::sig::kRootRender.pattern);
        const auto hardcodedClipVa = bw::ScanPeFileSectionUnique(*textSec, bw::sig::kHardcodedRootClip.pattern);
        const auto uiSetPosVa = bw::ScanPeFileSectionUnique(*textSec, bw::sig::kUiSetPos.pattern);
        const auto uiSetSizeVa = bw::ScanPeFileSectionUnique(*textSec, bw::sig::kUiSetSize.pattern);
        const auto overlay264Va = bw::ScanPeFileSectionUnique(*textSec, bw::sig::kMissionOverlay264.pattern);
        const auto overlay268Va = bw::ScanPeFileSectionUnique(*textSec, bw::sig::kMissionOverlay268.pattern);
        const auto dragLayerSizeVa = bw::ScanPeFileSectionUnique(*textSec, bw::sig::kDragLayerSize.pattern);
        const auto dragInitSetPosVa = bw::ScanPeFileSectionUnique(*textSec, bw::sig::kDragInitSetPos.pattern);
        const auto dragMoveSetPosVa = bw::ScanPeFileSectionUnique(*textSec, bw::sig::kDragMoveSetPos.pattern);

        EXPECT(containerInitVa.has_value());
        EXPECT(rootRenderVa.has_value());
        EXPECT(hardcodedClipVa.has_value());
        EXPECT(uiSetPosVa.has_value());
        EXPECT(uiSetSizeVa.has_value());
        EXPECT(overlay264Va.has_value());
        EXPECT(overlay268Va.has_value());
        EXPECT(dragLayerSizeVa.has_value());
        EXPECT(dragInitSetPosVa.has_value());
        EXPECT(dragMoveSetPosVa.has_value());

        // 1. All 5 root CUIContainer::Init call sites: byte at (RVA - 5) is 0xE8 targeting CONTAINER_INIT.
        if (containerInitVa) {
            for (const bw::RootInitSiteSpec& spec : bw::kRootInitSiteSpecs) {
                const uint32_t retVa = textSec->imageBase + spec.returnRva;
                const uint32_t callVa = retVa - 5u;
                EXPECT(callVa >= textBaseVa);
                const size_t callIdx = static_cast<size_t>(callVa - textBaseVa);
                EXPECT(callIdx + 5 <= textSec->bytes.size());
                if (callIdx + 5 <= textSec->bytes.size()) {
                    const bool ok = bw::VerifyRootInitCallSite(
                        textSec->bytes.data() + callIdx,
                        textSec->bytes.size() - callIdx,
                        static_cast<uintptr_t>(retVa),
                        static_cast<uintptr_t>(*containerInitVa)
                    );
                    if (!ok) {
                        std::fprintf(
                            stderr,
                            "FAIL: [%s] root init site %s (RVA=0x%08X) did not target CONTAINER_INIT (0x%08X)\n",
                            buildLabel,
                            spec.name,
                            static_cast<unsigned>(spec.returnRva),
                            static_cast<unsigned>(*containerInitVa)
                        );
                        ++g_failures;
                    }
                }
            }
        }

        // 2. Verify all 6 return-address-scoped 3-byte vtable calls (FF 5x slot).
        auto verifyVtableCall3 = [&](std::optional<uint32_t> siteVa,
                                     uintptr_t callOff,
                                     uintptr_t retOff,
                                     uint8_t b0,
                                     uint8_t b1,
                                     uint8_t b2) {
            EXPECT(siteVa.has_value());
            EXPECT(retOff == callOff + 3u);
            if (!siteVa) return;
            const size_t idx = static_cast<size_t>((*siteVa - textBaseVa) + callOff);
            EXPECT(idx + 3 <= textSec->bytes.size());
            if (idx + 3 <= textSec->bytes.size()) {
                EXPECT(textSec->bytes[idx] == b0 &&
                       textSec->bytes[idx + 1] == b1 &&
                       textSec->bytes[idx + 2] == b2);
            }
        };

        verifyVtableCall3(
            hardcodedClipVa,
            bw::sig::kHardcodedRootClipCallOffset,
            bw::sig::kHardcodedRootClipReturnOffset,
            0xFFu, 0x52u, 0x78u
        );
        verifyVtableCall3(
            overlay264Va,
            bw::sig::kMissionOverlay264CallOffset,
            bw::sig::kMissionOverlay264ReturnOffset,
            0xFFu, 0x50u, 0x10u
        );
        verifyVtableCall3(
            overlay268Va,
            bw::sig::kMissionOverlay268CallOffset,
            bw::sig::kMissionOverlay268ReturnOffset,
            0xFFu, 0x50u, 0x10u
        );
        verifyVtableCall3(
            dragLayerSizeVa,
            bw::sig::kDragLayerSizeCallOffset,
            bw::sig::kDragLayerSizeReturnOffset,
            0xFFu, 0x52u, 0x10u
        );
        verifyVtableCall3(
            dragInitSetPosVa,
            bw::sig::kDragInitSetPosCallOffset,
            bw::sig::kDragInitSetPosReturnOffset,
            0xFFu, 0x52u, 0x0Cu
        );
        verifyVtableCall3(
            dragMoveSetPosVa,
            bw::sig::kDragMoveSetPosCallOffset,
            bw::sig::kDragMoveSetPosReturnOffset,
            0xFFu, 0x52u, 0x0Cu
        );

        // 3. Verify MovieStripeOut bottom bar SetPos site (0x004E339A) and UIObject::StartSlideAnim (0x0069AC90).
        const auto movieOutVa = bw::ScanPeFileSectionUnique(*textSec, bw::sig::kMovieStripeOutBottom.pattern);
        const auto startSlideVa = bw::ScanPeFileSectionUnique(*textSec, bw::sig::kUiStartSlideAnim.pattern);
        EXPECT(movieOutVa.has_value());
        EXPECT(startSlideVa.has_value());
        verifyVtableCall3(
            movieOutVa,
            bw::sig::kMovieStripeOutBottomCallOffset,
            bw::sig::kMovieStripeOutBottomReturnOffset,
            0xFFu, 0x52u, 0x0Cu
        );
        if (startSlideVa) {
            // Confirm hardcoded 600/800 constants inside UIObject::StartSlideAnim modes 5/3/1.
            const size_t baseIdx = static_cast<size_t>(*startSlideVa - textBaseVa);
            EXPECT(baseIdx + 0xB0u <= textSec->bytes.size());
            if (baseIdx + 0xB0u <= textSec->bytes.size()) {
                // +0x5D (0x69ACED): D8 2D 54 69 7C 00 -> fsubr dword ptr [0x007C6954] (600.0f)
                EXPECT(bw::VerifyX87Disp32Instruction(
                    textSec->bytes.data() + baseIdx + 0x5Du, 6u, 0xD8u, 0x2Du, 0x007C6954u));
                // +0x82 (0x69AD12): C7 44 24 04 00 00 16 44 -> mov [esp+4], 600.0f
                EXPECT(textSec->bytes[baseIdx + 0x86u] == 0x00u &&
                       textSec->bytes[baseIdx + 0x87u] == 0x00u &&
                       textSec->bytes[baseIdx + 0x88u] == 0x16u &&
                       textSec->bytes[baseIdx + 0x89u] == 0x44u);
                // +0xA5 (0x69AD35): C7 44 24 08 00 00 48 44 -> mov [esp+8], 800.0f
                EXPECT(textSec->bytes[baseIdx + 0xA9u] == 0x00u &&
                       textSec->bytes[baseIdx + 0xAAu] == 0x00u &&
                       textSec->bytes[baseIdx + 0xABu] == 0x48u &&
                       textSec->bytes[baseIdx + 0xACu] == 0x44u);
            }
        }
    }

    // Verify Slice 3B Part 3 (REQ-10c): MISSION_LAYOUT_LOAD_CALL 1:1 signature and
    // E8 rel32 target resolution to LayoutLoad (0x006A0F60 in RU & EN) + prologue check.
    {
        const auto missionLayoutCallVa =
            bw::ScanPeFileSectionUnique(*textSec, bw::sig::kMissionLayoutLoadCall.pattern);
        EXPECT(missionLayoutCallVa.has_value());
        EXPECT(bw::sig::kMissionLayoutLoadReturnOffset == bw::sig::kMissionLayoutLoadCallOffset + 5u);
        if (missionLayoutCallVa) {
            EXPECT(*missionLayoutCallVa >= textBaseVa);
            const size_t siteIdx = static_cast<size_t>(*missionLayoutCallVa - textBaseVa);
            EXPECT(siteIdx + bw::sig::kMissionLayoutLoadReturnOffset <= textSec->bytes.size());
            if (siteIdx + bw::sig::kMissionLayoutLoadReturnOffset <= textSec->bytes.size()) {
                const auto targets = bw::ResolveMissionLayoutLoadTargets(
                    textSec->bytes.data() + siteIdx,
                    textSec->bytes.size() - siteIdx,
                    static_cast<uintptr_t>(*missionLayoutCallVa)
                );
                EXPECT(targets.has_value());
                if (targets) {
                    EXPECT(targets->returnAddr ==
                           static_cast<uintptr_t>(*missionLayoutCallVa + bw::sig::kMissionLayoutLoadReturnOffset));
                    EXPECT(targets->layoutLoadAddr >= textBaseVa);
                    const size_t loadIdx = static_cast<size_t>(targets->layoutLoadAddr - textBaseVa);
                    EXPECT(loadIdx + 11 <= textSec->bytes.size());
                    if (loadIdx + 11 <= textSec->bytes.size()) {
                        // mov edx, [esp+4]; mov eax, [ecx]; push esi; push edx; call [eax+4]
                        const uint8_t expectedPrologue[11] = {
                            0x8B, 0x54, 0x24, 0x04,
                            0x8B, 0x01,
                            0x56, 0x52,
                            0xFF, 0x50, 0x04
                        };
                        EXPECT(std::memcmp(
                            textSec->bytes.data() + loadIdx,
                            expectedPrologue,
                            sizeof(expectedPrologue)) == 0);
                    }
                }
            }
        }
    }

    // Verify Stage 2 Slice 3 (REQ-8 / REQ-10): all 5 render-pass bridge & stock shadow RTT
    // signatures resolve 1:1 uniquely at identical VAs on both RU and EN v1.1.2.178 binaries.
    {
        const auto missionRenderVa = bw::ScanPeFileSectionUnique(*textSec, bw::sig::kMissionRender.pattern);
        const auto bunkerRenderVa = bw::ScanPeFileSectionUnique(*textSec, bw::sig::kBunkerRender.pattern);
        const auto startRenderVa = bw::ScanPeFileSectionUnique(*textSec, bw::sig::kStartRender.pattern);
        const auto startSkyCallSiteVa = bw::ScanPeFileSectionUnique(*textSec, bw::sig::kStartSkyCallSite.pattern);
        const auto landscapeRenderVa = bw::ScanPeFileSectionUnique(*textSec, bw::sig::kLandscapeRender.pattern);
        const auto stockShadowRttGenVa = bw::ScanPeFileSectionUnique(*textSec, bw::sig::kStockShadowRttGen.pattern);

        EXPECT(missionRenderVa.has_value() && *missionRenderVa == 0x005E9490u);
        EXPECT(bunkerRenderVa.has_value() && *bunkerRenderVa == 0x00517770u);
        EXPECT(startRenderVa.has_value() && *startRenderVa == 0x00609910u);
        EXPECT(startSkyCallSiteVa.has_value() &&
               *startSkyCallSiteVa == 0x00609910u + bw::sig::kStartRenderSkyCallOffset);
        EXPECT(landscapeRenderVa.has_value() && *landscapeRenderVa == 0x00685FB0u);
        EXPECT(stockShadowRttGenVa.has_value() && *stockShadowRttGenVa == 0x0066DD40u);

        // Verify Stage 1 Polish (S1-12): RU+EN PE32 decoding of CStartSky::Render (0x6C99E0)
        // and global IDirect3DDevice7** (0x875B04 RU / 0x875B14 EN), plus post-MinHook resilience
        // and tampered-buffer rejection on the real retail .text image.
        if (startRenderVa && startSkyCallSiteVa) {
            const auto skyBindings = bw::ResolveStartSkyBindings(
                textSec->bytes.data(),
                textSec->bytes.size(),
                static_cast<uintptr_t>(textBaseVa),
                static_cast<uintptr_t>(*startRenderVa)
            );
            EXPECT(skyBindings.has_value());
            if (skyBindings) {
                const uintptr_t expectedDeviceGlobal = expectSimonSchusterLogo ? 0x00875B14u : 0x00875B04u;
                EXPECT(skyBindings->startSkyRenderAddr == 0x006C99E0u);
                EXPECT(skyBindings->d3dDeviceGlobalAddr == expectedDeviceGlobal);

                // Verify post-MinHook resilience: overwrite CY2KStart::Render +0x00..+0x04 with E9 jmp
                // and verify kStartSkyCallSite + ResolveStartSkyBindings still succeed 1:1.
                bw::PeFileSection hookedText = *textSec;
                const size_t startIdx = static_cast<size_t>(*startRenderVa - textBaseVa);
                hookedText.bytes[startIdx + 0u] = 0xE9u;
                hookedText.bytes[startIdx + 1u] = 0x11u;
                hookedText.bytes[startIdx + 2u] = 0x22u;
                hookedText.bytes[startIdx + 3u] = 0x33u;
                hookedText.bytes[startIdx + 4u] = 0x44u;
                const auto postHookCallSiteVa =
                    bw::ScanPeFileSectionUnique(hookedText, bw::sig::kStartSkyCallSite.pattern);
                EXPECT(postHookCallSiteVa.has_value() && *postHookCallSiteVa == *startSkyCallSiteVa);
                const auto postHookBindings = bw::ResolveStartSkyBindings(
                    hookedText.bytes.data(),
                    hookedText.bytes.size(),
                    static_cast<uintptr_t>(textBaseVa),
                    static_cast<uintptr_t>(*postHookCallSiteVa - bw::sig::kStartRenderSkyCallOffset)
                );
                EXPECT(postHookBindings.has_value());
                if (postHookBindings) {
                    EXPECT(postHookBindings->startSkyRenderAddr == 0x006C99E0u);
                    EXPECT(postHookBindings->d3dDeviceGlobalAddr == expectedDeviceGlobal);
                }

                // Negative tampered-buffer checks on real retail .text bytes.
                bw::PeFileSection tamperedCall = *textSec;
                tamperedCall.bytes[startIdx + bw::sig::kStartRenderSkyCallOffset] = 0x90u;
                EXPECT(!bw::ResolveStartSkyBindings(
                    tamperedCall.bytes.data(),
                    tamperedCall.bytes.size(),
                    static_cast<uintptr_t>(textBaseVa),
                    static_cast<uintptr_t>(*startRenderVa)
                ).has_value());

                bw::PeFileSection tamperedDev = *textSec;
                const size_t skyIdx = static_cast<size_t>(skyBindings->startSkyRenderAddr - textBaseVa);
                tamperedDev.bytes[skyIdx + 0x172u] ^= 0xFFu;
                EXPECT(!bw::ResolveStartSkyBindings(
                    tamperedDev.bytes.data(),
                    tamperedDev.bytes.size(),
                    static_cast<uintptr_t>(textBaseVa),
                    static_cast<uintptr_t>(*startRenderVa)
                ).has_value());
            }
        }
    }

    // Verify Stage 3 (REQ-2): all 17 CRouter, FootprintCost, UnitPath, CharMove, and VehMove
    // AoB signatures resolve 1:1 uniquely at exact expected RU and EN VAs with zero VA collisions
    // against each other or against any existing Stage 1 & Stage 2 signature/hook target.
    {
        struct ExpectedStage3Sig {
            const bw::sig::SignatureSpec* spec;
            uint32_t ruVa;
            uint32_t enVa;
        };
        const ExpectedStage3Sig expectedStage3[17] = {
            {&bw::sig::kCRouterTick,            0x00672A20u, 0x00672A20u},
            {&bw::sig::kCRouterStartJob,        0x006738F0u, 0x006738F0u},
            {&bw::sig::kCRouterStep,            0x00673AE0u, 0x00673AE0u},
            {&bw::sig::kCRouterBeginSearch,     0x006760F0u, 0x006760F0u},
            {&bw::sig::kCRouterSearchSlice,     0x006761E0u, 0x006761E0u},
            {&bw::sig::kCRouterMoveCost,        0x00678D20u, 0x00678D20u},
            {&bw::sig::kCRouterBuildWaypoints,  0x0067CC80u, 0x0067CC80u},
            {&bw::sig::kCRouterDeliverPath,     0x0067D140u, 0x0067D140u},
            {&bw::sig::kFootprintCost,          0x006C42C0u, 0x006C42C0u},
            {&bw::sig::kUnitPathCalcSmoothPath, 0x006CA140u, 0x006CA140u},
            {&bw::sig::kCharMoveTick,           0x006ED4D0u, 0x006ED510u},
            {&bw::sig::kCharMoveTryNextSeg,     0x006EE040u, 0x006EE080u},
            {&bw::sig::kVehMoveTick,            0x00736ED0u, 0x00736F10u},
            {&bw::sig::kVehMoveMovement,        0x00737E20u, 0x00737E60u},
            {&bw::sig::kVehMoveAdvance,         0x007379F0u, 0x00737A30u},
            {&bw::sig::kVehMoveWait,            0x00739810u, 0x00739850u},
            {&bw::sig::kVehMoveInitSeg,         0x00739E20u, 0x00739E60u},
        };

        // Include dynamically resolved Stage 1/2 hook targets in the collision set as well.
        std::set<uint32_t> existingTargets = stage1And2TextVas;
        existingTargets.insert(0x004E70A0u); // Network::IsMultiplayer
        existingTargets.insert(0x005F06B0u); // Mission::IsPartialPaused
        existingTargets.insert(0x006A0F60u); // LayoutLoad
        existingTargets.insert(0x006C99E0u); // CStartSky::Render

        std::set<uint32_t> stage3Vas;
        for (const ExpectedStage3Sig& item : expectedStage3) {
            const auto count = bw::CountPeFileSectionMatches(*textSec, item.spec->pattern);
            const auto va = bw::ScanPeFileSectionUnique(*textSec, item.spec->pattern);
            const uint32_t expectedVa = expectSimonSchusterLogo ? item.enVa : item.ruVa;
            if (!count || *count != 1 || !va || *va != expectedVa) {
                std::fprintf(
                    stderr,
                    "FAIL: [%s] Stage 3 signature %s expected unique VA 0x%08X, got count=%s VA=0x%08X\n",
                    buildLabel,
                    item.spec->name,
                    static_cast<unsigned>(expectedVa),
                    count ? std::to_string(*count).c_str() : "invalid",
                    va ? static_cast<unsigned>(*va) : 0u
                );
                ++g_failures;
                continue;
            }
            // Zero VA collision against all existing Stage 1 & Stage 2 signatures/targets.
            EXPECT(existingTargets.find(*va) == existingTargets.end());
            // Zero duplicate VAs among the 17 Stage 3 signatures themselves.
            EXPECT(stage3Vas.insert(*va).second);
        }
        EXPECT(stage3Vas.size() == 17u);

        // Verify Stage 3 Slice 1 Task 2 (REQ-3): CRouter::Tick (0x672A20) internal layout +
        // StartJob/Step call targets, and CRouter::SearchSlice (0x6761E0) exact 26th-node-drop
        // bug-site bytes, footprint vtable calls, and all 7 internal helper targets on RU + EN.
        const auto routerTickVa = bw::ScanPeFileSectionUnique(*textSec, bw::sig::kCRouterTick.pattern);
        const auto searchSliceVa = bw::ScanPeFileSectionUnique(*textSec, bw::sig::kCRouterSearchSlice.pattern);
        EXPECT(routerTickVa.has_value() && *routerTickVa == 0x00672A20u);
        EXPECT(searchSliceVa.has_value() && *searchSliceVa == 0x006761E0u);

        if (routerTickVa && *routerTickVa >= textBaseVa) {
            const size_t tickIdx = static_cast<size_t>(*routerTickVa - textBaseVa);
            const auto tickBindings = bw::ResolveCRouterTickBindings(
                textSec->bytes.data() + tickIdx,
                textSec->bytes.size() - tickIdx,
                static_cast<uintptr_t>(*routerTickVa)
            );
            EXPECT(tickBindings.has_value());
            if (tickBindings) {
                EXPECT(tickBindings->startJobAddr == 0x006738F0u);
                EXPECT(tickBindings->stepAddr == 0x00673AE0u);
            }
        }

        if (searchSliceVa && *searchSliceVa >= textBaseVa) {
            const size_t sliceIdx = static_cast<size_t>(*searchSliceVa - textBaseVa);
            const auto sliceBindings = bw::ResolveSearchSliceBindings(
                textSec->bytes.data() + sliceIdx,
                textSec->bytes.size() - sliceIdx,
                static_cast<uintptr_t>(*searchSliceVa)
            );
            EXPECT(sliceBindings.has_value());
            if (sliceBindings) {
                EXPECT(sliceBindings->getOwnerUnitAddr == 0x006A7D10u);
                EXPECT(sliceBindings->nodeSetIsEmptyAddr == 0x0067D980u);
                EXPECT(sliceBindings->nodeSetTopAddr == 0x0067D5C0u);
                EXPECT(sliceBindings->nodeSetPopAddr == 0x0067D5D0u);
                EXPECT(sliceBindings->nodeSetPushAddr == 0x0067D6D0u);
                EXPECT(sliceBindings->expandSimpleAddr == 0x00678FC0u);
                EXPECT(sliceBindings->expandDirectionalAddr == 0x006763F0u);

                // Verify Stage 3 Slice 2 Task 2 (REQ-4): CRouter::BeginSearch (0x6760F0),
                // AdjustGoal (0x67BD40), SearchInit (0x67A180), RouterFootprintCost (0x678C10),
                // and MoveCost (0x678D20) decoding & ABI ret-size verification on RU + EN.
                const auto beginSearchVa = bw::ScanPeFileSectionUnique(*textSec, bw::sig::kCRouterBeginSearch.pattern);
                const auto moveCostVa = bw::ScanPeFileSectionUnique(*textSec, bw::sig::kCRouterMoveCost.pattern);
                EXPECT(beginSearchVa.has_value() && *beginSearchVa == 0x006760F0u);
                EXPECT(moveCostVa.has_value() && *moveCostVa == 0x00678D20u);

                if (beginSearchVa && moveCostVa) {
                    const auto beginBindings = bw::ResolveBeginSearchBindings(
                        textSec->bytes.data(),
                        textSec->bytes.size(),
                        static_cast<uintptr_t>(textBaseVa),
                        static_cast<uintptr_t>(*beginSearchVa),
                        static_cast<uintptr_t>(*searchSliceVa),
                        sliceBindings->expandSimpleAddr,
                        static_cast<uintptr_t>(*moveCostVa)
                    );
                    EXPECT(beginBindings.has_value());
                    if (beginBindings) {
                        EXPECT(beginBindings->beginSearchAddr == 0x006760F0u);
                        EXPECT(beginBindings->adjustGoalAddr == 0x0067BD40u);
                        EXPECT(beginBindings->searchInitAddr == 0x0067A180u);
                        EXPECT(beginBindings->searchSliceAddr == 0x006761E0u);
                        EXPECT(beginBindings->routerFootprintCostAddr == 0x00678C10u);
                        EXPECT(beginBindings->moveCostAddr == 0x00678D20u);

                        // Negative tampered-buffer checks on a copy of .text around CRouter code.
                        const uintptr_t regionStartVa = 0x00676000u;
                        const uintptr_t regionEndVa = 0x0067C100u;
                        const size_t regionStartOff = static_cast<size_t>(regionStartVa - textBaseVa);
                        const size_t regionLen = static_cast<size_t>(regionEndVa - regionStartVa);
                        if (regionStartOff + regionLen <= textSec->bytes.size()) {
                            std::vector<uint8_t> tampered(
                                textSec->bytes.begin() + static_cast<ptrdiff_t>(regionStartOff),
                                textSec->bytes.begin() + static_cast<ptrdiff_t>(regionStartOff + regionLen));

                            // Baseline slice succeeds.
                            EXPECT(bw::ResolveBeginSearchBindings(
                                tampered.data(), tampered.size(), regionStartVa,
                                static_cast<uintptr_t>(*beginSearchVa),
                                static_cast<uintptr_t>(*searchSliceVa),
                                sliceBindings->expandSimpleAddr,
                                static_cast<uintptr_t>(*moveCostVa)).has_value());

                            // Mismatched searchSliceVa cross-check must fail.
                            EXPECT(!bw::ResolveBeginSearchBindings(
                                tampered.data(), tampered.size(), regionStartVa,
                                static_cast<uintptr_t>(*beginSearchVa),
                                static_cast<uintptr_t>(*searchSliceVa) + 1u,
                                sliceBindings->expandSimpleAddr,
                                static_cast<uintptr_t>(*moveCostVa)).has_value());

                            auto checkTamperByte = [&](uintptr_t targetVa) {
                                const size_t idx = static_cast<size_t>(targetVa - regionStartVa);
                                const uint8_t saved = tampered[idx];
                                tampered[idx] = static_cast<uint8_t>(saved ^ 0xFFu);
                                EXPECT(!bw::ResolveBeginSearchBindings(
                                    tampered.data(), tampered.size(), regionStartVa,
                                    static_cast<uintptr_t>(*beginSearchVa),
                                    static_cast<uintptr_t>(*searchSliceVa),
                                    sliceBindings->expandSimpleAddr,
                                    static_cast<uintptr_t>(*moveCostVa)).has_value());
                                tampered[idx] = saved;
                            };

                            checkTamperByte(*beginSearchVa + bw::kBeginSearchRetOffset);
                            checkTamperByte(beginBindings->adjustGoalAddr + bw::kAdjustGoalRetOffset);
                            checkTamperByte(beginBindings->searchInitAddr + bw::kSearchInitEarlyRetOffset);
                            checkTamperByte(sliceBindings->expandSimpleAddr + bw::kExpandSimpleFootprintCall1Offset);
                            checkTamperByte(beginBindings->routerFootprintCostAddr + bw::kRouterFootprintCostRetOffset);
                            checkTamperByte(*moveCostVa + bw::kMoveCostRetOffset);
                        }
                    }
                }
            }
        }

        // Verify Stage 3 Slice 3 Task 2 (REQ-5 / REQ-6): MoveScript PE32 binding decoder on
        // BOTH RU and EN v1.1.2.178 (globalMapPtrAddr 0x880F88/0x880F98, objectLookupFn 0x688010,
        // isObjectTypeFn 0x57E910, H6 0x1F40 / 0x5D9F7391, H1/H2 retry & UnitPath cursor, H3/H5/H7).
        {
            const auto h3Va = bw::ScanPeFileSectionUnique(*textSec, bw::sig::kVehMoveTick.pattern);
            const auto h4Va = bw::ScanPeFileSectionUnique(*textSec, bw::sig::kVehMoveMovement.pattern);
            const auto h5Va = bw::ScanPeFileSectionUnique(*textSec, bw::sig::kVehMoveAdvance.pattern);
            const auto h6Va = bw::ScanPeFileSectionUnique(*textSec, bw::sig::kVehMoveWait.pattern);
            const auto h7Va = bw::ScanPeFileSectionUnique(*textSec, bw::sig::kVehMoveInitSeg.pattern);
            const auto h1Va = bw::ScanPeFileSectionUnique(*textSec, bw::sig::kCharMoveTick.pattern);
            const auto h2Va = bw::ScanPeFileSectionUnique(*textSec, bw::sig::kCharMoveTryNextSeg.pattern);

            EXPECT(h3Va.has_value() && h4Va.has_value() && h5Va.has_value() &&
                   h6Va.has_value() && h7Va.has_value() && h1Va.has_value() && h2Va.has_value());

            if (h3Va && h4Va && h5Va && h6Va && h7Va && h1Va && h2Va) {
                const auto msBindings = bw::ResolveMoveScriptBindings(
                    textSec->bytes.data(),
                    textSec->bytes.size(),
                    static_cast<uintptr_t>(textBaseVa),
                    static_cast<uintptr_t>(*h3Va),
                    static_cast<uintptr_t>(*h4Va),
                    static_cast<uintptr_t>(*h5Va),
                    static_cast<uintptr_t>(*h6Va),
                    static_cast<uintptr_t>(*h7Va),
                    static_cast<uintptr_t>(*h1Va),
                    static_cast<uintptr_t>(*h2Va)
                );
                EXPECT(msBindings.has_value());
                if (msBindings) {
                    const uint32_t expectedMapSlot = expectSimonSchusterLogo ? 0x00880F98u : 0x00880F88u;
                    EXPECT(msBindings->globalMapPtrAddr == expectedMapSlot);
                    EXPECT(msBindings->globalMapPtrAddr >= dataBaseVa);
                    EXPECT(msBindings->objectLookupAddr == 0x00688010u);
                    EXPECT(msBindings->isObjectTypeAddr == 0x0057E910u);
                    EXPECT(msBindings->vehMoveTickAddr == *h3Va);
                    EXPECT(msBindings->vehMoveMovementAddr == *h4Va);
                    EXPECT(msBindings->vehMoveAdvanceAddr == *h5Va);
                    EXPECT(msBindings->vehMoveWaitAddr == *h6Va);
                    EXPECT(msBindings->vehMoveInitSegAddr == *h7Va);
                    EXPECT(msBindings->charMoveTickAddr == *h1Va);
                    EXPECT(msBindings->charMoveTryNextSegAddr == *h2Va);

                    // Negative tampered-buffer checks on a copy of .text.
                    std::vector<uint8_t> tamperedText = textSec->bytes;
                    auto runDecode = [&]() {
                        return bw::ResolveMoveScriptBindings(
                            tamperedText.data(),
                            tamperedText.size(),
                            static_cast<uintptr_t>(textBaseVa),
                            static_cast<uintptr_t>(*h3Va),
                            static_cast<uintptr_t>(*h4Va),
                            static_cast<uintptr_t>(*h5Va),
                            static_cast<uintptr_t>(*h6Va),
                            static_cast<uintptr_t>(*h7Va),
                            static_cast<uintptr_t>(*h1Va),
                            static_cast<uintptr_t>(*h2Va)
                        );
                    };

                    // Baseline copy succeeds.
                    EXPECT(runDecode().has_value());

                    // Cross-check mismatches must fail.
                    EXPECT(!bw::ResolveMoveScriptBindings(
                        tamperedText.data(), tamperedText.size(), static_cast<uintptr_t>(textBaseVa),
                        static_cast<uintptr_t>(*h3Va), static_cast<uintptr_t>(*h4Va),
                        static_cast<uintptr_t>(*h5Va), static_cast<uintptr_t>(*h6Va + 1u),
                        static_cast<uintptr_t>(*h7Va), static_cast<uintptr_t>(*h1Va),
                        static_cast<uintptr_t>(*h2Va)).has_value());
                    EXPECT(!bw::ResolveMoveScriptBindings(
                        tamperedText.data(), tamperedText.size(), static_cast<uintptr_t>(textBaseVa),
                        static_cast<uintptr_t>(*h3Va), static_cast<uintptr_t>(*h4Va),
                        static_cast<uintptr_t>(*h5Va), static_cast<uintptr_t>(*h6Va),
                        static_cast<uintptr_t>(*h7Va), static_cast<uintptr_t>(*h1Va),
                        static_cast<uintptr_t>(*h2Va + 1u)).has_value());

                    auto checkMsTamperByte = [&](uintptr_t targetVa) {
                        const size_t idx = static_cast<size_t>(targetVa - textBaseVa);
                        EXPECT(idx < tamperedText.size());
                        if (idx >= tamperedText.size()) {
                            return;
                        }
                        const uint8_t saved = tamperedText[idx];
                        tamperedText[idx] = static_cast<uint8_t>(saved ^ 0xFFu);
                        EXPECT(!runDecode().has_value());
                        tamperedText[idx] = saved;
                    };

                    checkMsTamperByte(*h4Va + bw::kVehMoveMovementDynMaskTestOffset + 4u);
                    checkMsTamperByte(*h4Va + bw::kVehMoveMovementMapLoad2Offset + 2u);
                    checkMsTamperByte(*h4Va + bw::kVehMoveMovementObjLookupCallOffset + 1u);
                    checkMsTamperByte(*h4Va + bw::kVehMoveMovementIsTypeCall2Offset + 1u);
                    checkMsTamperByte(msBindings->objectLookupAddr + bw::kObjectLookupRet1Offset);
                    checkMsTamperByte(msBindings->isObjectTypeAddr + bw::kIsObjectTypeRet1Offset);
                    checkMsTamperByte(*h6Va + bw::kVehMoveWaitTimeoutCmpOffset + 2u);
                    checkMsTamperByte(*h6Va + bw::kVehMoveWaitDiv700AOffset + 1u);
                    checkMsTamperByte(*h3Va + bw::kVehMoveTickWaitCallOffset + 1u);
                    checkMsTamperByte(*h5Va + bw::kVehMoveAdvanceBackwardCmpOffset + 2u);
                    checkMsTamperByte(*h7Va + bw::kVehMoveInitSegSegStoreOffset + 2u);
                    checkMsTamperByte(*h1Va + bw::kCharMoveTickRetryTimerLoadOffset + 2u);
                    checkMsTamperByte(*h2Va + bw::kCharMoveTryNextRetryStoreOffset + 2u);
                }
            }
        }

        // Verify Stage 4 Slice 1 (REQ-1 / REQ-7): WorldGeometryEnd & WorldEnd boundary anchors
        // and clean function detour targets resolve 1:1 uniquely on BOTH RU and EN with zero
        // collisions against Stage 1-3 signatures/targets and verified call-site/ABI layout.
        {
            struct ExpectedStage4Sig {
                const bw::sig::SignatureSpec* spec;
                uint32_t expectedVa;
            };
            const ExpectedStage4Sig expectedStage4[7] = {
                {&bw::sig::kMissionWorldGeometryEnd, 0x005E9577u},
                {&bw::sig::kMissionWorldEnd,         0x005E95DAu},
                {&bw::sig::kBunkerWorldGeometryEnd,  0x005177EAu},
                {&bw::sig::kBunkerWorldEnd,          0x005177F3u},
                {&bw::sig::kLandscapeRenderPass2,    0x00686130u},
                {&bw::sig::kGuiRender,               0x006AC500u},
                {&bw::sig::kMissionSelectorRender,   0x00606710u},
            };

            std::set<uint32_t> priorTargets = existingTargets;
            priorTargets.insert(stage3Vas.begin(), stage3Vas.end());

            std::set<uint32_t> stage4Vas;
            for (const ExpectedStage4Sig& item : expectedStage4) {
                const auto count = bw::CountPeFileSectionMatches(*textSec, item.spec->pattern);
                const auto va = bw::ScanPeFileSectionUnique(*textSec, item.spec->pattern);
                if (!count || *count != 1 || !va || *va != item.expectedVa) {
                    std::fprintf(
                        stderr,
                        "FAIL: [%s] Stage 4 signature %s expected unique VA 0x%08X, got count=%s VA=0x%08X\n",
                        buildLabel,
                        item.spec->name,
                        static_cast<unsigned>(item.expectedVa),
                        count ? std::to_string(*count).c_str() : "invalid",
                        va ? static_cast<unsigned>(*va) : 0u
                    );
                    ++g_failures;
                    continue;
                }
                EXPECT(priorTargets.find(*va) == priorTargets.end());
                EXPECT(stage4Vas.insert(*va).second);
            }
            EXPECT(stage4Vas.size() == 7u);

            // Stage 4 Slice 1 Task 2 (REQ-2 / REQ-7): Dynamic light FX harvesters resolve 1:1
            // uniquely on BOTH RU and EN with zero collisions against prior signatures.
            const ExpectedStage4Sig expectedStage4Lights[8] = {
                {&bw::sig::kFxLight27Render,         0x00691600u},
                {&bw::sig::kFxLight27Load,           0x00691B80u},
                {&bw::sig::kFxLight29Render,         0x00691F90u},
                {&bw::sig::kFxParticleWrapperRender, 0x00689D60u},
                {&bw::sig::kFxParticleRenderCallSite,0x0068A05Cu},
                {&bw::sig::kFxFireShape01Render,     0x0068F3A0u},
                {&bw::sig::kFxEx01Render,            0x0068C310u},
                {&bw::sig::kWeaponFlashToggle,       0x005E4B70u},
            };

            std::set<uint32_t> stage4LightVas;
            for (const ExpectedStage4Sig& item : expectedStage4Lights) {
                const auto count = bw::CountPeFileSectionMatches(*textSec, item.spec->pattern);
                const auto va = bw::ScanPeFileSectionUnique(*textSec, item.spec->pattern);
                if (!count || *count != 1 || !va || *va != item.expectedVa) {
                    std::fprintf(
                        stderr,
                        "FAIL: [%s] Stage 4 FX signature %s expected unique VA 0x%08X, got count=%s VA=0x%08X\n",
                        buildLabel,
                        item.spec->name,
                        static_cast<unsigned>(item.expectedVa),
                        count ? std::to_string(*count).c_str() : "invalid",
                        va ? static_cast<unsigned>(*va) : 0u
                    );
                    ++g_failures;
                    continue;
                }
                EXPECT(priorTargets.find(*va) == priorTargets.end());
                EXPECT(stage4Vas.find(*va) == stage4Vas.end());
                EXPECT(stage4LightVas.insert(*va).second);
            }
            EXPECT(stage4LightVas.size() == 8u);

            // Verify particle wrapper call-site 0x68A05C decodes E8 target -> CDXFXParticleSystem::Render (0x650130).
            {
                const size_t callIdx = static_cast<size_t>(0x0068A05Cu - textBaseVa);
                EXPECT(callIdx + 10u < textSec->bytes.size());
                EXPECT(textSec->bytes[callIdx + 3u] == 0xE8u);
                int32_t psRel32 = 0;
                std::memcpy(&psRel32, &textSec->bytes[callIdx + 4u], sizeof(int32_t));
                const uint32_t psTarget = static_cast<uint32_t>(
                    static_cast<int64_t>(0x0068A05Cu + 8u) + static_cast<int64_t>(psRel32)
                );
                EXPECT(psTarget == 0x00650130u);
            }

            // Stage 4 Slice 2 Task 1 (REQ-4 / REQ-7): CEdit focus guard & modern controls AoBs
            // resolve 1:1 uniquely on BOTH RU and EN with zero collisions against prior signatures,
            // cross-check 0x00865820 keymap table VA, and validate real 67-entry table integrity.
            const ExpectedStage4Sig expectedStage4Controls[6] = {
                {&bw::sig::kEditFocusGain,     0x0069D930u},
                {&bw::sig::kEditFocusLoss,     0x0069D9A0u},
                {&bw::sig::kEditDestructor,    0x0069CFB0u},
                {&bw::sig::kKeymapGetDefaults, 0x006C65F0u},
                {&bw::sig::kKeymapLoadTable,   0x006C7170u},
                {&bw::sig::kKeymapLoad,        0x006C6FD0u},
            };

            std::set<uint32_t> stage4CtrlVas;
            for (const ExpectedStage4Sig& item : expectedStage4Controls) {
                const auto count = bw::CountPeFileSectionMatches(*textSec, item.spec->pattern);
                const auto va = bw::ScanPeFileSectionUnique(*textSec, item.spec->pattern);
                if (!count || *count != 1 || !va || *va != item.expectedVa) {
                    std::fprintf(
                        stderr,
                        "FAIL: [%s] Stage 4 Controls signature %s expected unique VA 0x%08X, got count=%s VA=0x%08X\n",
                        buildLabel,
                        item.spec->name,
                        static_cast<unsigned>(item.expectedVa),
                        count ? std::to_string(*count).c_str() : "invalid",
                        va ? static_cast<unsigned>(*va) : 0u
                    );
                    ++g_failures;
                    continue;
                }
                EXPECT(priorTargets.find(*va) == priorTargets.end());
                EXPECT(stage4Vas.find(*va) == stage4Vas.end());
                EXPECT(stage4LightVas.find(*va) == stage4LightVas.end());
                EXPECT(stage4CtrlVas.insert(*va).second);
            }
            EXPECT(stage4CtrlVas.size() == 6u);

            // Stage 4 Slice 2 Task 2 (REQ-5 / REQ-7): Mission 5b RESOURCE_RESOLVE_PATH (0x656230)
            // resolves 1:1 uniquely on BOTH RU and EN with zero collisions against prior signatures,
            // is verified as the E8 target of both 0x61102D (existence check) and 0x5F2E2D (DirectShow
            // path resolution), and has a verified __thiscall 1-arg `ret 4` (C2 04 00) epilogue.
            {
                const auto resPathCount =
                    bw::CountPeFileSectionMatches(*textSec, bw::sig::kResourceResolvePath.pattern);
                const auto resPathVa =
                    bw::ScanPeFileSectionUnique(*textSec, bw::sig::kResourceResolvePath.pattern);
                EXPECT(resPathCount.has_value() && *resPathCount == 1u);
                EXPECT(resPathVa.has_value() && *resPathVa == 0x00656230u);
                if (resPathVa) {
                    EXPECT(priorTargets.find(*resPathVa) == priorTargets.end());
                    EXPECT(stage4Vas.find(*resPathVa) == stage4Vas.end());
                    EXPECT(stage4LightVas.find(*resPathVa) == stage4LightVas.end());
                    EXPECT(stage4CtrlVas.find(*resPathVa) == stage4CtrlVas.end());

                    auto verifyCallSiteToResolvePath = [&](uint32_t callVa) {
                        EXPECT(callVa >= textBaseVa);
                        const size_t idx = static_cast<size_t>(callVa - textBaseVa);
                        EXPECT(idx + 5u <= textSec->bytes.size());
                        if (idx + 5u <= textSec->bytes.size()) {
                            EXPECT(textSec->bytes[idx] == 0xE8u);
                            int32_t rel32 = 0;
                            std::memcpy(&rel32, &textSec->bytes[idx + 1u], sizeof(rel32));
                            const uint32_t targetVa = static_cast<uint32_t>(
                                static_cast<int64_t>(callVa + 5u) + static_cast<int64_t>(rel32)
                            );
                            EXPECT(targetVa == *resPathVa);
                        }
                    };
                    verifyCallSiteToResolvePath(0x0061102Du);
                    verifyCallSiteToResolvePath(0x005F2E2Du);

                    const size_t retIdx = static_cast<size_t>(0x0065648Au - textBaseVa);
                    EXPECT(retIdx + 3u <= textSec->bytes.size());
                    if (retIdx + 3u <= textSec->bytes.size()) {
                        EXPECT(textSec->bytes[retIdx] == 0xC2u &&
                               textSec->bytes[retIdx + 1u] == 0x04u &&
                               textSec->bytes[retIdx + 2u] == 0x00u);
                    }
                }
            }

            // Stage 4 Slice 3 Task 1 (REQ-6 / REQ-7): CY2KKIObjectLibrary & PlayerLibrary slot AoBs
            // resolve 1:1 uniquely on BOTH RU and EN with zero VA collisions against prior signatures
            // and decode exact expected global slot VAs (0x875A50/0x875A60 and 0x875A74/0x875A84).
            {
                const auto objLibCount =
                    bw::CountPeFileSectionMatches(*textSec, bw::sig::kObjectLibrarySlot.pattern);
                const auto objLibVa =
                    bw::ScanPeFileSectionUnique(*textSec, bw::sig::kObjectLibrarySlot.pattern);
                const auto playerLibCount =
                    bw::CountPeFileSectionMatches(*textSec, bw::sig::kPlayerLibrarySlot.pattern);
                const auto playerLibVa =
                    bw::ScanPeFileSectionUnique(*textSec, bw::sig::kPlayerLibrarySlot.pattern);

                const uint32_t expectedObjLibMatchVa = expectSimonSchusterLogo ? 0x006FB420u : 0x006FB3E0u;
                const uint32_t expectedObjLibSlotVa = expectSimonSchusterLogo ? 0x00875A60u : 0x00875A50u;
                const uint32_t expectedPlayerLibMatchVa = 0x005C5C13u;
                const uint32_t expectedPlayerLibSlotVa = expectSimonSchusterLogo ? 0x00875A84u : 0x00875A74u;

                EXPECT(objLibCount.has_value() && *objLibCount == 1u);
                EXPECT(objLibVa.has_value() && *objLibVa == expectedObjLibMatchVa);
                EXPECT(playerLibCount.has_value() && *playerLibCount == 1u);
                EXPECT(playerLibVa.has_value() && *playerLibVa == expectedPlayerLibMatchVa);

                if (objLibVa && playerLibVa) {
                    EXPECT(priorTargets.find(*objLibVa) == priorTargets.end());
                    EXPECT(stage4Vas.find(*objLibVa) == stage4Vas.end());
                    EXPECT(stage4LightVas.find(*objLibVa) == stage4LightVas.end());
                    EXPECT(stage4CtrlVas.find(*objLibVa) == stage4CtrlVas.end());

                    EXPECT(priorTargets.find(*playerLibVa) == priorTargets.end());
                    EXPECT(stage4Vas.find(*playerLibVa) == stage4Vas.end());
                    EXPECT(stage4LightVas.find(*playerLibVa) == stage4LightVas.end());
                    EXPECT(stage4CtrlVas.find(*playerLibVa) == stage4CtrlVas.end());
                    EXPECT(*objLibVa != *playerLibVa);

                    const size_t objIdx = static_cast<size_t>(*objLibVa - textBaseVa);
                    const size_t playerIdx = static_cast<size_t>(*playerLibVa - textBaseVa);
                    EXPECT(objIdx + 20u <= textSec->bytes.size());
                    EXPECT(playerIdx + 22u <= textSec->bytes.size());

                    if (objIdx + 20u <= textSec->bytes.size() && playerIdx + 22u <= textSec->bytes.size()) {
                        const auto decodedObjSlot = bw::sig::DecodeObjectLibrarySlotVa(
                            textSec->bytes.data() + objIdx,
                            textSec->bytes.size() - objIdx
                        );
                        const auto decodedPlayerSlot = bw::sig::DecodePlayerLibrarySlotVa(
                            textSec->bytes.data() + playerIdx,
                            textSec->bytes.size() - playerIdx
                        );
                        EXPECT(decodedObjSlot.has_value() && *decodedObjSlot == expectedObjLibSlotVa);
                        EXPECT(decodedPlayerSlot.has_value() && *decodedPlayerSlot == expectedPlayerLibSlotVa);

                        // Negative tampered-opcode checks on copies of real matched bytes.
                        uint8_t badObj[16]{};
                        std::memcpy(badObj, textSec->bytes.data() + objIdx, sizeof(badObj));
                        badObj[3] = 0x90u;
                        EXPECT(!bw::sig::DecodeObjectLibrarySlotVa(badObj, sizeof(badObj)).has_value());

                        uint8_t badPlayer[16]{};
                        std::memcpy(badPlayer, textSec->bytes.data() + playerIdx, sizeof(badPlayer));
                        badPlayer[1] = 0x90u;
                        EXPECT(!bw::sig::DecodePlayerLibrarySlotVa(badPlayer, sizeof(badPlayer)).has_value());
                    }
                }
            }

            // Decode and cross-check the 67-entry retail table VA (0x00865820) from real .text bytes.
            const size_t getDefIdx = static_cast<size_t>(0x006C65F0u - textBaseVa);
            const size_t loadTblIdx = static_cast<size_t>(0x006C7170u - textBaseVa);
            EXPECT(getDefIdx + 16u <= textSec->bytes.size());
            EXPECT(loadTblIdx + 16u <= textSec->bytes.size());
            const auto decodedTableVa = bw::DecodeAndCrossCheckKeymapTableVa(
                textSec->bytes.data() + getDefIdx,
                textSec->bytes.size() - getDefIdx,
                textSec->bytes.data() + loadTblIdx,
                textSec->bytes.size() - loadTblIdx
            );
            EXPECT(decodedTableVa.has_value() && *decodedTableVa == 0x00865820u);

            if (decodedTableVa) {
                const size_t tblBytes = bw::kRetailActionKeyCount * sizeof(bw::RetailActionKey);
                EXPECT(*decodedTableVa >= dataBaseVa);
                const size_t tblOff = static_cast<size_t>(*decodedTableVa - dataBaseVa);
                EXPECT(tblOff + tblBytes <= dataSec->bytes.size());

                if (tblOff + tblBytes <= dataSec->bytes.size()) {
                    std::array<bw::RetailActionKey, bw::kRetailActionKeyCount> offlineTable{};
                    std::array<bw::ActionKeyPair, bw::kRetailActionKeyCount> realClassic{};
                    std::array<std::string, bw::kRetailActionKeyCount> nameStorage{};

                    for (size_t i = 0; i < bw::kRetailActionKeyCount; ++i) {
                        uint32_t raw[4]{};
                        std::memcpy(raw, dataSec->bytes.data() + tblOff + i * 16u, sizeof(raw));
                        const uint32_t nameVa = raw[1];
                        EXPECT(nameVa >= dataBaseVa && nameVa < dataBaseVa + dataSec->bytes.size());
                        if (nameVa >= dataBaseVa && nameVa < dataBaseVa + dataSec->bytes.size()) {
                            const size_t strOff = static_cast<size_t>(nameVa - dataBaseVa);
                            const char* p = reinterpret_cast<const char*>(dataSec->bytes.data() + strOff);
                            const size_t maxLen = dataSec->bytes.size() - strOff;
                            const size_t len = strnlen(p, maxLen);
                            nameStorage[i].assign(p, len);
                        }
                        offlineTable[i] = bw::RetailActionKey{raw[0], nameStorage[i].c_str(), raw[2], raw[3]};
                        realClassic[i] = bw::ActionKeyPair{raw[0], raw[2], raw[3]};
                    }

                    EXPECT(bw::ValidateRetailActionTable(offlineTable.data(), offlineTable.size()));

                    size_t classicBound = 0;
                    EXPECT(bw::HasZeroKeyConflicts(realClassic, &classicBound));
                    EXPECT(classicBound == 76u);

                    const auto realModern = bw::BuildModernPresetDefaults(realClassic);
                    size_t modernBound = 0;
                    EXPECT(bw::HasZeroKeyConflicts(realModern, &modernBound));
                    EXPECT(modernBound == 76u);

                    // Verify Tab preserved on AK_THROW, Alt freed on AK_FREELOOK (keeping MMB),
                    // AK_PAUSE moved to Space + Pause, AK_FOLLOW_MODE moved to P,
                    // R on AK_RELOAD, B on AK_SELECT_ALL, and exactly 21 actions modified.
                    size_t diffActions = 0;
                    bool altUsedAnywhere = false;
                    for (size_t i = 0; i < bw::kRetailActionKeyCount; ++i) {
                        if (realModern[i].primary == bw::kVkAlt || realModern[i].secondary == bw::kVkAlt) {
                            altUsedAnywhere = true;
                        }
                        if (realModern[i].primary != realClassic[i].primary ||
                            realModern[i].secondary != realClassic[i].secondary) {
                            ++diffActions;
                        }
                        if (realModern[i].actionId == bw::kActionThrow) {
                            EXPECT(realModern[i].primary == VK_TAB);
                            EXPECT(realModern[i].secondary == bw::kKeyUnbound);
                        } else if (realModern[i].actionId == bw::kActionFreelook) {
                            EXPECT(realModern[i].primary == bw::kMouseButtonMiddle);
                            EXPECT(realModern[i].secondary == bw::kKeyUnbound);
                        } else if (realModern[i].actionId == bw::kActionPause) {
                            EXPECT(realModern[i].primary == bw::kVkSpace);
                            EXPECT(realModern[i].secondary == bw::kVkPause);
                        } else if (realModern[i].actionId == bw::kActionFollowMode) {
                            EXPECT(realModern[i].primary == bw::kVkKeyP);
                            EXPECT(realModern[i].secondary == bw::kKeyUnbound);
                        } else if (realModern[i].actionId == bw::kActionReload) {
                            EXPECT(realModern[i].primary == 'R');
                            EXPECT(realModern[i].secondary == bw::kKeyUnbound);
                        } else if (realModern[i].actionId == bw::kActionSelectAll) {
                            EXPECT(realModern[i].primary == 'B');
                            EXPECT(realModern[i].secondary == bw::kKeyUnbound);
                        }
                    }
                    EXPECT(diffActions == bw::kModernRemapActionCount);
                    EXPECT(!altUsedAnywhere);
                }
            }

            // Verify RU==EN particle FX vtable RVAs in .rdata all dispatch slot +0x14 to 0x689D60.
            if (rdataSec) {
                const uint32_t rdataBaseVa = rdataSec->imageBase + rdataSec->virtualAddress;
                const uint32_t rvasToCheck[15] = {
                    bw::kVtableRvaExpPart01,
                    bw::kVtableRvaFire01,
                    bw::kVtableRvaFlameThrower,
                    bw::kVtableRvaExpSmoke01,
                    bw::kVtableRvaExplosionJunk,
                    bw::kVtableRvaShellHit,
                    bw::kVfxVtableRvaRocketSmoke1,
                    bw::kVfxVtableRvaRocketSmoke2,
                    bw::kVfxVtableRvaSmoke01,
                    bw::kVfxVtableRvaSmoke03,
                    bw::kVfxVtableRvaGasCloud,
                    bw::kVfxVtableRvaVehicleSmoke01,
                    bw::kVfxVtableRvaVehicleSmoke02,
                    bw::kVfxVtableRvaBloodSplash,
                    bw::kVfxVtableRvaFlyingJunk,
                };
                for (uint32_t rva : rvasToCheck) {
                    const uint32_t vtVa = rdataSec->imageBase + rva;
                    EXPECT(vtVa >= rdataBaseVa);
                    const size_t off = static_cast<size_t>(vtVa - rdataBaseVa);
                    EXPECT(off + 0x18u <= rdataSec->bytes.size());
                    uint32_t slot14 = 0u;
                    std::memcpy(&slot14, &rdataSec->bytes[off + 0x14u], sizeof(slot14));
                    EXPECT(slot14 == 0x00689D60u);
                }
            } else {
                EXPECT(false);
            }

            // Verify exact call-site relationships inside CY2KMission::Render & CY2KBunker::Render.
            const auto missionVa = bw::ScanPeFileSectionUnique(*textSec, bw::sig::kMissionRender.pattern);
            const auto bunkerVa = bw::ScanPeFileSectionUnique(*textSec, bw::sig::kBunkerRender.pattern);
            const auto selectorVa = bw::ScanPeFileSectionUnique(*textSec, bw::sig::kMissionSelectorRender.pattern);
            EXPECT(missionVa.has_value() && *missionVa == 0x005E9490u);
            EXPECT(bunkerVa.has_value() && *bunkerVa == 0x00517770u);
            EXPECT(selectorVa.has_value() && *selectorVa == 0x00606710u);

            if (missionVa && bunkerVa && selectorVa &&
                *missionVa >= textBaseVa && *bunkerVa >= textBaseVa) {
                const size_t missionIdx = static_cast<size_t>(*missionVa - textBaseVa);
                const size_t bunkerIdx = static_cast<size_t>(*bunkerVa - textBaseVa);

                // Mission WorldGeometryEnd (0x5E9577 = mission + 0xE7): call [eax+0x1C]
                EXPECT(missionIdx + 0x170u < textSec->bytes.size());
                EXPECT(textSec->bytes[missionIdx + 0xE7u] == 0xFFu);
                EXPECT(textSec->bytes[missionIdx + 0xE8u] == 0x50u);
                EXPECT(textSec->bytes[missionIdx + 0xE9u] == 0x1Cu);

                // Mission WorldEnd (0x5E95DA = mission + 0x14A): GUI visibility check + call [edx+0x14] + E8 selector
                EXPECT(textSec->bytes[missionIdx + 0x14Au] == 0x8Au);
                EXPECT(textSec->bytes[missionIdx + 0x14Bu] == 0x47u);
                EXPECT(textSec->bytes[missionIdx + 0x14Cu] == 0x38u);
                EXPECT(textSec->bytes[missionIdx + 0x159u] == 0xFFu);
                EXPECT(textSec->bytes[missionIdx + 0x15Au] == 0x52u);
                EXPECT(textSec->bytes[missionIdx + 0x15Bu] == 0x14u);
                EXPECT(textSec->bytes[missionIdx + 0x168u] == 0xE8u);
                int32_t selRel32 = 0;
                std::memcpy(&selRel32, &textSec->bytes[missionIdx + 0x169u], sizeof(int32_t));
                const uint32_t decodedSelectorTarget = static_cast<uint32_t>(
                    static_cast<int64_t>(*missionVa + 0x168u + 5u) + static_cast<int64_t>(selRel32)
                );
                EXPECT(decodedSelectorTarget == *selectorVa);

                // Bunker UI-only modes 4 and 2 jump directly from +0x0A/+0x0F to +0x83 (0x5177F3),
                // skipping CLandscape::RenderPass2 at +0x7A (0x5177EA).
                EXPECT(bunkerIdx + 0x90u < textSec->bytes.size());
                EXPECT(textSec->bytes[bunkerIdx + 0x0Au] == 0x74u && textSec->bytes[bunkerIdx + 0x0Bu] == 0x77u);
                EXPECT(textSec->bytes[bunkerIdx + 0x0Fu] == 0x74u && textSec->bytes[bunkerIdx + 0x10u] == 0x72u);
                EXPECT(textSec->bytes[bunkerIdx + 0x7Au] == 0xFFu && textSec->bytes[bunkerIdx + 0x7Bu] == 0x50u &&
                       textSec->bytes[bunkerIdx + 0x7Cu] == 0x1Cu);
                EXPECT(textSec->bytes[bunkerIdx + 0x8Bu] == 0xFFu && textSec->bytes[bunkerIdx + 0x8Cu] == 0x52u &&
                       textSec->bytes[bunkerIdx + 0x8Du] == 0x14u);

                // Verify 0-stack-arg `ret` (0xC3) at CLandscape::RenderPass2, CY2KGUI::Render, MissionSelectorRender.
                const size_t pass2RetIdx = static_cast<size_t>(0x006861E7u - textBaseVa);
                const size_t guiRetIdx = static_cast<size_t>(0x006AC667u - textBaseVa);
                const size_t selRetIdx = static_cast<size_t>(0x0060672Eu - textBaseVa);
                EXPECT(pass2RetIdx < textSec->bytes.size() && textSec->bytes[pass2RetIdx] == 0xC3u);
                EXPECT(guiRetIdx < textSec->bytes.size() && textSec->bytes[guiRetIdx] == 0xC3u);
                EXPECT(selRetIdx < textSec->bytes.size() && textSec->bytes[selRetIdx] == 0xC3u);
            }
        }
    }

    // Verify Stage 5.6 (REQ-3): all 7 explosion/fire ::Tick and SaveMission/LoadMission AoB
    // signatures resolve 1:1 uniquely at exact expected RU == EN VAs, with verified x86 ret sizes.
    {
        struct ExpectedStage56Sig {
            const bw::sig::SignatureSpec* spec;
            uint32_t expectedVa;
            uint32_t retVa;
            uint8_t retImm8;
        };
        const ExpectedStage56Sig expectedStage56[7] = {
            {&bw::sig::kFxEx01Tick,        0x0068C5A0u, 0x0068C72Fu, 0x04u},
            {&bw::sig::kFxExpPart01Tick,   0x0068CB20u, 0x0068D0C3u, 0x04u},
            {&bw::sig::kFxShellHitTick,    0x006936D0u, 0x0069395Au, 0x04u},
            {&bw::sig::kFxFireShape01Tick, 0x0068F7E0u, 0x0068F95Fu, 0x04u},
            {&bw::sig::kFxFire01Tick,      0x0068EA10u, 0x0068ED88u, 0x04u},
            {&bw::sig::kMissionLoad,       0x005EB670u, 0x005EC0B3u, 0x14u},
            {&bw::sig::kMissionSave,       0x005EC0C0u, 0x005EC2B6u, 0x10u},
        };

        std::set<uint32_t> stage56Vas;
        for (const ExpectedStage56Sig& item : expectedStage56) {
            const auto count = bw::CountPeFileSectionMatches(*textSec, item.spec->pattern);
            const auto va = bw::ScanPeFileSectionUnique(*textSec, item.spec->pattern);
            if (!count || *count != 1u || !va || *va != item.expectedVa) {
                std::fprintf(
                    stderr,
                    "FAIL: [%s] Stage 5.6 signature %s expected unique VA 0x%08X, got count=%s VA=0x%08X\n",
                    buildLabel,
                    item.spec->name,
                    static_cast<unsigned>(item.expectedVa),
                    count ? std::to_string(*count).c_str() : "invalid",
                    va ? static_cast<unsigned>(*va) : 0u
                );
                ++g_failures;
                continue;
            }
            EXPECT(stage56Vas.insert(*va).second);

            // Verify exact `ret imm16` (`C2 <imm8> 00`) stack cleanup in both RU and EN binaries.
            EXPECT(item.retVa >= textBaseVa);
            const size_t retIdx = static_cast<size_t>(item.retVa - textBaseVa);
            EXPECT(retIdx + 3u <= textSec->bytes.size());
            if (retIdx + 3u <= textSec->bytes.size()) {
                EXPECT(textSec->bytes[retIdx] == 0xC2u);
                EXPECT(textSec->bytes[retIdx + 1u] == item.retImm8);
                EXPECT(textSec->bytes[retIdx + 2u] == 0x00u);
            }
        }
        EXPECT(stage56Vas.size() == 7u);
    }

    // Verify CAP-7 (Capture-mode spawner & picker): all 8 RU+EN signatures resolve 1:1 uniquely
    // at exact expected VAs, and pure decoders resolve retail operator delete, g_world slot, and PickR1.
    {
        struct ExpectedCap7Sig {
            const bw::sig::SignatureSpec* spec;
            uint32_t ruVa;
            uint32_t enVa;
        };
        const ExpectedCap7Sig expectedCap7[8] = {
            {&bw::sig::kObjLibCreateObject,       0x005AA090u, 0x005AA090u},
            {&bw::sig::kObjLibRemoveObject,       0x005AAEE0u, 0x005AAEE0u},
            {&bw::sig::kObjSetFlagF0,             0x0057C100u, 0x0057C100u},
            {&bw::sig::kObjCheckCollision,        0x0057A1A0u, 0x0057A1A0u},
            {&bw::sig::kRetailOperatorDeleteSite, 0x005660C9u, 0x005660C9u},
            {&bw::sig::kMinimapRefresh1,          0x006E3AE0u, 0x006E3B20u},
            {&bw::sig::kMinimapRefresh2,          0x006E3B40u, 0x006E3B80u},
            {&bw::sig::kWorldPickR1Site,          0x00566023u, 0x00566023u},
        };

        std::set<uint32_t> cap7Vas;
        for (const ExpectedCap7Sig& item : expectedCap7) {
            const auto count = bw::CountPeFileSectionMatches(*textSec, item.spec->pattern);
            const auto va = bw::ScanPeFileSectionUnique(*textSec, item.spec->pattern);
            const uint32_t expectedVa = expectSimonSchusterLogo ? item.enVa : item.ruVa;
            if (!count || *count != 1u || !va || *va != expectedVa) {
                std::fprintf(
                    stderr,
                    "FAIL: [%s] CAP-7 signature %s expected unique VA 0x%08X, got count=%s VA=0x%08X\n",
                    buildLabel,
                    item.spec->name,
                    static_cast<unsigned>(expectedVa),
                    count ? std::to_string(*count).c_str() : "invalid",
                    va ? static_cast<unsigned>(*va) : 0u
                );
                ++g_failures;
                continue;
            }
            EXPECT(cap7Vas.insert(*va).second);
        }
        EXPECT(cap7Vas.size() == 8u);

        // Verify DecodeRetailOperatorDeleteVa (0x7565C0 RU / 0x756600 EN) + tampered rejection.
        const auto opDelSiteVa = bw::ScanPeFileSectionUnique(*textSec, bw::sig::kRetailOperatorDeleteSite.pattern);
        EXPECT(opDelSiteVa.has_value() && *opDelSiteVa == 0x005660C9u);
        if (opDelSiteVa) {
            const size_t idx = static_cast<size_t>(*opDelSiteVa - textBaseVa);
            EXPECT(idx + bw::sig::kRetailOperatorDeleteNextOffset <= textSec->bytes.size());
            if (idx + bw::sig::kRetailOperatorDeleteNextOffset <= textSec->bytes.size()) {
                const auto decodedDel = bw::sig::DecodeRetailOperatorDeleteVa(
                    textSec->bytes.data() + idx,
                    textSec->bytes.size() - idx,
                    *opDelSiteVa
                );
                const uint32_t expectedDelVa = expectSimonSchusterLogo ? 0x00756600u : 0x007565C0u;
                EXPECT(decodedDel.has_value() && *decodedDel == expectedDelVa);
                if (decodedDel) {
                    EXPECT(*decodedDel >= textBaseVa && *decodedDel < textBaseVa + textSec->bytes.size());
                }

                // Truncated and tampered buffers must fail cleanly.
                EXPECT(!bw::sig::DecodeRetailOperatorDeleteVa(
                    textSec->bytes.data() + idx, bw::sig::kRetailOperatorDeleteNextOffset - 1u, *opDelSiteVa).has_value());
                uint8_t badDel[16]{};
                std::memcpy(badDel, textSec->bytes.data() + idx, bw::sig::kRetailOperatorDeleteNextOffset);
                badDel[bw::sig::kRetailOperatorDeleteCallOffset] = 0x90u;
                EXPECT(!bw::sig::DecodeRetailOperatorDeleteVa(badDel, sizeof(badDel), *opDelSiteVa).has_value());
            }
        }

        // Verify DecodeWorldGlobalSlotVa (0x880F88 RU / 0x880F98 EN) & DecodeWorldPickR1Va (0x6861F0).
        const auto pickSiteVa = bw::ScanPeFileSectionUnique(*textSec, bw::sig::kWorldPickR1Site.pattern);
        EXPECT(pickSiteVa.has_value() && *pickSiteVa == 0x00566023u);
        if (pickSiteVa) {
            const size_t idx = static_cast<size_t>(*pickSiteVa - textBaseVa);
            EXPECT(idx + bw::sig::kWorldPickR1NextOffset <= textSec->bytes.size());
            if (idx + bw::sig::kWorldPickR1NextOffset <= textSec->bytes.size()) {
                const auto decodedWorldSlot = bw::sig::DecodeWorldGlobalSlotVa(
                    textSec->bytes.data() + idx,
                    textSec->bytes.size() - idx
                );
                const auto decodedPickR1 = bw::sig::DecodeWorldPickR1Va(
                    textSec->bytes.data() + idx,
                    textSec->bytes.size() - idx,
                    *pickSiteVa
                );
                const uint32_t expectedWorldSlot = expectSimonSchusterLogo ? 0x00880F98u : 0x00880F88u;
                EXPECT(decodedWorldSlot.has_value() && *decodedWorldSlot == expectedWorldSlot);
                EXPECT(decodedPickR1.has_value() && *decodedPickR1 == 0x006861F0u);
                if (decodedWorldSlot) {
                    // g_world resides in the .bss tail of .data (beyond SizeOfRawData, inside VirtualSize).
                    EXPECT(*decodedWorldSlot >= dataBaseVa);
                }
                if (decodedPickR1) {
                    EXPECT(*decodedPickR1 >= textBaseVa && *decodedPickR1 < textBaseVa + textSec->bytes.size());
                }

                // Truncated and tampered buffers must fail cleanly.
                EXPECT(!bw::sig::DecodeWorldGlobalSlotVa(
                    textSec->bytes.data() + idx, bw::sig::kWorldPickR1WorldSlotImmOffset + 3u).has_value());
                EXPECT(!bw::sig::DecodeWorldPickR1Va(
                    textSec->bytes.data() + idx, bw::sig::kWorldPickR1NextOffset - 1u, *pickSiteVa).has_value());

                uint8_t badPick[32]{};
                std::memcpy(badPick, textSec->bytes.data() + idx, bw::sig::kWorldPickR1NextOffset);
                badPick[0x11u] = 0x90u;
                EXPECT(!bw::sig::DecodeWorldGlobalSlotVa(badPick, sizeof(badPick)).has_value());

                std::memcpy(badPick, textSec->bytes.data() + idx, bw::sig::kWorldPickR1NextOffset);
                badPick[bw::sig::kWorldPickR1CallOffset] = 0x90u;
                EXPECT(!bw::sig::DecodeWorldPickR1Va(badPick, sizeof(badPick), *pickSiteVa).has_value());
            }
        }

        // Verify CAP-7 step 8 PostInit vtable slot (+0x120):
        // 1) Retail Editor placement call site at 0x00565813..0x0056581C invokes
        //    vfunc[+0x120] with zero stack args (mov eax,[esi]; mov ecx,esi; call [eax+0x120]).
        {
            const uint32_t editorPostInitCallVa = 0x00565813u;
            const uint8_t expectedCallBytes[10] = {
                0x8Bu, 0x06u, 0x8Bu, 0xCEu, 0xFFu, 0x90u, 0x20u, 0x01u, 0x00u, 0x00u
            };
            EXPECT(editorPostInitCallVa >= textBaseVa);
            const size_t callIdx = static_cast<size_t>(editorPostInitCallVa - textBaseVa);
            EXPECT(callIdx + sizeof(expectedCallBytes) <= textSec->bytes.size());
            if (callIdx + sizeof(expectedCallBytes) <= textSec->bytes.size()) {
                EXPECT(std::memcmp(
                    textSec->bytes.data() + callIdx, expectedCallBytes, sizeof(expectedCallBytes)) == 0);
            }
        }

        // 2) Vehicle PostInit (RU 0x007176B0 / EN 0x007176F0) calls base PostInit (0x0057F1A0)
        //    and returns via plain 'ret' (zero-argument __thiscall returning HRESULT in EAX),
        //    and all 26 vehicle vtables in .rdata reference it at slot +0x120 alongside valid
        //    .text entries for every CAP-7 vtable slot (+0x2C, +0x64, +0x68, +0x120, +0x194, +0x27C).
        {
            const uint32_t expectedPostInitVa = expectSimonSchusterLogo ? 0x007176F0u : 0x007176B0u;
            EXPECT(expectedPostInitVa >= textBaseVa);
            const size_t postIdx = static_cast<size_t>(expectedPostInitVa - textBaseVa);
            EXPECT(postIdx + 28u <= textSec->bytes.size());
            if (postIdx + 28u <= textSec->bytes.size()) {
                const uint8_t* fn = textSec->bytes.data() + postIdx;
                EXPECT(fn[0] == 0x56u && fn[1] == 0x57u && fn[2] == 0x8Bu && fn[3] == 0xF1u && fn[4] == 0xE8u);
                int32_t relBasePostInit = 0;
                std::memcpy(&relBasePostInit, fn + 5u, sizeof(relBasePostInit));
                const uint32_t basePostInitVa =
                    static_cast<uint32_t>(static_cast<int64_t>(expectedPostInitVa + 9u) + relBasePostInit);
                EXPECT(basePostInitVa == 0x0057F1A0u);
                // Ends with mov eax, edi; pop edi; pop esi; ret (8B C7 5F 5E C3).
                EXPECT(fn[23] == 0x8Bu && fn[24] == 0xC7u && fn[25] == 0x5Fu && fn[26] == 0x5Eu && fn[27] == 0xC3u);
            }

            const uint64_t textEndVa = textBaseVa + textSec->bytes.size();
            const size_t kCap7VtblSlots[6] = {0x2Cu, 0x64u, 0x68u, 0x120u, 0x194u, 0x27Cu};
            size_t validVehicleVtableCount = 0u;
            for (size_t off = 0x120u; off + sizeof(uint32_t) <= rdataSec->bytes.size(); off += 4u) {
                uint32_t slotVal = 0u;
                std::memcpy(&slotVal, rdataSec->bytes.data() + off, sizeof(slotVal));
                if (slotVal != expectedPostInitVa) {
                    continue;
                }
                const size_t vtblStart = off - 0x120u;
                if (vtblStart + 0x280u > rdataSec->bytes.size()) {
                    continue;
                }
                bool allSlotsInText = true;
                for (size_t slotOff : kCap7VtblSlots) {
                    uint32_t fnVa = 0u;
                    std::memcpy(&fnVa, rdataSec->bytes.data() + vtblStart + slotOff, sizeof(fnVa));
                    if (fnVa < textBaseVa || fnVa >= textEndVa) {
                        allSlotsInText = false;
                        break;
                    }
                }
                if (allSlotsInText) {
                    ++validVehicleVtableCount;
                }
            }
            EXPECT(validVehicleVtableCount == 26u);
        }
    }

    // Verify Stage 8 (S8-04): all 5 RU+EN character render/dtor/socket/texTable signatures resolve 1:1
    // uniquely at exact expected VAs, and DecodeCharTexTableVa resolves 0x0084B3D8 on RU and EN.
    {
        struct ExpectedStage8Sig {
            const bw::sig::SignatureSpec* spec;
            uint32_t ruVa;
            uint32_t enVa;
        };
        const ExpectedStage8Sig expectedStage8[5] = {
            {&bw::sig::kY2kItemRender,       0x006E1650u, 0x006E1690u},
            {&bw::sig::kC3dNodeRender,       0x0062ACF0u, 0x0062ACF0u},
            {&bw::sig::kC3dNodeDtor,         0x0062AB10u, 0x0062AB10u},
            {&bw::sig::kC3dNodeAnimEvaluate, 0x0063EEF0u, 0x0063EEF0u},
            {&bw::sig::kCharTexLoadTexture,  0x00573020u, 0x00573020u},
        };

        std::set<uint32_t> stage8Vas;
        for (const ExpectedStage8Sig& item : expectedStage8) {
            const auto count = bw::CountPeFileSectionMatches(*textSec, item.spec->pattern);
            const auto va = bw::ScanPeFileSectionUnique(*textSec, item.spec->pattern);
            const uint32_t expectedVa = expectSimonSchusterLogo ? item.enVa : item.ruVa;
            if (!count || *count != 1u || !va || *va != expectedVa) {
                std::fprintf(
                    stderr,
                    "FAIL: [%s] Stage 8 signature %s expected unique VA 0x%08X, got count=%s VA=0x%08X\n",
                    buildLabel,
                    item.spec->name,
                    static_cast<unsigned>(expectedVa),
                    count ? std::to_string(*count).c_str() : "invalid",
                    va ? static_cast<unsigned>(*va) : 0u
                );
                ++g_failures;
                continue;
            }
            EXPECT(stage8Vas.insert(*va).second);
        }
        EXPECT(stage8Vas.size() == 5u);

        // Verify C3DNode::~C3DNode (0x0062AB10) ends with plain 0-arg __thiscall ret (0xC3 at 0x0062AC1E).
        {
            const uint32_t dtorRetVa = 0x0062AC1Eu;
            EXPECT(dtorRetVa >= textBaseVa);
            const size_t retIdx = static_cast<size_t>(dtorRetVa - textBaseVa);
            EXPECT(retIdx < textSec->bytes.size() && textSec->bytes[retIdx] == 0xC3u);
        }

        // Decode g_charTexTable VA from kCharTexLoadTexture + 0x20 -> 0x0084B3D8 (RU == EN).
        const auto charTexLoadVa = bw::ScanPeFileSectionUnique(*textSec, bw::sig::kCharTexLoadTexture.pattern);
        EXPECT(charTexLoadVa.has_value() && *charTexLoadVa == 0x00573020u);
        if (charTexLoadVa) {
            const size_t idx = static_cast<size_t>(*charTexLoadVa - textBaseVa);
            const size_t needBytes = bw::sig::kCharTexLoadTextureTableDispOffset + sizeof(uint32_t);
            EXPECT(idx + needBytes <= textSec->bytes.size());
            if (idx + needBytes <= textSec->bytes.size()) {
                const auto decodedTableVa = bw::sig::DecodeCharTexTableVa(
                    textSec->bytes.data() + idx,
                    textSec->bytes.size() - idx
                );
                EXPECT(decodedTableVa.has_value() && *decodedTableVa == 0x0084B3D8u);
                if (decodedTableVa) {
                    const size_t tableBytes =
                        static_cast<size_t>(bw::sig::kCharTexTableEntryCount) *
                        static_cast<size_t>(bw::sig::kCharTexTableEntryStride);
                    EXPECT(*decodedTableVa >= dataBaseVa);
                    const size_t tableOff = static_cast<size_t>(*decodedTableVa - dataBaseVa);
                    EXPECT(tableOff + tableBytes <= dataSec->bytes.size());
                    if (tableOff + tableBytes <= dataSec->bytes.size()) {
                        auto readEntryStr = [&](uint32_t entryIdx) -> std::string {
                            const char* p = reinterpret_cast<const char*>(
                                dataSec->bytes.data() + tableOff +
                                static_cast<size_t>(entryIdx) * bw::sig::kCharTexTableEntryStride
                            );
                            size_t n = 0u;
                            while (n < 259u && p[n] != '\0') {
                                ++n;
                            }
                            return std::string(p, n);
                        };
                        EXPECT(bw::NormalizeCharKey(readEntryStr(0u)) == "camouflage_grey");
                        EXPECT(bw::NormalizeCharKey(readEntryStr(59u)) == "head_man_1a");
                        EXPECT(bw::NormalizeCharKey(readEntryStr(93u)) == "head_man_3a");
                        EXPECT(bw::NormalizeCharKey(readEntryStr(100u)) == "head01");
                        EXPECT(bw::NormalizeCharKey(readEntryStr(111u)) == "head12");
                    }
                }

                // Truncated and tampered buffers must fail cleanly.
                EXPECT(!bw::sig::DecodeCharTexTableVa(
                    textSec->bytes.data() + idx, needBytes - 1u).has_value());
                uint8_t badBytes[40]{};
                std::memcpy(badBytes, textSec->bytes.data() + idx, needBytes);
                badBytes[bw::sig::kCharTexLoadTextureTableLeaOffset] = 0x90u;
                EXPECT(!bw::sig::DecodeCharTexTableVa(badBytes, sizeof(badBytes)).has_value());
            }
        }
    }

    // Verify Stage 9 Wave 1 + Wave 2: all 4 VFX/Weather Render signatures resolve 1:1
    // uniquely at exact expected VAs on BOTH RU and EN v1.1.2.178 with zero collisions.
    {
        struct ExpectedStage9Sig {
            const bw::sig::SignatureSpec* spec;
            uint32_t expectedVa;
        };
        const ExpectedStage9Sig expectedStage9[4] = {
            {&bw::sig::kTracerAmmoRender,  0x00695870u},
            {&bw::sig::kBulletHitRender,   0x0068B150u},
            {&bw::sig::kBulletHitLsRender, 0x0068B8D0u},
            {&bw::sig::kWeatherRainRender, 0x0064F390u},
        };
        std::set<uint32_t> stage9Vas;
        for (const ExpectedStage9Sig& item : expectedStage9) {
            const auto count = bw::CountPeFileSectionMatches(*textSec, item.spec->pattern);
            const auto va = bw::ScanPeFileSectionUnique(*textSec, item.spec->pattern);
            if (!count || *count != 1u || !va || *va != item.expectedVa) {
                std::fprintf(
                    stderr,
                    "FAIL: [%s] Stage 9 signature %s expected unique VA 0x%08X, got count=%s VA=0x%08X\n",
                    buildLabel,
                    item.spec->name,
                    static_cast<unsigned>(item.expectedVa),
                    count ? std::to_string(*count).c_str() : "invalid",
                    va ? static_cast<unsigned>(*va) : 0u
                );
                ++g_failures;
                continue;
            }
            EXPECT(stage9Vas.insert(*va).second);
        }
        EXPECT(stage9Vas.size() == 4u);
    }

    // Verify Achievements Complex #1 (REQ-6) signatures, call targets, and offsets on BOTH RU and EN v1.1.2.178.
    {
        const uint64_t achTextBaseVa =
            static_cast<uint64_t>(textSec->imageBase) + static_cast<uint64_t>(textSec->virtualAddress);
        const uint32_t enTextShift = expectSimonSchusterLogo ? 0x40u : 0u;
        const uint32_t enDataShift = expectSimonSchusterLogo ? 0x10u : 0u;

        // 1. Read-only diplomacy map lower_bound decoded from kAchDiplomacyLookupCallSite (0x5C37D0 -> 0x5C4630).
        const auto diploSiteVa = bw::ScanPeFileSectionUnique(*textSec, bw::sig::kAchDiplomacyLookupCallSite.pattern);
        EXPECT(diploSiteVa.has_value() && *diploSiteVa == 0x005C37D0u);
        if (diploSiteVa) {
            const size_t idx = static_cast<size_t>(*diploSiteVa - achTextBaseVa);
            const auto decodedLb = bw::sig::DecodeAchDiplomacyLowerBoundVa(
                textSec->bytes.data() + idx,
                textSec->bytes.size() - idx,
                *diploSiteVa
            );
            EXPECT(decodedLb.has_value() && *decodedLb == 0x005C4630u);
            if (decodedLb) {
                const size_t lbIdx = static_cast<size_t>(*decodedLb - achTextBaseVa);
                EXPECT(lbIdx + 9u <= textSec->bytes.size());
                if (lbIdx + 9u <= textSec->bytes.size()) {
                    // mov eax, [ecx+4]; mov edx, [_Nil]
                    EXPECT(textSec->bytes[lbIdx + 0u] == 0x8Bu &&
                           textSec->bytes[lbIdx + 1u] == 0x41u &&
                           textSec->bytes[lbIdx + 2u] == 0x04u &&
                           textSec->bytes[lbIdx + 3u] == 0x8Bu &&
                           textSec->bytes[lbIdx + 4u] == 0x15u);
                }
            }
        }

        // 2. CY2KKIBasicObject::SetDamageSource (0x57CE60) and mine placement call site (RU 0x6FA677 / EN 0x6FA6B7).
        const auto setDmgSrcVa = bw::ScanPeFileSectionUnique(*textSec, bw::sig::kAchBasicObjSetDamageSource.pattern);
        const auto minePlaceSiteVa = bw::ScanPeFileSectionUnique(*textSec, bw::sig::kAchMinePlaceCallSite.pattern);
        EXPECT(setDmgSrcVa.has_value() && *setDmgSrcVa == 0x0057CE60u);
        EXPECT(minePlaceSiteVa.has_value() && *minePlaceSiteVa == (0x006FA655u + enTextShift));
        if (setDmgSrcVa && minePlaceSiteVa) {
            const size_t idx = static_cast<size_t>(*minePlaceSiteVa - achTextBaseVa);
            const auto targetVa = bw::sig::DecodeRel32CallTargetVa(
                textSec->bytes.data() + idx,
                textSec->bytes.size() - idx,
                *minePlaceSiteVa,
                bw::sig::kAchMinePlaceCallOffset
            );
            EXPECT(targetVa.has_value() && *targetVa == *setDmgSrcVa);
        }

        // 3. CY2KKIMine::CheckTrigger (0x5A6F20) & Explode (0x5A7000): verify 0x5A6FB7 lea ecx,[esi+6C] & 0x5A6FD4 call [ebx+1B4].
        const auto mineTriggerVa = bw::ScanPeFileSectionUnique(*textSec, bw::sig::kAchMineCheckTrigger.pattern);
        const auto mineExplodeVa = bw::ScanPeFileSectionUnique(*textSec, bw::sig::kAchMineExplode.pattern);
        EXPECT(mineTriggerVa.has_value() && *mineTriggerVa == 0x005A6F20u);
        EXPECT(mineExplodeVa.has_value() && *mineExplodeVa == 0x005A7000u);
        if (mineTriggerVa) {
            const size_t baseIdx = static_cast<size_t>(*mineTriggerVa - achTextBaseVa);
            const size_t leaIdx = baseIdx + bw::sig::kAchMineTriggerDamageSrcLeaOffset;
            const size_t callIdx = baseIdx + bw::sig::kAchMineTriggerVfunc1B4CallOffset;
            EXPECT(callIdx + 6u <= textSec->bytes.size());
            if (callIdx + 6u <= textSec->bytes.size()) {
                EXPECT(textSec->bytes[leaIdx + 0u] == 0x8Du &&
                       textSec->bytes[leaIdx + 1u] == 0x4Eu &&
                       textSec->bytes[leaIdx + 2u] == 0x6Cu);
                EXPECT(textSec->bytes[callIdx + 0u] == 0xFFu &&
                       textSec->bytes[callIdx + 1u] == 0x93u &&
                       textSec->bytes[callIdx + 2u] == 0xB4u &&
                       textSec->bytes[callIdx + 3u] == 0x01u &&
                       textSec->bytes[callIdx + 4u] == 0x00u &&
                       textSec->bytes[callIdx + 5u] == 0x00u);
            }
        }

        // 4. CY2KKIUnit::FindSmokeWeapon (RU 0x7213A0 / EN 0x7213E0).
        const auto findSmokeVa = bw::ScanPeFileSectionUnique(*textSec, bw::sig::kAchUnitFindSmokeWeapon.pattern);
        EXPECT(findSmokeVa.has_value() && *findSmokeVa == (0x007213A0u + enTextShift));

        // 5. CY2KKIEvent_SetMissionExtro::Execute (0x595360) mission-context global slot (RU 0x875A94 / EN 0x875AA4).
        const auto extroVa = bw::ScanPeFileSectionUnique(*textSec, bw::sig::kAchSetMissionExtro.pattern);
        EXPECT(extroVa.has_value() && *extroVa == 0x00595360u);
        if (extroVa) {
            const size_t idx = static_cast<size_t>(*extroVa - achTextBaseVa);
            const auto ctxSlot = bw::sig::DecodeAchMissionExtroContextSlotVa(
                textSec->bytes.data() + idx,
                textSec->bytes.size() - idx
            );
            EXPECT(ctxSlot.has_value() && *ctxSlot == (0x00875A94u + enDataShift));
        }

        // 6. ApplyWeaponDamage (0x57CB70) ends with ret 8 (C2 08 00 at 0x57CCFC).
        const auto applyWepVa = bw::ScanPeFileSectionUnique(*textSec, bw::sig::kAchApplyWeaponDamage.pattern);
        EXPECT(applyWepVa.has_value() && *applyWepVa == 0x0057CB70u);
        if (applyWepVa) {
            const size_t retIdx = static_cast<size_t>((*applyWepVa - achTextBaseVa) + 0x18Cu);
            EXPECT(retIdx + 3u <= textSec->bytes.size());
            if (retIdx + 3u <= textSec->bytes.size()) {
                EXPECT(textSec->bytes[retIdx + 0u] == 0xC2u &&
                       textSec->bytes[retIdx + 1u] == 0x08u &&
                       textSec->bytes[retIdx + 2u] == 0x00u);
            }
        }

        // 7. All 8 AreaSplashDmg caller sites resolve 1:1 and decode directly to kAchAreaSplashDmg (0x56D9A0).
        const auto areaSplashVa = bw::ScanPeFileSectionUnique(*textSec, bw::sig::kAchAreaSplashDmg.pattern);
        EXPECT(areaSplashVa.has_value() && *areaSplashVa == 0x0056D9A0u);
        if (areaSplashVa) {
            struct SplashSiteCheck {
                const bw::sig::SignatureSpec* spec;
                uintptr_t callOffset;
                uint32_t expectedSiteVa;
            };
            const SplashSiteCheck checks[8] = {
                {&bw::sig::kAchBasicObjDestroySplashSite, bw::sig::kAchBasicObjDestroySplashCallOffset, 0x0057B50Cu},
                {&bw::sig::kAchRocketSplashSite1,         bw::sig::kAchRocketSplashSite1CallOffset,     0x005C8D2Du},
                {&bw::sig::kAchRocketSplashSite2,         bw::sig::kAchRocketSplashSite2CallOffset,     0x005C962Au},
                {&bw::sig::kAchWeaponSplashSite1,         bw::sig::kAchWeaponSplashSite1CallOffset,     0x005E1D93u},
                {&bw::sig::kAchWeaponSplashSite2,         bw::sig::kAchWeaponSplashSite2CallOffset,     0x005E2A16u},
                {&bw::sig::kAchWeaponSplashSite3,         bw::sig::kAchWeaponSplashSite3CallOffset,     0x005E2F9Du},
                {&bw::sig::kAchWeaponSplashSite4,         bw::sig::kAchWeaponSplashSite4CallOffset,     0x005E3416u},
                {&bw::sig::kAchWeaponSplashSite5,         bw::sig::kAchWeaponSplashSite5CallOffset,     0x005E7309u},
            };
            for (const SplashSiteCheck& sc : checks) {
                const auto siteVa = bw::ScanPeFileSectionUnique(*textSec, sc.spec->pattern);
                EXPECT(siteVa.has_value() && *siteVa == sc.expectedSiteVa);
                if (siteVa) {
                    const size_t idx = static_cast<size_t>(*siteVa - achTextBaseVa);
                    const auto targetVa = bw::sig::DecodeRel32CallTargetVa(
                        textSec->bytes.data() + idx,
                        textSec->bytes.size() - idx,
                        *siteVa,
                        sc.callOffset
                    );
                    EXPECT(targetVa.has_value() && *targetVa == *areaSplashVa);
                }
            }
        }
        const auto rocketDirectHitVa = bw::ScanPeFileSectionUnique(*textSec, bw::sig::kAchRocketDirectHitSite.pattern);
        EXPECT(rocketDirectHitVa.has_value() && *rocketDirectHitVa == 0x005C957Du);
        if (rocketDirectHitVa) {
            const size_t idx = static_cast<size_t>(*rocketDirectHitVa - achTextBaseVa);
            const size_t callIdx = idx + bw::sig::kAchRocketDirectHitCallOffset;
            EXPECT(callIdx + 6u <= textSec->bytes.size());
            if (callIdx + 6u <= textSec->bytes.size()) {
                // call dword ptr [eax + 0x1AC] at 0x005C9586, return address at 0x005C958C
                EXPECT(textSec->bytes[callIdx + 0u] == 0xFFu && textSec->bytes[callIdx + 1u] == 0x90u);
                EXPECT(textSec->bytes[callIdx + 2u] == 0xACu && textSec->bytes[callIdx + 3u] == 0x01u);
                EXPECT(textSec->bytes[callIdx + 4u] == 0x00u && textSec->bytes[callIdx + 5u] == 0x00u);
                EXPECT(*rocketDirectHitVa + bw::sig::kAchRocketDirectHitRetOffset == 0x005C958Cu);
            }
        }
    }

    // Sanity-check .data section scanning on real retail builds.
    // "tracefile.log\0"
    const auto traceLogStrCount = bw::CountPeFileSectionMatches(
        *dataSec, "74 72 61 63 65 66 69 6C 65 2E 6C 6F 67 00");
    EXPECT(traceLogStrCount.has_value() && *traceLogStrCount == 1);

    // "s_s_logo.bik\0" exists only in EN v1.1.2.178, not RU Russobit-M v1.1.2.178.
    const auto logoStrCount = bw::CountPeFileSectionMatches(
        *dataSec, "73 5F 73 5F 6C 6F 67 6F 2E 62 69 6B 00");
    EXPECT(logoStrCount.has_value() && *logoStrCount == (expectSimonSchusterLogo ? 1u : 0u));
}

void TestRenderPassPatchLogic() {
    using namespace bw::dx7_bridge;

    // 1. ABI enum sanitization & version compatibility helper.
    EXPECT(kBwDx7BridgeAbiVersion == 11u);
    EXPECT(kBwDx7BridgeAbiVersionStage56 == 5u);
    EXPECT(kBwDx7BridgeAbiVersionCacheClear == 6u);
    EXPECT(kBwDx7BridgeAbiVersionStage8 == 7u);
    EXPECT(kBwDx7BridgeAbiVersionStage8CharTag == 8u);
    EXPECT(kBwDx7BridgeAbiVersionStage9Vfx == 9u);
    EXPECT(kBwDx7BridgeAbiVersionStage9Weather == 10u);
    EXPECT(kBwDx7BridgeAbiVersionAchievements == 11u);
    EXPECT(IsAchievementsBridgeAbiCompatible(11u));
    EXPECT(!IsAchievementsBridgeAbiCompatible(10u));
    EXPECT(!IsStage4BridgeAbiCompatible(0u));
    EXPECT(!IsStage4BridgeAbiCompatible(1u));
    EXPECT(IsStage4BridgeAbiCompatible(2u));
    EXPECT(IsStage4BridgeAbiCompatible(kBwDx7BridgeAbiVersion));
    EXPECT(IsStage4BridgeAbiCompatible(kBwDx7BridgeAbiVersion + 1u));
    EXPECT(!IsStage5BridgeAbiCompatible(0u));
    EXPECT(!IsStage5BridgeAbiCompatible(1u));
    EXPECT(!IsStage5BridgeAbiCompatible(2u));
    EXPECT(IsStage5BridgeAbiCompatible(3u));
    EXPECT(IsStage5BridgeAbiCompatible(kBwDx7BridgeAbiVersion));
    EXPECT(IsStage5BridgeAbiCompatible(kBwDx7BridgeAbiVersion + 1u));
    EXPECT(!IsStage6BridgeAbiCompatible(3u));
    EXPECT(IsStage6BridgeAbiCompatible(4u));
    EXPECT(IsStage6BridgeAbiCompatible(kBwDx7BridgeAbiVersion));
    EXPECT(!IsStage56BridgeAbiCompatible(0u));
    EXPECT(!IsStage56BridgeAbiCompatible(3u));
    EXPECT(!IsStage56BridgeAbiCompatible(4u));
    EXPECT(IsStage56BridgeAbiCompatible(5u));
    EXPECT(IsStage56BridgeAbiCompatible(kBwDx7BridgeAbiVersion));
    EXPECT(IsStage56BridgeAbiCompatible(kBwDx7BridgeAbiVersion + 1u));
    EXPECT(!IsCacheClearBridgeAbiCompatible(0u));
    EXPECT(!IsCacheClearBridgeAbiCompatible(4u));
    EXPECT(!IsCacheClearBridgeAbiCompatible(5u));
    EXPECT(IsCacheClearBridgeAbiCompatible(6u));
    EXPECT(IsCacheClearBridgeAbiCompatible(kBwDx7BridgeAbiVersion));
    EXPECT(IsCacheClearBridgeAbiCompatible(kBwDx7BridgeAbiVersion + 1u));
    EXPECT(!IsStage8BridgeAbiCompatible(0u));
    EXPECT(!IsStage8BridgeAbiCompatible(5u));
    EXPECT(!IsStage8BridgeAbiCompatible(6u));
    EXPECT(IsStage8BridgeAbiCompatible(7u));
    EXPECT(IsStage8BridgeAbiCompatible(kBwDx7BridgeAbiVersion));
    EXPECT(IsStage8BridgeAbiCompatible(kBwDx7BridgeAbiVersion + 1u));
    EXPECT(!IsStage8CharTagBridgeAbiCompatible(0u));
    EXPECT(!IsStage8CharTagBridgeAbiCompatible(6u));
    EXPECT(!IsStage8CharTagBridgeAbiCompatible(7u));
    EXPECT(IsStage8CharTagBridgeAbiCompatible(8u));
    EXPECT(IsStage8CharTagBridgeAbiCompatible(kBwDx7BridgeAbiVersion));
    EXPECT(IsStage8CharTagBridgeAbiCompatible(kBwDx7BridgeAbiVersion + 1u));
    EXPECT(!IsStage9VfxBridgeAbiCompatible(0u));
    EXPECT(!IsStage9VfxBridgeAbiCompatible(7u));
    EXPECT(!IsStage9VfxBridgeAbiCompatible(8u));
    EXPECT(IsStage9VfxBridgeAbiCompatible(9u));
    EXPECT(IsStage9VfxBridgeAbiCompatible(kBwDx7BridgeAbiVersion));
    EXPECT(IsStage9VfxBridgeAbiCompatible(kBwDx7BridgeAbiVersion + 1u));
    EXPECT(!IsStage9WeatherBridgeAbiCompatible(0u));
    EXPECT(!IsStage9WeatherBridgeAbiCompatible(8u));
    EXPECT(!IsStage9WeatherBridgeAbiCompatible(9u));
    EXPECT(IsStage9WeatherBridgeAbiCompatible(10u));
    EXPECT(IsStage9WeatherBridgeAbiCompatible(kBwDx7BridgeAbiVersion));
    EXPECT(IsStage9WeatherBridgeAbiCompatible(kBwDx7BridgeAbiVersion + 1u));

    static_assert(sizeof(BwDx7VfxEvent) == 64, "BwDx7VfxEvent size");
    static_assert(std::is_trivially_copyable_v<BwDx7VfxEvent>, "BwDx7VfxEvent POD");
    static_assert(std::is_standard_layout_v<BwDx7VfxEvent>, "BwDx7VfxEvent standard layout");
    static_assert(sizeof(BwDx7VfxEmitter) == 72, "BwDx7VfxEmitter size");
    static_assert(std::is_trivially_copyable_v<BwDx7VfxEmitter>, "BwDx7VfxEmitter POD");
    static_assert(std::is_standard_layout_v<BwDx7VfxEmitter>, "BwDx7VfxEmitter standard layout");
    static_assert(sizeof(BwDx7WeatherState) == 1200, "BwDx7WeatherState size");
    static_assert(std::is_trivially_copyable_v<BwDx7WeatherState>, "BwDx7WeatherState POD");
    static_assert(std::is_standard_layout_v<BwDx7WeatherState>, "BwDx7WeatherState standard layout");
    EXPECT(HashVfxClassIdAscii("Ex01", 4u) == HashVfxClassIdAscii("ex01", 4u));
    EXPECT(HashVfxClassIdAscii("ShellHit", 8u) != HashVfxClassIdAscii("BulletHit", 9u));

    static_assert(sizeof(BwDx7BlastStamp) == 24, "BwDx7BlastStamp size");
    static_assert(std::is_trivially_copyable_v<BwDx7BlastStamp>, "BwDx7BlastStamp POD");
    static_assert(std::is_standard_layout_v<BwDx7BlastStamp>, "BwDx7BlastStamp standard layout");
    EXPECT(kBlastStampFlagFire == 1u);
    EXPECT(kMaxSubmittedBlastStampsPerCall == 128u);

    static_assert(sizeof(BwSkinnedCharDrawDesc) == 128, "BwSkinnedCharDrawDesc size");
    static_assert(std::is_trivially_copyable_v<BwSkinnedCharDrawDesc>, "BwSkinnedCharDrawDesc POD");
    static_assert(std::is_standard_layout_v<BwSkinnedCharDrawDesc>, "BwSkinnedCharDrawDesc standard layout");
    EXPECT(BW_CHAR_ATTACH_BERET == (1u << 0));
    EXPECT(BW_CHAR_ATTACH_NVG == (1u << 1));
    EXPECT(BW_CHAR_ATTACH_LONGHAIR == (1u << 2));
    EXPECT(BW_CHAR_ATTACH_BEARD == (1u << 3));
    EXPECT(BW_CHAR_ATTACH_COWL == (1u << 4));
    EXPECT(BW_CHAR_ATTACH_COAT == (1u << 5));
    EXPECT(BW_CHAR_ATTACH_GLASSES == (1u << 6));
    EXPECT(BW_CHAR_ATTACH_DEAD == (1u << 7));

    EXPECT(SanitizeSceneMode(0u) == SceneMode::Unknown);
    EXPECT(SanitizeSceneMode(1u) == SceneMode::Start);
    EXPECT(SanitizeSceneMode(2u) == SceneMode::Bunker);
    EXPECT(SanitizeSceneMode(3u) == SceneMode::Mission);
    EXPECT(SanitizeSceneMode(99u) == SceneMode::Unknown);
    EXPECT(SanitizeSceneMode(0xFFFFFFFFu) == SceneMode::Unknown);

    EXPECT(SanitizePassTag(0u) == PassTag::Default);
    EXPECT(SanitizePassTag(1u) == PassTag::LandscapeTerrain);
    EXPECT(SanitizePassTag(2u) == PassTag::Default);
    EXPECT(SanitizePassTag(0xFFFFFFFFu) == PassTag::Default);

    // 2. ResolveDx7BridgeExports on null and non-bridge module (models dgVoodoo2).
    EXPECT(!bw::ResolveDx7BridgeExports(nullptr).HasAnyExport());
    EXPECT(!bw::ResolveDx7BridgeExports(GetModuleHandleW(nullptr)).HasAnyExport());

    // 3. RenderPassBridgeClient dynamic module caching, dgVoodoo2 no-op, late-load,
    //    nested RAII scopes, and StockShadowRttGen skip vs PassTag::Default scoping.
    struct MockBridgeState {
        HMODULE currentMod = nullptr;
        uint32_t lastSceneMode = 0u;
        uint32_t lastPassTag = 0u;
        uint32_t sceneCalls = 0u;
        uint32_t passCalls = 0u;
        uint32_t shouldSkipValue = 0u;
        uint32_t origRttCalls = 0u;
        uint32_t passTagObservedInOrigRtt = 999u;
        void* selfObservedInOrigRtt = nullptr;
    };
    static MockBridgeState s_mock;
    s_mock = MockBridgeState{};

    const auto fakeDgVoodooMod = reinterpret_cast<HMODULE>(static_cast<uintptr_t>(0x1000u));
    const auto fakeBwDdrawMod = reinterpret_cast<HMODULE>(static_cast<uintptr_t>(0x2000u));

    struct MockBridgeFns {
        static void WINAPI SetScene(uint32_t mode) {
            s_mock.lastSceneMode = mode;
            ++s_mock.sceneCalls;
        }
        static void WINAPI SetPass(uint32_t tag) {
            s_mock.lastPassTag = tag;
            ++s_mock.passCalls;
        }
        static uint32_t WINAPI ShouldSkip() {
            return s_mock.shouldSkipValue;
        }
        static HMODULE QueryMod() noexcept {
            return s_mock.currentMod;
        }
        static bw::Dx7BridgeDispatch ResolveExports(HMODULE mod) noexcept {
            bw::Dx7BridgeDispatch d{};
            if (mod == reinterpret_cast<HMODULE>(static_cast<uintptr_t>(0x2000u))) {
                d.setSceneMode = &SetScene;
                d.setPassTag = &SetPass;
                d.shouldSkipStockShadowRtt = &ShouldSkip;
            }
            return d;
        }
    };

    bw::RenderPassBridgeClient client(&MockBridgeFns::QueryMod, &MockBridgeFns::ResolveExports);

    // 3a. ddraw.dll not loaded yet -> safe no-op, zero resolutions.
    {
        bw::ScopedSceneMode sceneScope(client, SceneMode::Mission);
        EXPECT(client.CurrentSceneMode() == SceneMode::Mission);
        EXPECT(!client.ShouldSkipStockShadowRtt());
    }
    EXPECT(client.CurrentSceneMode() == SceneMode::Unknown);
    EXPECT(client.ResolveCountForTest() == 0u);
    EXPECT(s_mock.sceneCalls == 0u);

    // 3b. dgVoodoo2 loaded (non-null HMODULE, no bw_dx7_* exports) -> resolves ONCE, zero per-frame overhead.
    s_mock.currentMod = fakeDgVoodooMod;
    for (int i = 0; i < 5; ++i) {
        bw::ScopedSceneMode sceneScope(client, SceneMode::Bunker);
        bw::ScopedPassTag passScope(client, PassTag::LandscapeTerrain);
        EXPECT(!client.ShouldSkipStockShadowRtt());
    }
    EXPECT(client.ResolveCountForTest() == 1u);
    EXPECT(s_mock.sceneCalls == 0u && s_mock.passCalls == 0u);

    // 3c. Late-loaded Basov Works ddraw.dll -> resolves once on HMODULE change and dispatches.
    s_mock.currentMod = fakeBwDdrawMod;
    struct FakeTile {
        int tag = 123;
        HRESULT __thiscall OrigRttGen() {
            ++s_mock.origRttCalls;
            s_mock.passTagObservedInOrigRtt = s_mock.lastPassTag;
            s_mock.selfObservedInOrigRtt = this;
            return S_FALSE;
        }
    } tile{};

    // Use a plain __thiscall thunk pointer compatible with InvokeStockShadowRttGenWithBridge.
    struct ThiscallAdapter {
        static HRESULT __fastcall Tr(void* self, void* /*edx*/) {
            return static_cast<FakeTile*>(self)->OrigRttGen();
        }
    };
    // On Win32 x86, __thiscall with 0 stack args passes `this` in ECX and cleans 0 bytes,
    // matching __fastcall(void* self, void* edx) which also takes arg0 in ECX and cleans 0 bytes.
    const auto origFn = reinterpret_cast<HRESULT(__thiscall*)(void*)>(&ThiscallAdapter::Tr);

    {
        bw::ScopedSceneMode missionScope(client, SceneMode::Mission);
        EXPECT(client.ResolveCountForTest() == 2u);
        EXPECT(s_mock.lastSceneMode == static_cast<uint32_t>(SceneMode::Mission));

        {
            bw::ScopedPassTag terrainScope(client, PassTag::LandscapeTerrain);
            EXPECT(s_mock.lastPassTag == static_cast<uint32_t>(PassTag::LandscapeTerrain));

            // When skip == 0, orig runs with PassTag temporarily scoped to Default, then restored to LandscapeTerrain.
            s_mock.shouldSkipValue = 0u;
            EXPECT(bw::InvokeStockShadowRttGenWithBridge(client, &tile, origFn) == S_FALSE);
            EXPECT(s_mock.origRttCalls == 1u);
            EXPECT(s_mock.selfObservedInOrigRtt == &tile);
            EXPECT(s_mock.passTagObservedInOrigRtt == static_cast<uint32_t>(PassTag::Default));
            EXPECT(s_mock.lastPassTag == static_cast<uint32_t>(PassTag::LandscapeTerrain));
            EXPECT(client.CurrentPassTag() == PassTag::LandscapeTerrain);

            // When skip == 1, early-returns S_OK without calling orig, keeping PassTag == LandscapeTerrain.
            s_mock.shouldSkipValue = 1u;
            EXPECT(bw::InvokeStockShadowRttGenWithBridge(client, &tile, origFn) == S_OK);
            EXPECT(s_mock.origRttCalls == 1u);
            EXPECT(s_mock.lastPassTag == static_cast<uint32_t>(PassTag::LandscapeTerrain));
            EXPECT(client.CurrentPassTag() == PassTag::LandscapeTerrain);
        }

        EXPECT(s_mock.lastPassTag == static_cast<uint32_t>(PassTag::Default));
        EXPECT(client.CurrentPassTag() == PassTag::Default);
    }

    EXPECT(s_mock.lastSceneMode == static_cast<uint32_t>(SceneMode::Unknown));
    EXPECT(client.CurrentSceneMode() == SceneMode::Unknown);
    EXPECT(client.ResolveCountForTest() == 2u); // Still only 2 resolutions total!

    // 3d. Unloading ddraw.dll clears cached pointers cleanly.
    s_mock.currentMod = nullptr;
    EXPECT(!client.ShouldSkipStockShadowRtt());
    s_mock.currentMod = fakeBwDdrawMod;
    EXPECT(client.ShouldSkipStockShadowRtt());
    EXPECT(client.ResolveCountForTest() == 3u);

    // 4. Stage 4 WorldGeometryEnd / WorldEnd / SubmitLight / SubmitLootMarkers ordering and guards.
    {
        struct Stage4Mock {
            std::vector<std::string> events;
            uint32_t lightCount = 0u;
            uint32_t lootCount = 0u;
            bool includeGui = true;
            bool includeSelector = true;
            bool includePass2 = true;
            bw::RenderPassBridgeClient* clientPtr = nullptr;
        };
        static Stage4Mock s_s4;
        s_s4 = Stage4Mock{};

        struct S4Fns {
            static HMODULE QueryMod() noexcept {
                return reinterpret_cast<HMODULE>(static_cast<uintptr_t>(0x3000u));
            }
            static void WINAPI OnScene(uint32_t) {}
            static void WINAPI OnWorldGeoEnd() { s_s4.events.push_back("world_geo_end"); }
            static void WINAPI OnWorldEnd() { s_s4.events.push_back("world_end"); }
            static void WINAPI OnLight(const BwDx7DynamicLight* l) {
                if (l) ++s_s4.lightCount;
            }
            static void WINAPI OnLoot(const BwDx7LootMarker* m, uint32_t count) {
                s_s4.lootCount = (m ? count : 0u);
            }
            static bw::Dx7BridgeDispatch Resolve(HMODULE) noexcept {
                bw::Dx7BridgeDispatch d{};
                d.setSceneMode = &OnScene;
                d.markWorldGeometryEnd = &OnWorldGeoEnd;
                d.markWorldEnd = &OnWorldEnd;
                d.submitLight = &OnLight;
                d.submitLootMarkers = &OnLoot;
                return d;
            }

            static HRESULT __fastcall FakePass2(void*, void*) {
                s_s4.events.push_back("pass2");
                return S_OK;
            }
            static HRESULT __fastcall FakeGui(void*, void*) {
                s_s4.events.push_back("gui");
                return S_OK;
            }
            static HRESULT __fastcall FakeSelector(void*, void*) {
                s_s4.events.push_back("selector");
                return S_OK;
            }
            static HRESULT __fastcall FakeMissionBody(void* self, void*) {
                const auto p2 = reinterpret_cast<HRESULT(__thiscall*)(void*)>(&FakePass2);
                const auto gui = reinterpret_cast<HRESULT(__thiscall*)(void*)>(&FakeGui);
                const auto sel = reinterpret_cast<HRESULT(__thiscall*)(void*)>(&FakeSelector);
                if (s_s4.includePass2) {
                    bw::InvokeLandscapeRenderPass2WithBridge(*s_s4.clientPtr, self, p2);
                }
                s_s4.events.push_back("weather_fx");
                if (s_s4.includeGui) {
                    bw::InvokeGuiRenderWithBridge(*s_s4.clientPtr, self, gui);
                }
                if (s_s4.includeSelector) {
                    bw::InvokeMissionSelectorRenderWithBridge(*s_s4.clientPtr, self, sel);
                }
                return S_OK;
            }
            static HRESULT __fastcall FakeBunkerBody(void* self, void*) {
                const auto p2 = reinterpret_cast<HRESULT(__thiscall*)(void*)>(&FakePass2);
                const auto gui = reinterpret_cast<HRESULT(__thiscall*)(void*)>(&FakeGui);
                if (s_s4.includePass2) {
                    bw::InvokeLandscapeRenderPass2WithBridge(*s_s4.clientPtr, self, p2);
                }
                if (s_s4.includeGui) {
                    bw::InvokeGuiRenderWithBridge(*s_s4.clientPtr, self, gui);
                }
                return S_OK;
            }
        };

        bw::RenderPassBridgeClient s4Client(&S4Fns::QueryMod, &S4Fns::Resolve);
        s_s4.clientPtr = &s4Client;
        int dummyObj = 0;
        const auto missionBodyFn = reinterpret_cast<HRESULT(__thiscall*)(void*)>(&S4Fns::FakeMissionBody);
        const auto bunkerBodyFn = reinterpret_cast<HRESULT(__thiscall*)(void*)>(&S4Fns::FakeBunkerBody);
        const auto guiFn = reinterpret_cast<HRESULT(__thiscall*)(void*)>(&S4Fns::FakeGui);

        // 4a. Mission with GUI visible: separate WorldGeometryEnd (before weather_fx) and WorldEnd (before gui).
        s_s4.events.clear();
        s_s4.includePass2 = true;
        s_s4.includeGui = true;
        s_s4.includeSelector = true;
        EXPECT(bw::InvokeMissionRenderWithBridge(s4Client, &dummyObj, missionBodyFn) == S_OK);
        EXPECT((s_s4.events == std::vector<std::string>{
            "pass2", "world_geo_end", "weather_fx", "world_end", "gui", "selector"
        }));

        // 4b. Mission with hidden GUI ([mission+0x38] == 0): WorldEnd fires before SelectorUI.
        s_s4.events.clear();
        s_s4.includePass2 = true;
        s_s4.includeGui = false;
        s_s4.includeSelector = true;
        EXPECT(bw::InvokeMissionRenderWithBridge(s4Client, &dummyObj, missionBodyFn) == S_OK);
        EXPECT((s_s4.events == std::vector<std::string>{
            "pass2", "world_geo_end", "weather_fx", "world_end", "selector"
        }));

        // 4c. Mission fallback if both GUI and Selector were skipped: WorldEnd fires at Mission exit.
        s_s4.events.clear();
        s_s4.includePass2 = true;
        s_s4.includeGui = false;
        s_s4.includeSelector = false;
        EXPECT(bw::InvokeMissionRenderWithBridge(s4Client, &dummyObj, missionBodyFn) == S_OK);
        EXPECT((s_s4.events == std::vector<std::string>{
            "pass2", "world_geo_end", "weather_fx", "world_end"
        }));

        // 4d. Bunker 3D mode (mode != 2 && mode != 4): Pass2 -> WorldGeometryEnd -> WorldEnd -> GUI.
        s_s4.events.clear();
        s_s4.includePass2 = true;
        s_s4.includeGui = true;
        EXPECT(bw::InvokeBunkerRenderWithBridge(s4Client, &dummyObj, bunkerBodyFn) == S_OK);
        EXPECT((s_s4.events == std::vector<std::string>{
            "pass2", "world_geo_end", "world_end", "gui"
        }));

        // 4e. Bunker UI-only modes 2/4: Pass2 skipped -> ZERO WorldGeometryEnd and ZERO WorldEnd!
        s_s4.events.clear();
        s_s4.includePass2 = false;
        s_s4.includeGui = true;
        EXPECT(bw::InvokeBunkerRenderWithBridge(s4Client, &dummyObj, bunkerBodyFn) == S_OK);
        EXPECT((s_s4.events == std::vector<std::string>{"gui"}));

        // 4f. Start menu GUI call: ZERO WorldGeometryEnd and ZERO WorldEnd.
        s_s4.events.clear();
        {
            bw::ScopedSceneMode startScope(s4Client, SceneMode::Start);
            EXPECT(bw::InvokeGuiRenderWithBridge(s4Client, &dummyObj, guiFn) == S_OK);
        }
        EXPECT((s_s4.events == std::vector<std::string>{"gui"}));

        // 4g. SubmitLight & SubmitLootMarkers forwarding.
        BwDx7DynamicLight light{};
        light.type = kDynamicLightTypePoint;
        light.radius = 12.0f;
        light.intensity = 1.0f;
        s4Client.SubmitLight(&light);
        s4Client.SubmitLight(nullptr); // safe no-op
        EXPECT(s_s4.lightCount == 1u);

        BwDx7LootMarker markers[2] = {
            {{1.0f, 2.0f, 3.0f}, kLootMarkerKindItem},
            {{4.0f, 5.0f, 6.0f}, kLootMarkerKindCrate},
        };
        s4Client.SubmitLootMarkers(markers, 2u);
        EXPECT(s_s4.lootCount == 2u);
        s4Client.SubmitLootMarkers(nullptr, 0u);
        EXPECT(s_s4.lootCount == 0u);

        // 4h. Older Stage 1-3 ddraw.dll (no Stage 4 ABI / Stage 4 pointers null): Stage 1-3 exports
        //     keep working independently while Stage 4 calls remain safe no-ops.
        {
            static uint32_t s_v1SceneCalls = 0u;
            static uint32_t s_v1PassCalls = 0u;
            s_v1SceneCalls = 0u;
            s_v1PassCalls = 0u;
            struct V1Fns {
                static HMODULE Query() noexcept {
                    return reinterpret_cast<HMODULE>(static_cast<uintptr_t>(0x3100u));
                }
                static void WINAPI SetScene(uint32_t) { ++s_v1SceneCalls; }
                static void WINAPI SetPass(uint32_t) { ++s_v1PassCalls; }
                static uint32_t WINAPI ShouldSkip() { return 1u; }
                static bw::Dx7BridgeDispatch Resolve(HMODULE) noexcept {
                    bw::Dx7BridgeDispatch d{};
                    d.setSceneMode = &SetScene;
                    d.setPassTag = &SetPass;
                    d.shouldSkipStockShadowRtt = &ShouldSkip;
                    return d;
                }
            };
            bw::RenderPassBridgeClient v1Client(&V1Fns::Query, &V1Fns::Resolve);
            {
                bw::ScopedSceneMode sScope(v1Client, SceneMode::Mission);
                bw::ScopedPassTag pScope(v1Client, PassTag::LandscapeTerrain);
                EXPECT(v1Client.ShouldSkipStockShadowRtt());
                v1Client.BeginWorldRenderFrame();
                EXPECT(v1Client.NotifyWorldGeometryEndOnce());
                EXPECT(v1Client.NotifyWorldEndOnce());
                v1Client.SubmitLight(&light);
                v1Client.SubmitLootMarkers(markers, 2u);
            }
            EXPECT(s_v1SceneCalls == 2u);
            EXPECT(s_v1PassCalls == 2u);
        }

        // 4i. Real sibling ddraw.dll export resolution verifies bw_dx7_get_abi_version >= 2 binds
        //     all Stage 1-3 and Stage 4 bridge exports.
        {
            wchar_t exePath[MAX_PATH]{};
            const DWORD pathLen = GetModuleFileNameW(nullptr, exePath, MAX_PATH);
            if (pathLen > 0u && pathLen < MAX_PATH) {
                const std::filesystem::path ddrawPath = std::filesystem::path(exePath).parent_path() / L"ddraw.dll";
                if (std::filesystem::exists(ddrawPath)) {
                    HMODULE ddrawMod = LoadLibraryW(ddrawPath.c_str());
                    EXPECT(ddrawMod != nullptr);
                    if (ddrawMod) {
                        const auto getAbi = reinterpret_cast<GetAbiVersionFn>(
                            GetProcAddress(ddrawMod, kExportGetAbiVersion));
                        EXPECT(getAbi != nullptr);
                        if (getAbi) {
                            EXPECT(getAbi() == kBwDx7BridgeAbiVersion);
                        }
                        const bw::Dx7BridgeDispatch resolved = bw::ResolveDx7BridgeExports(ddrawMod);
                        EXPECT(resolved.setSceneMode != nullptr);
                        EXPECT(resolved.setPassTag != nullptr);
                        EXPECT(resolved.shouldSkipStockShadowRtt != nullptr);
                        EXPECT(resolved.markWorldGeometryEnd != nullptr);
                        EXPECT(resolved.markWorldEnd != nullptr);
                        EXPECT(resolved.submitLight != nullptr);
                        EXPECT(resolved.submitLootMarkers != nullptr);
                        EXPECT(resolved.setSimTime != nullptr);
                        EXPECT(resolved.submitGrassBenders != nullptr);
                        EXPECT(resolved.setModelTag != nullptr);
                        EXPECT(resolved.tagTextureSurface != nullptr);
                        EXPECT(resolved.setMapBounds != nullptr);
                        EXPECT(resolved.submitBlastStamps != nullptr);
                        EXPECT(resolved.clearBlastMask != nullptr);
                        EXPECT(resolved.saveBlastMask != nullptr);
                        EXPECT(resolved.loadBlastMask != nullptr);
                        EXPECT(resolved.clearAssetCaches != nullptr);
                        EXPECT(resolved.submitSkinnedChar != nullptr);
                        EXPECT(resolved.evalCharSocket != nullptr);
                        EXPECT(resolved.setCharVanillaTag != nullptr);
                        EXPECT(resolved.isDualPassRecording != nullptr);
                        EXPECT(resolved.submitVfxEvent != nullptr);
                        EXPECT(resolved.submitVfxEmitter != nullptr);
                        EXPECT(resolved.setVfxVanillaTag != nullptr);
                        EXPECT(resolved.isVfxActive != nullptr);
                        FreeLibrary(ddrawMod);
                    }
                }
            }
        }
    }

    // 5. Independent PreWorldEndCallback (dynamic lights) and PreWorldEndLootCallback (loot highlight).
    {
        struct PreWorldEndMock {
            int dynCalls = 0;
            int lootCalls = 0;
            SceneMode lastLootMode = SceneMode::Unknown;
            std::vector<std::string> order;
        };
        static PreWorldEndMock s_pre;
        s_pre = PreWorldEndMock{};

        auto dynCb = +[]() noexcept {
            ++s_pre.dynCalls;
            s_pre.order.push_back("dyn");
        };
        auto lootCb = +[](SceneMode mode) noexcept {
            ++s_pre.lootCalls;
            s_pre.lastLootMode = mode;
            s_pre.order.push_back("loot");
        };

        bw::RenderPassBridgeClient& globalClient = bw::GetRenderPassBridgeClient();
        globalClient.Reset();
        bw::SetPreWorldEndCallback(dynCb);
        bw::SetPreWorldEndLootCallback(lootCb);

        // Mission frame: both callbacks fire once strictly on NotifyWorldEndOnce.
        globalClient.BeginWorldRenderFrame();
        {
            bw::ScopedSceneMode missionScope(globalClient, SceneMode::Mission);
            EXPECT(globalClient.NotifyWorldGeometryEndOnce());
            EXPECT(s_pre.dynCalls == 0 && s_pre.lootCalls == 0);
            EXPECT(globalClient.NotifyWorldEndOnce());
            EXPECT(s_pre.dynCalls == 1 && s_pre.lootCalls == 1);
            EXPECT(s_pre.lastLootMode == SceneMode::Mission);
            EXPECT((s_pre.order == std::vector<std::string>{"dyn", "loot"}));
            // Duplicate NotifyWorldEndOnce in same frame is a no-op.
            EXPECT(!globalClient.NotifyWorldEndOnce());
            EXPECT(s_pre.dynCalls == 1 && s_pre.lootCalls == 1);
        }

        // Clearing dynCb leaves lootCb completely unaffected (and receives Bunker mode).
        bw::SetPreWorldEndCallback(nullptr);
        s_pre.order.clear();
        globalClient.BeginWorldRenderFrame();
        {
            bw::ScopedSceneMode bunkerScope(globalClient, SceneMode::Bunker);
            EXPECT(globalClient.NotifyWorldGeometryEndOnce());
            EXPECT(globalClient.NotifyWorldEndOnce());
            EXPECT(s_pre.dynCalls == 1 && s_pre.lootCalls == 2);
            EXPECT(s_pre.lastLootMode == SceneMode::Bunker);
            EXPECT((s_pre.order == std::vector<std::string>{"loot"}));
        }

        // Clearing lootCb leaves dynCb completely unaffected.
        bw::SetPreWorldEndCallback(dynCb);
        bw::SetPreWorldEndLootCallback(nullptr);
        s_pre.order.clear();
        globalClient.BeginWorldRenderFrame();
        {
            bw::ScopedSceneMode missionScope(globalClient, SceneMode::Mission);
            EXPECT(globalClient.NotifyWorldGeometryEndOnce());
            EXPECT(globalClient.NotifyWorldEndOnce());
            EXPECT(s_pre.dynCalls == 2 && s_pre.lootCalls == 2);
            EXPECT((s_pre.order == std::vector<std::string>{"dyn"}));
        }

        // Restore global callbacks & client state cleanly.
        bw::SetPreWorldEndCallback(nullptr);
        bw::SetPreWorldEndLootCallback(nullptr);
        globalClient.Reset();
    }

    // 6. Stage 5 PreWorldGeometryEnd callbacks and SetSimTime / SubmitGrassBenders dispatch.
    {
        struct PreWorldGeoMock {
            std::vector<std::string> events;
            SceneMode lastMode = SceneMode::Unknown;
            float lastSimTime = -1.0f;
            uint32_t lastBenderCount = 999u;
        };
        static PreWorldGeoMock s_geo;
        s_geo = PreWorldGeoMock{};

        struct GeoFns {
            static HMODULE Query() noexcept {
                return reinterpret_cast<HMODULE>(static_cast<uintptr_t>(0x3500u));
            }
            static void WINAPI OnScene(uint32_t) {}
            static void WINAPI OnWorldGeoEnd() { s_geo.events.push_back("mark_geo_end"); }
            static void WINAPI OnSimTime(float t) { s_geo.lastSimTime = t; }
            static void WINAPI OnBenders(const BwDx7GrassBender* b, uint32_t c) {
                s_geo.lastBenderCount = b ? c : 0u;
            }
            static bw::Dx7BridgeDispatch Resolve(HMODULE) noexcept {
                bw::Dx7BridgeDispatch d{};
                d.setSceneMode = &OnScene;
                d.markWorldGeometryEnd = &OnWorldGeoEnd;
                d.setSimTime = &OnSimTime;
                d.submitGrassBenders = &OnBenders;
                return d;
            }
        };

        // 6a. Forwarding SetSimTime / SubmitGrassBenders via RenderPassBridgeClient.
        bw::RenderPassBridgeClient s5Client(&GeoFns::Query, &GeoFns::Resolve);
        s5Client.SetSimTime(12.5f);
        EXPECT(std::fabs(s_geo.lastSimTime - 12.5f) < 1e-5f);
        BwDx7GrassBender bender{{1.0f, 2.0f, 3.0f}, 0.70f, 0.75f, 0u};
        s5Client.SubmitGrassBenders(&bender, 1u);
        EXPECT(s_geo.lastBenderCount == 1u);
        s5Client.SubmitGrassBenders(nullptr, 0u);
        EXPECT(s_geo.lastBenderCount == 0u);

        // 6b. ABI v2 (Stage 5 pointers null) degrades gracefully to safe no-op.
        struct V2OnlyFns {
            static HMODULE Query() noexcept {
                return reinterpret_cast<HMODULE>(static_cast<uintptr_t>(0x3600u));
            }
            static bw::Dx7BridgeDispatch Resolve(HMODULE) noexcept {
                bw::Dx7BridgeDispatch d{};
                d.setSceneMode = &GeoFns::OnScene;
                d.markWorldGeometryEnd = &GeoFns::OnWorldGeoEnd;
                return d;
            }
        };
        bw::RenderPassBridgeClient v2Client(&V2OnlyFns::Query, &V2OnlyFns::Resolve);
        v2Client.SetSimTime(99.0f);
        v2Client.SubmitGrassBenders(&bender, 1u);
        EXPECT(std::fabs(s_geo.lastSimTime - 12.5f) < 1e-5f);
        EXPECT(s_geo.lastBenderCount == 0u);

        // 6c. RegisterPreWorldGeometryEndCallback / UnregisterPreWorldGeometryEndCallback ordering.
        auto cbA = +[](SceneMode mode) noexcept {
            s_geo.events.push_back("cbA");
            s_geo.lastMode = mode;
        };
        auto cbB = +[](SceneMode) noexcept {
            s_geo.events.push_back("cbB");
        };

        bw::RenderPassBridgeClient& globalClient = bw::GetRenderPassBridgeClient();
        globalClient.Reset();
        EXPECT(!bw::RegisterPreWorldGeometryEndCallback(nullptr));
        EXPECT(bw::RegisterPreWorldGeometryEndCallback(cbA));
        EXPECT(bw::RegisterPreWorldGeometryEndCallback(cbA)); // idempotent
        EXPECT(bw::RegisterPreWorldGeometryEndCallback(cbB));

        s_geo.events.clear();
        globalClient.BeginWorldRenderFrame();
        {
            bw::ScopedSceneMode missionScope(globalClient, SceneMode::Mission);
            EXPECT(globalClient.NotifyWorldGeometryEndOnce());
            EXPECT((s_geo.events == std::vector<std::string>{"cbA", "cbB"}));
            EXPECT(s_geo.lastMode == SceneMode::Mission);
            // Duplicate notify in same frame must not re-fire callbacks.
            EXPECT(!globalClient.NotifyWorldGeometryEndOnce());
            EXPECT(s_geo.events.size() == 2u);
        }

        // Unregistering cbA leaves cbB active (and receives Bunker mode).
        bw::UnregisterPreWorldGeometryEndCallback(cbA);
        s_geo.events.clear();
        globalClient.BeginWorldRenderFrame();
        {
            bw::ScopedSceneMode bunkerScope(globalClient, SceneMode::Bunker);
            EXPECT(globalClient.NotifyWorldGeometryEndOnce());
            EXPECT((s_geo.events == std::vector<std::string>{"cbB"}));
        }

        // Start menu must not fire PreWorldGeometryEnd callbacks.
        s_geo.events.clear();
        globalClient.BeginWorldRenderFrame();
        {
            bw::ScopedSceneMode startScope(globalClient, SceneMode::Start);
            EXPECT(!globalClient.NotifyWorldGeometryEndOnce());
            EXPECT(s_geo.events.empty());
        }

        bw::UnregisterPreWorldGeometryEndCallback(cbB);
        globalClient.Reset();
    }
}

void TestGameStateSinglePlayerGuard() {
    // Simulate retail Network object layout: Network::IsMultiplayer reads [ecx+0x5F1].
    struct FakeNetwork {
        uint8_t bytes[0x600]{};
    };
    struct ThiscallAdapter {
        static bool __fastcall IsMultiplayer(void* self, void* /*edx*/) {
            const auto* net = static_cast<const FakeNetwork*>(self);
            return net->bytes[0x5F1] != 0;
        }
    };
    const auto isMpFn = reinterpret_cast<bw::NetworkIsMultiplayerFn>(&ThiscallAdapter::IsMultiplayer);

    FakeNetwork fakeNet{};
    void* netPtr = nullptr;

    // 1. Pure evaluators: unresolved or null g_network must fail closed for SP guard.
    {
        bw::GameNetworkBindings empty{};
        EXPECT(!empty.IsResolved());
        EXPECT(!bw::EvaluateSafeSinglePlayerSession(empty));
        EXPECT(!bw::EvaluateIsMultiplayerSession(empty));

        bw::GameNetworkBindings onlySlot{0x005EA27Du, &netPtr, nullptr};
        EXPECT(!onlySlot.IsResolved());
        EXPECT(!bw::EvaluateSafeSinglePlayerSession(onlySlot));
        EXPECT(!bw::EvaluateIsMultiplayerSession(onlySlot));

        bw::GameNetworkBindings onlyFn{0x005EA27Du, nullptr, isMpFn};
        EXPECT(!onlyFn.IsResolved());
        EXPECT(!bw::EvaluateSafeSinglePlayerSession(onlyFn));
        EXPECT(!bw::EvaluateIsMultiplayerSession(onlyFn));

        // Resolved slot, but *g_network == nullptr -> SP guard MUST return false.
        bw::GameNetworkBindings resolved{0x005EA27Du, &netPtr, isMpFn};
        EXPECT(resolved.IsResolved());
        netPtr = nullptr;
        EXPECT(!bw::EvaluateSafeSinglePlayerSession(resolved));
        EXPECT(!bw::EvaluateIsMultiplayerSession(resolved));

        // Single-player: g_network != nullptr && IsMultiplayer() == false -> SP guard returns true.
        netPtr = &fakeNet;
        fakeNet.bytes[0x5F1] = 0;
        EXPECT(bw::EvaluateSafeSinglePlayerSession(resolved));
        EXPECT(!bw::EvaluateIsMultiplayerSession(resolved));

        // Multiplayer: g_network != nullptr && IsMultiplayer() == true -> SP guard returns false.
        fakeNet.bytes[0x5F1] = 1;
        EXPECT(!bw::EvaluateSafeSinglePlayerSession(resolved));
        EXPECT(bw::EvaluateIsMultiplayerSession(resolved));

        // Any non-zero byte at +0x5F1 is treated as multiplayer.
        fakeNet.bytes[0x5F1] = 0x7Fu;
        EXPECT(!bw::EvaluateSafeSinglePlayerSession(resolved));
        EXPECT(bw::EvaluateIsMultiplayerSession(resolved));
    }

    // 2. Shared cached state lifecycle (SetGameNetworkBindingsForTest / ResetGameNetworkBindings).
    {
        bw::ResetGameNetworkBindings();
        EXPECT(!bw::GetCachedGameNetworkBindings().IsResolved());
        EXPECT(!bw::QueryIsMultiplayerSession());

        // On bw_tests.exe (not soa.exe), resolving fails gracefully and SP guard fails closed.
        EXPECT(!bw::ResolveGameNetworkBindings().IsResolved());
        EXPECT(!bw::IsSafeSinglePlayerSession());
        EXPECT(!bw::QueryIsMultiplayerSession());

        // Inject synthetic resolved bindings and verify SP <-> MP <-> nullptr transitions.
        netPtr = nullptr;
        fakeNet.bytes[0x5F1] = 0;
        bw::SetGameNetworkBindingsForTest(bw::GameNetworkBindings{0x005EA27Du, &netPtr, isMpFn});
        const auto cached = bw::GetCachedGameNetworkBindings();
        EXPECT(cached.IsResolved());
        EXPECT(cached.pauseSpMpBranchAddr == 0x005EA27Du);
        EXPECT(cached.networkGlobalPtrSlot == &netPtr);
        EXPECT(cached.isMultiplayerFn == isMpFn);

        EXPECT(!bw::IsSafeSinglePlayerSession());
        EXPECT(!bw::QueryIsMultiplayerSession());

        netPtr = &fakeNet;
        EXPECT(bw::IsSafeSinglePlayerSession());
        EXPECT(!bw::QueryIsMultiplayerSession());

        fakeNet.bytes[0x5F1] = 1;
        EXPECT(!bw::IsSafeSinglePlayerSession());
        EXPECT(bw::QueryIsMultiplayerSession());

        fakeNet.bytes[0x5F1] = 0;
        EXPECT(bw::IsSafeSinglePlayerSession());
        EXPECT(!bw::QueryIsMultiplayerSession());

        netPtr = nullptr;
        EXPECT(!bw::IsSafeSinglePlayerSession());
        EXPECT(!bw::QueryIsMultiplayerSession());

        // Clean up global test state before returning.
        bw::ResetGameNetworkBindings();
        EXPECT(!bw::GetCachedGameNetworkBindings().IsResolved());
    }
}

void TestPathfindingRouterLogic() {
    auto writeU8 = [](uint8_t* base, size_t off, uint8_t v) {
        std::memcpy(base + off, &v, sizeof(v));
    };
    auto readU8 = [](const uint8_t* base, size_t off) -> uint8_t {
        uint8_t v = 0;
        std::memcpy(&v, base + off, sizeof(v));
        return v;
    };
    auto writeI32 = [](uint8_t* base, size_t off, int32_t v) {
        std::memcpy(base + off, &v, sizeof(v));
    };
    auto readI32 = [](const uint8_t* base, size_t off) -> int32_t {
        int32_t v = 0;
        std::memcpy(&v, base + off, sizeof(v));
        return v;
    };
    auto writeU32 = [](uint8_t* base, size_t off, uint32_t v) {
        std::memcpy(base + off, &v, sizeof(v));
    };
    auto writePtr = [](uint8_t* base, size_t off, void* v) {
        std::memcpy(base + off, &v, sizeof(v));
    };
    auto readPtr = [](const uint8_t* base, size_t off) -> void* {
        void* v = nullptr;
        std::memcpy(&v, base + off, sizeof(v));
        return v;
    };

    // 1. ScopedRouterStepsPerTick RAII guard: saves, raises, updates, restores cleanly, null-safe.
    {
        alignas(16) uint8_t fakeRouter[0x200]{};
        writeI32(fakeRouter, bw::kRouterStepsPerTickOffset, 2);
        {
            bw::ScopedRouterStepsPerTick guard(fakeRouter, 16);
            EXPECT(guard.Original() == 2);
            EXPECT(readI32(fakeRouter, bw::kRouterStepsPerTickOffset) == 16);
            guard.Set(10);
            EXPECT(readI32(fakeRouter, bw::kRouterStepsPerTickOffset) == 10);
        }
        EXPECT(readI32(fakeRouter, bw::kRouterStepsPerTickOffset) == 2);

        bw::ScopedRouterStepsPerTick nullGuard(nullptr, 16);
        nullGuard.Set(8);
        EXPECT(nullGuard.Original() == 0);
    }

    // 2. ExecuteCRouterFastTick: multi-job drain, step budget cap, maxJobs cap, RAII restore, bypasses.
    {
        struct FakeTickRouter {
            alignas(16) uint8_t raw[0x200]{};
            std::vector<int32_t> queuedJobSteps;
            int32_t activeRemainingSteps = 0;
            bool failStartJob = false;

            int32_t origTickCalls = 0;
            uint32_t lastOrigDt = 0;
            int32_t startJobCalls = 0;
            int32_t stepCalls = 0;
            std::vector<int32_t> observedStepsPerTickInStep;

            void SyncFields() {
                const uint32_t q = static_cast<uint32_t>(queuedJobSteps.size());
                std::memcpy(raw + bw::kRouterQueueCountOffset, &q, sizeof(q));
                const uint8_t act = (activeRemainingSteps > 0) ? 1u : 0u;
                std::memcpy(raw + bw::kRouterActiveFlagOffset, &act, sizeof(act));
            }
        };

        struct TickAdapters {
            static void __fastcall OrigTick(void* self, void* /*edx*/, uint32_t dt) {
                auto* r = static_cast<FakeTickRouter*>(self);
                ++r->origTickCalls;
                r->lastOrigDt = dt;
            }
            static void __fastcall StartJob(void* self, void* /*edx*/) {
                auto* r = static_cast<FakeTickRouter*>(self);
                ++r->startJobCalls;
                if (r->failStartJob || r->queuedJobSteps.empty()) {
                    return;
                }
                r->activeRemainingSteps = r->queuedJobSteps.front();
                r->queuedJobSteps.erase(r->queuedJobSteps.begin());
                r->SyncFields();
            }
            static void __fastcall Step(void* self, void* /*edx*/) {
                auto* r = static_cast<FakeTickRouter*>(self);
                ++r->stepCalls;
                int32_t curSteps = 0;
                std::memcpy(&curSteps, r->raw + bw::kRouterStepsPerTickOffset, sizeof(curSteps));
                r->observedStepsPerTickInStep.push_back(curSteps);
                if (r->activeRemainingSteps > 0) {
                    --r->activeRemainingSteps;
                }
                r->SyncFields();
            }
        };

        const auto origTickFn = reinterpret_cast<bw::CRouterTickFn>(&TickAdapters::OrigTick);
        const auto startJobFn = reinterpret_cast<bw::CRouterVoidFn>(&TickAdapters::StartJob);
        const auto stepFn = reinterpret_cast<bw::CRouterVoidFn>(&TickAdapters::Step);

        bw::PathfindingConfig pf{};
        pf.enabled = true;
        pf.routerStepsPerTick = 16;
        pf.maxJobsPerTick = 4;

        // 2a. 6 queued jobs (each 2 steps) with maxJobs=4, steps=16 -> drains exactly 4 jobs (8 steps),
        //     leaves 2 jobs queued, raises [router+0x1FC] to remaining budget per job, and restores 2 on exit.
        {
            FakeTickRouter r{};
            writeI32(r.raw, bw::kRouterStepsPerTickOffset, 2);
            r.queuedJobSteps = {2, 2, 2, 2, 2, 2};
            r.SyncFields();

            bw::ExecuteCRouterFastTick(&r, 33u, pf, true, origTickFn, startJobFn, stepFn);
            EXPECT(r.origTickCalls == 0);
            EXPECT(r.startJobCalls == 4);
            EXPECT(r.stepCalls == 8);
            EXPECT(r.queuedJobSteps.size() == 2u);
            EXPECT(readU8(r.raw, bw::kRouterActiveFlagOffset) == 0u);
            EXPECT(readI32(r.raw, bw::kRouterStepsPerTickOffset) == 2);
            EXPECT(r.observedStepsPerTickInStep.size() == 8u);
            EXPECT(r.observedStepsPerTickInStep[0] == 16);
            EXPECT(r.observedStepsPerTickInStep[2] == 14);
            EXPECT(r.observedStepsPerTickInStep[4] == 12);
            EXPECT(r.observedStepsPerTickInStep[6] == 10);
        }

        // 2b. Step-budget cap across jobs: steps=10, job1=6 steps, job2=8 steps, job3=3 steps ->
        //     job1 completes (6 steps), job2 runs 4 steps and stays active (4 left), job3 stays queued.
        {
            FakeTickRouter r{};
            writeI32(r.raw, bw::kRouterStepsPerTickOffset, 3);
            r.queuedJobSteps = {6, 8, 3};
            r.SyncFields();

            bw::PathfindingConfig capped = pf;
            capped.routerStepsPerTick = 10;
            capped.maxJobsPerTick = 4;

            bw::ExecuteCRouterFastTick(&r, 16u, capped, true, origTickFn, startJobFn, stepFn);
            EXPECT(r.startJobCalls == 2);
            EXPECT(r.stepCalls == 10);
            EXPECT(r.activeRemainingSteps == 4);
            EXPECT(readU8(r.raw, bw::kRouterActiveFlagOffset) == 1u);
            EXPECT(r.queuedJobSteps.size() == 1u);
            EXPECT(readI32(r.raw, bw::kRouterStepsPerTickOffset) == 3);
            EXPECT(r.observedStepsPerTickInStep[0] == 10);
            EXPECT(r.observedStepsPerTickInStep[6] == 4);

            // Second tick finishes job2 (4 steps) and drains job3 (3 steps) cleanly.
            bw::ExecuteCRouterFastTick(&r, 16u, capped, true, origTickFn, startJobFn, stepFn);
            EXPECT(r.startJobCalls == 3);
            EXPECT(r.stepCalls == 17);
            EXPECT(r.activeRemainingSteps == 0);
            EXPECT(r.queuedJobSteps.empty());
            EXPECT(readI32(r.raw, bw::kRouterStepsPerTickOffset) == 3);
        }

        // 2c. Continuing an already-active job counts toward maxJobsPerTick and remaining step budget.
        {
            FakeTickRouter r{};
            writeI32(r.raw, bw::kRouterStepsPerTickOffset, 1);
            r.activeRemainingSteps = 3;
            r.queuedJobSteps = {2, 2};
            r.SyncFields();

            bw::PathfindingConfig twoJobs = pf;
            twoJobs.maxJobsPerTick = 2;

            bw::ExecuteCRouterFastTick(&r, 20u, twoJobs, true, origTickFn, startJobFn, stepFn);
            EXPECT(r.startJobCalls == 1); // 1 active + 1 started = 2 jobs
            EXPECT(r.stepCalls == 5);
            EXPECT(r.queuedJobSteps.size() == 1u);
            EXPECT(readI32(r.raw, bw::kRouterStepsPerTickOffset) == 1);
        }

        // 2d. Idle router (!active && queue == 0) forwards cleanly to origTick with zero mutations.
        {
            FakeTickRouter r{};
            writeI32(r.raw, bw::kRouterStepsPerTickOffset, 2);
            r.SyncFields();

            bw::ExecuteCRouterFastTick(&r, 42u, pf, true, origTickFn, startJobFn, stepFn);
            EXPECT(r.origTickCalls == 1 && r.lastOrigDt == 42u);
            EXPECT(r.startJobCalls == 0 && r.stepCalls == 0);
            EXPECT(readI32(r.raw, bw::kRouterStepsPerTickOffset) == 2);
        }

        // 2e. Defensive break if StartJob fails to activate a job (no infinite loop).
        {
            FakeTickRouter r{};
            writeI32(r.raw, bw::kRouterStepsPerTickOffset, 2);
            r.queuedJobSteps = {3};
            r.failStartJob = true;
            r.SyncFields();

            bw::ExecuteCRouterFastTick(&r, 16u, pf, true, origTickFn, startJobFn, stepFn);
            EXPECT(r.startJobCalls == 1);
            EXPECT(r.stepCalls == 0);
            EXPECT(readI32(r.raw, bw::kRouterStepsPerTickOffset) == 2);
        }

        // 2f. Multiplayer bypass (isSafeSinglePlayer == false) -> 100% vanilla origTick, zero side effects.
        {
            FakeTickRouter r{};
            writeI32(r.raw, bw::kRouterStepsPerTickOffset, 2);
            r.queuedJobSteps = {4, 4};
            r.SyncFields();

            bw::ExecuteCRouterFastTick(&r, 55u, pf, false, origTickFn, startJobFn, stepFn);
            EXPECT(r.origTickCalls == 1 && r.lastOrigDt == 55u);
            EXPECT(r.startJobCalls == 0 && r.stepCalls == 0);
            EXPECT(r.queuedJobSteps.size() == 2u);
            EXPECT(readI32(r.raw, bw::kRouterStepsPerTickOffset) == 2);
        }

        // 2g. Disabled config bypass (cfg.enabled == false) -> 100% vanilla origTick, zero side effects.
        {
            FakeTickRouter r{};
            writeI32(r.raw, bw::kRouterStepsPerTickOffset, 2);
            r.queuedJobSteps = {4};
            r.SyncFields();

            bw::PathfindingConfig disabledPf = pf;
            disabledPf.enabled = false;
            bw::ExecuteCRouterFastTick(&r, 77u, disabledPf, true, origTickFn, startJobFn, stepFn);
            EXPECT(r.origTickCalls == 1 && r.lastOrigDt == 77u);
            EXPECT(r.startJobCalls == 0 && r.stepCalls == 0);
            EXPECT(readI32(r.raw, bw::kRouterStepsPerTickOffset) == 2);
        }
    }

    // 3. ExecuteFixedSearchSlice: 26th-node-drop prevention across slice boundaries + MP/disabled bypass.
    {
        struct FakeNode {
            alignas(8) uint8_t raw[0x40]{};
            int32_t seq = 0;
            bool expanded = false;
            void SetId(uint32_t id) {
                std::memcpy(raw + bw::kNodeIdOffset, &id, sizeof(id));
            }
        };

        struct FakeUnit {
            const uintptr_t* vtable = nullptr;
            int32_t clearCount = 0;
            int32_t restoreCount = 0;
            bool footprintCleared = false;
        };

        struct FakeUnitPath {
            FakeUnit* owner = nullptr;
        };

        struct FakeNodeSet {
            std::vector<FakeNode*> items;
        };

        struct SearchTestEnv {
            alignas(16) uint8_t router[0x200]{};
            alignas(16) uint8_t job[0xD4]{};
            FakeUnit unit{};
            FakeUnitPath unitPath{};
            FakeNodeSet openSet{};
            FakeNodeSet closedSet{};
            std::vector<FakeNode*> poppedOrder;
            std::vector<FakeNode*> expandedOrder;
            std::map<int32_t, std::vector<FakeNode*>> childrenBySeq;
            int32_t simpleExpandCalls = 0;
            int32_t dirExpandCalls = 0;
            int32_t origSearchSliceCalls = 0;
            bool sawClearedFootprintDuringExpand = true;
            int32_t lastExpandEndX = -1;
            int32_t lastExpandEndY = -1;
        };

        static SearchTestEnv* s_env = nullptr;

        struct UnitVtableAdapters {
            static void __fastcall ClearFootprint(void* self, void* /*edx*/) {
                auto* u = static_cast<FakeUnit*>(self);
                ++u->clearCount;
                u->footprintCleared = true;
            }
            static void __fastcall RestoreFootprint(void* self, void* /*edx*/) {
                auto* u = static_cast<FakeUnit*>(self);
                ++u->restoreCount;
                u->footprintCleared = false;
            }
        };

        static uintptr_t s_fakeUnitVtable[32]{};
        s_fakeUnitVtable[bw::kUnitVtableClearFootprintOffset / sizeof(uintptr_t)] =
            reinterpret_cast<uintptr_t>(&UnitVtableAdapters::ClearFootprint);
        s_fakeUnitVtable[bw::kUnitVtableRestoreFootprintOffset / sizeof(uintptr_t)] =
            reinterpret_cast<uintptr_t>(&UnitVtableAdapters::RestoreFootprint);

        struct SliceAdapters {
            static FakeNodeSet* MapSet(void* setPtr) {
                if (setPtr == s_env->router + bw::kRouterOpenSetOffset) return &s_env->openSet;
                if (setPtr == s_env->router + bw::kRouterClosedSetOffset) return &s_env->closedSet;
                return nullptr;
            }
            static void __fastcall OrigSearchSlice(void* /*router*/, void* /*edx*/) {
                ++s_env->origSearchSliceCalls;
            }
            static void* __fastcall GetOwner(void* unitPathPtr, void* /*edx*/) {
                return static_cast<FakeUnitPath*>(unitPathPtr)->owner;
            }
            static bool __fastcall IsEmpty(void* setPtr, void* /*edx*/) {
                auto* s = MapSet(setPtr);
                return !s || s->items.empty();
            }
            static void* __fastcall Top(void* setPtr, void* /*edx*/) {
                auto* s = MapSet(setPtr);
                return (s && !s->items.empty()) ? s->items.front() : nullptr;
            }
            static void __fastcall Pop(void* setPtr, void* /*edx*/) {
                auto* s = MapSet(setPtr);
                if (s && !s->items.empty()) {
                    s_env->poppedOrder.push_back(s->items.front());
                    s->items.erase(s->items.begin());
                }
            }
            static void __fastcall Push(void* setPtr, void* /*edx*/, void* nodePtr) {
                auto* s = MapSet(setPtr);
                if (s) {
                    s->items.push_back(static_cast<FakeNode*>(nodePtr));
                }
            }
            static void DoExpand(void* nodePtr, int32_t endX, int32_t endY, bool directional) {
                auto* n = static_cast<FakeNode*>(nodePtr);
                n->expanded = true;
                s_env->expandedOrder.push_back(n);
                s_env->lastExpandEndX = endX;
                s_env->lastExpandEndY = endY;
                if (s_env->unitPath.owner && !s_env->unit.footprintCleared) {
                    s_env->sawClearedFootprintDuringExpand = false;
                }
                if (directional) {
                    ++s_env->dirExpandCalls;
                } else {
                    ++s_env->simpleExpandCalls;
                }
                auto it = s_env->childrenBySeq.find(n->seq);
                if (it != s_env->childrenBySeq.end()) {
                    for (FakeNode* child : it->second) {
                        s_env->openSet.items.push_back(child);
                    }
                }
            }
            static void __fastcall ExpandSimple(void* /*router*/, void* /*edx*/, void* nodePtr, int32_t endX, int32_t endY) {
                DoExpand(nodePtr, endX, endY, false);
            }
            static void __fastcall ExpandDir(void* /*router*/, void* /*edx*/, void* nodePtr, int32_t endX, int32_t endY) {
                DoExpand(nodePtr, endX, endY, true);
            }
        };

        bw::SearchSliceHelpers helpers{};
        helpers.getOwnerUnit = reinterpret_cast<bw::UnitPathGetOwnerFn>(&SliceAdapters::GetOwner);
        helpers.nodeSetIsEmpty = reinterpret_cast<bw::NodeSetIsEmptyFn>(&SliceAdapters::IsEmpty);
        helpers.nodeSetTop = reinterpret_cast<bw::NodeSetTopFn>(&SliceAdapters::Top);
        helpers.nodeSetPop = reinterpret_cast<bw::NodeSetPopFn>(&SliceAdapters::Pop);
        helpers.nodeSetPush = reinterpret_cast<bw::NodeSetPushFn>(&SliceAdapters::Push);
        helpers.expandSimple = reinterpret_cast<bw::CRouterExpandFn>(&SliceAdapters::ExpandSimple);
        helpers.expandDirectional = reinterpret_cast<bw::CRouterExpandFn>(&SliceAdapters::ExpandDir);
        const auto origSliceFn = reinterpret_cast<bw::CRouterVoidFn>(&SliceAdapters::OrigSearchSlice);
        EXPECT(helpers.IsValid());

        auto makeNodeId = [](uint32_t x, uint32_t y, uint32_t dir) -> uint32_t {
            return (x & 0x3FFFu) | ((y & 0x3FFFu) << 14u) | ((dir & 7u) << 28u);
        };

        auto initEnv = [&](SearchTestEnv& env, int32_t turnAfterSteps, int32_t maxTurns,
                           int32_t endDir, uint32_t goalId, int32_t iterLimit, bool partialAllowed,
                           bool attachUnit) {
            env.unit.vtable = s_fakeUnitVtable;
            env.unitPath.owner = attachUnit ? &env.unit : nullptr;
            writePtr(env.job, bw::kJobUnitPathOffset, attachUnit ? &env.unitPath : nullptr);
            writeI32(env.job, bw::kJobTurnAfterStepsOffset, turnAfterSteps);
            writeI32(env.job, bw::kJobMaxTurnsOffset, maxTurns);
            writePtr(env.router, bw::kRouterActiveJobOffset, env.job);
            writeI32(env.router, bw::kRouterEndXOffset, 100);
            writeI32(env.router, bw::kRouterEndYOffset, 200);
            writeI32(env.router, bw::kRouterEndDirOffset, endDir);
            writeU32(env.router, bw::kRouterGoalNodeIdOffset, goalId);
            writeI32(env.router, bw::kRouterIterCountOffset, 0);
            writeI32(env.router, bw::kRouterIterLimitOffset, iterLimit);
            writeU8(env.router, bw::kRouterPartialAllowedOffset, partialAllowed ? 1u : 0u);
            writeU8(env.router, bw::kRouterSearchActiveOffset, 1u);
            writeU8(env.router, bw::kRouterSearchSucceededOffset, 0u);
            s_env = &env;
        };

        bw::PathfindingConfig pf{};
        pf.enabled = true;
        pf.fixNodeDropBug = true;

        // 3a. 26th-node-drop regression (goal is the 26th node in OPEN, simple mode, EndDir == -1).
        //     In vanilla, slice 1 popped node #26 into CLOSED and returned without checking goal.
        //     With fix, slice 1 stops at 25 leaving node #26 in OPEN, and slice 2 finds the goal!
        {
            SearchTestEnv env{};
            std::vector<FakeNode> nodes(26);
            for (int i = 0; i < 26; ++i) {
                nodes[static_cast<size_t>(i)].seq = i + 1;
                // Node #26 has matching (x,y)=(100,200) with a different dir bit (5 vs 1); EndDir==-1 ignores dir.
                nodes[static_cast<size_t>(i)].SetId(
                    i == 25 ? makeNodeId(100, 200, 5) : makeNodeId(static_cast<uint32_t>(i + 1), 10, 0));
                env.openSet.items.push_back(&nodes[static_cast<size_t>(i)]);
            }
            initEnv(env, 0, 4, -1, makeNodeId(100, 200, 1), 1024, false, true);

            // Slice 1: expands nodes 1..25, leaves node 26 safely in OPEN!
            bw::ExecuteFixedSearchSlice(env.router, pf, true, origSliceFn, helpers);
            EXPECT(env.origSearchSliceCalls == 0);
            EXPECT(readU8(env.router, bw::kRouterSearchActiveOffset) == 1u);
            EXPECT(readI32(env.router, bw::kRouterIterCountOffset) == 25);
            EXPECT(env.poppedOrder.size() == 25u);
            EXPECT(env.expandedOrder.size() == 25u);
            EXPECT(env.simpleExpandCalls == 25 && env.dirExpandCalls == 0);
            EXPECT(env.openSet.items.size() == 1u && env.openSet.items.front() == &nodes[25]);
            EXPECT(env.unit.clearCount == 1 && env.unit.restoreCount == 1 && !env.unit.footprintCleared);
            EXPECT(env.sawClearedFootprintDuringExpand);
            EXPECT(env.lastExpandEndX == 100 && env.lastExpandEndY == 200);

            // Slice 2: pops node 26, matches goal, succeeds!
            bw::ExecuteFixedSearchSlice(env.router, pf, true, origSliceFn, helpers);
            EXPECT(readU8(env.router, bw::kRouterSearchActiveOffset) == 0u);
            EXPECT(readU8(env.router, bw::kRouterSearchSucceededOffset) == 1u);
            EXPECT(readPtr(env.router, bw::kRouterCurrentNodeOffset) == &nodes[25]);
            EXPECT(readI32(env.router, bw::kRouterIterCountOffset) == 26);
            EXPECT(env.unit.clearCount == 2 && env.unit.restoreCount == 2 && !env.unit.footprintCleared);
        }

        // 3b. 26th-node-drop regression (chokepoint bridge at #26 -> expands #27 goal, directional mode,
        //     exact EndDir != -1 check: same XY with wrong dir does NOT falsely match, exact dir matches!).
        {
            SearchTestEnv env{};
            std::vector<FakeNode> nodes(28);
            for (int i = 0; i < 26; ++i) {
                nodes[static_cast<size_t>(i)].seq = i + 1;
                // Node #26 has goal XY (100,200) but wrong dir=3 (goal requires dir=2),
                // and is the ONLY bridge node whose expansion pushes node #27 (exact goal dir=2).
                nodes[static_cast<size_t>(i)].SetId(
                    i == 25 ? makeNodeId(100, 200, 3) : makeNodeId(static_cast<uint32_t>(i + 1), 20, 0));
                env.openSet.items.push_back(&nodes[static_cast<size_t>(i)]);
            }
            nodes[26].seq = 27;
            nodes[26].SetId(makeNodeId(100, 200, 2)); // exact goal
            env.childrenBySeq[26] = {&nodes[26]};

            // TurnAfterSteps=1 -> directional mode.
            initEnv(env, 1, 4, 2, makeNodeId(100, 200, 2), 1024, false, true);

            bw::ExecuteFixedSearchSlice(env.router, pf, true, origSliceFn, helpers);
            EXPECT(readU8(env.router, bw::kRouterSearchActiveOffset) == 1u);
            EXPECT(env.dirExpandCalls == 25 && env.simpleExpandCalls == 0);
            EXPECT(!nodes[25].expanded);

            bw::ExecuteFixedSearchSlice(env.router, pf, true, origSliceFn, helpers);
            EXPECT(nodes[25].expanded); // 26th node WAS expanded!
            EXPECT(readU8(env.router, bw::kRouterSearchActiveOffset) == 0u);
            EXPECT(readU8(env.router, bw::kRouterSearchSucceededOffset) == 1u);
            EXPECT(readPtr(env.router, bw::kRouterCurrentNodeOffset) == &nodes[26]);
            EXPECT(env.dirExpandCalls == 26 && env.simpleExpandCalls == 0);
        }

        // 3c. Multi-slice chain of 55 nodes (25 + 25 + 5 across 3 slices, MaxTurns=3 -> directional):
        //     verifies every single node (including #26 and #51) is visited with zero drops.
        {
            SearchTestEnv env{};
            std::vector<FakeNode> nodes(55);
            for (int i = 0; i < 55; ++i) {
                nodes[static_cast<size_t>(i)].seq = i + 1;
                nodes[static_cast<size_t>(i)].SetId(makeNodeId(static_cast<uint32_t>(i + 1), 30, 0));
                if (i > 0) {
                    env.childrenBySeq[i] = {&nodes[static_cast<size_t>(i)]};
                }
            }
            env.openSet.items.push_back(&nodes[0]);
            initEnv(env, 0, 3, -1, makeNodeId(55, 30, 0), 1024, false, false);

            int slices = 0;
            while (readU8(env.router, bw::kRouterSearchActiveOffset) != 0u && slices < 10) {
                bw::ExecuteFixedSearchSlice(env.router, pf, true, origSliceFn, helpers);
                ++slices;
            }
            EXPECT(slices == 3);
            EXPECT(readU8(env.router, bw::kRouterSearchSucceededOffset) == 1u);
            EXPECT(readPtr(env.router, bw::kRouterCurrentNodeOffset) == &nodes[54]);
            EXPECT(env.poppedOrder.size() == 55u);
            EXPECT(env.expandedOrder.size() == 54u);
            EXPECT(env.dirExpandCalls == 54 && env.simpleExpandCalls == 0);
            EXPECT(nodes[25].expanded && nodes[50].expanded);
            // Null unitPath skips footprint vfuncs safely.
            EXPECT(env.unit.clearCount == 0 && env.unit.restoreCount == 0);
        }

        // 3d. Exhaustion semantics: partialAllowed=1 picks CLOSED.Top() & succeeds; partialAllowed=0 fails;
        //     P1-02 regression: partialAllowed=1 with empty OPEN and empty CLOSED MUST fail (succeeded=0, result=nullptr).
        {
            SearchTestEnv env{};
            FakeNode n1{};
            n1.seq = 1;
            n1.SetId(makeNodeId(1, 1, 0));
            env.openSet.items.push_back(&n1);
            initEnv(env, 0, 4, -1, makeNodeId(99, 99, 0), 1024, true, true);

            bw::ExecuteFixedSearchSlice(env.router, pf, true, origSliceFn, helpers);
            EXPECT(readU8(env.router, bw::kRouterSearchActiveOffset) == 0u);
            EXPECT(readU8(env.router, bw::kRouterSearchSucceededOffset) == 1u);
            EXPECT(readPtr(env.router, bw::kRouterCurrentNodeOffset) == &n1);
        }
        {
            SearchTestEnv env{};
            FakeNode n1{};
            n1.seq = 1;
            n1.SetId(makeNodeId(1, 1, 0));
            env.openSet.items.push_back(&n1);
            initEnv(env, 0, 4, -1, makeNodeId(99, 99, 0), 1024, false, true);

            bw::ExecuteFixedSearchSlice(env.router, pf, true, origSliceFn, helpers);
            EXPECT(readU8(env.router, bw::kRouterSearchActiveOffset) == 0u);
            EXPECT(readU8(env.router, bw::kRouterSearchSucceededOffset) == 0u);
        }
        {
            SearchTestEnv env{};
            // Empty OPEN and empty CLOSED with allowPartial=1 must satisfy succeeded => (resultNode != nullptr).
            initEnv(env, 0, 4, -1, makeNodeId(99, 99, 0), 1024, true, true);

            bw::ExecuteFixedSearchSlice(env.router, pf, true, origSliceFn, helpers);
            EXPECT(readU8(env.router, bw::kRouterSearchActiveOffset) == 0u);
            EXPECT(readU8(env.router, bw::kRouterSearchSucceededOffset) == 0u);
            EXPECT(readPtr(env.router, bw::kRouterCurrentNodeOffset) == nullptr);
        }

        // 3e. Bypasses: MP (isSafeSinglePlayer==false), Enabled=0, and FixNodeDropBug=0 all call origSearchSlice cleanly.
        {
            SearchTestEnv env{};
            FakeNode n1{};
            n1.seq = 1;
            n1.SetId(makeNodeId(1, 1, 0));
            env.openSet.items.push_back(&n1);
            initEnv(env, 0, 4, -1, makeNodeId(1, 1, 0), 1024, false, true);

            bw::ExecuteFixedSearchSlice(env.router, pf, false, origSliceFn, helpers);
            EXPECT(env.origSearchSliceCalls == 1);
            EXPECT(env.poppedOrder.empty() && env.unit.clearCount == 0);

            bw::PathfindingConfig pfDisabled = pf;
            pfDisabled.enabled = false;
            bw::ExecuteFixedSearchSlice(env.router, pfDisabled, true, origSliceFn, helpers);
            EXPECT(env.origSearchSliceCalls == 2);
            EXPECT(env.poppedOrder.empty() && env.unit.clearCount == 0);

            bw::PathfindingConfig pfNoFix = pf;
            pfNoFix.fixNodeDropBug = false;
            bw::ExecuteFixedSearchSlice(env.router, pfNoFix, true, origSliceFn, helpers);
            EXPECT(env.origSearchSliceCalls == 3);
            EXPECT(env.poppedOrder.empty() && env.unit.clearCount == 0);
        }

        s_env = nullptr;
    }

    // 4. Negative byte-decoder checks & InstallPathfindingRouterPatch config gating.
    {
        std::vector<uint8_t> zeros(0x200, 0x00u);
        EXPECT(!bw::ResolveCRouterTickBindings(nullptr, 0x100, 0x00672A20u).has_value());
        EXPECT(!bw::ResolveCRouterTickBindings(zeros.data(), 0x40, 0x00672A20u).has_value());
        EXPECT(!bw::ResolveCRouterTickBindings(zeros.data(), zeros.size(), 0x00672A20u).has_value());
        EXPECT(!bw::ResolveSearchSliceBindings(nullptr, 0x200, 0x006761E0u).has_value());
        EXPECT(!bw::ResolveSearchSliceBindings(zeros.data(), 0x100, 0x006761E0u).has_value());
        EXPECT(!bw::ResolveSearchSliceBindings(zeros.data(), zeros.size(), 0x006761E0u).has_value());

        bw::Config disabledAll{};
        disabledAll.enabled = false;
        EXPECT(!bw::InstallPathfindingRouterPatch(disabledAll));

        bw::Config disabledPath{};
        disabledPath.pathfinding.enabled = false;
        EXPECT(!bw::InstallPathfindingRouterPatch(disabledPath));
    }
}

void TestSmartAStarCore() {
    // 1. RetailNode32 layout, exact offsets, key packing, and retail 8-direction geometry.
    {
        EXPECT(sizeof(bw::RetailNode32) == 0x38u);
        EXPECT(offsetof(bw::RetailNode32, parent) == 0x00u);
        EXPECT(offsetof(bw::RetailNode32, children) == 0x04u);
        EXPECT(offsetof(bw::RetailNode32, h) == 0x24u);
        EXPECT(offsetof(bw::RetailNode32, g) == 0x28u);
        EXPECT(offsetof(bw::RetailNode32, edgeCost) == 0x2Cu);
        EXPECT(offsetof(bw::RetailNode32, key) == 0x30u);
        EXPECT(offsetof(bw::RetailNode32, backward) == 0x34u);

        const int32_t expectedDx[8] = {0, -1, -1, -1, 0, +1, +1, +1};
        const int32_t expectedDy[8] = {-1, -1, 0, +1, +1, +1, 0, -1};
        for (int32_t d = 0; d < 8; ++d) {
            EXPECT(bw::kSmartAStarDirDelta[d].dx == expectedDx[d]);
            EXPECT(bw::kSmartAStarDirDelta[d].dy == expectedDy[d]);
            const int32_t rev = (d + 4) & 7;
            EXPECT(bw::kSmartAStarDirDelta[rev].dx == -expectedDx[d]);
            EXPECT(bw::kSmartAStarDirDelta[rev].dy == -expectedDy[d]);
        }

        EXPECT(bw::SmartAStarDirStepDiff(0, 0) == 0);
        EXPECT(bw::SmartAStarDirStepDiff(0, 7) == 1);
        EXPECT(bw::SmartAStarDirStepDiff(7, 0) == 1);
        EXPECT(bw::SmartAStarDirStepDiff(1, 6) == 3);
        EXPECT(bw::SmartAStarDirStepDiff(2, 6) == 4);

        const uint32_t packed = bw::PackRetailNodeKey(1234, 5678, 5);
        EXPECT(bw::UnpackRetailNodeX(packed) == 1234);
        EXPECT(bw::UnpackRetailNodeY(packed) == 5678);
        EXPECT(bw::UnpackRetailNodeDir(packed) == 5);
        EXPECT((packed & 0x80000000u) == 0u);

        const uint64_t kFwd0 = bw::PackSmartStateKey(10, 20, 3, false, 0);
        const uint64_t kRev0 = bw::PackSmartStateKey(10, 20, 3, true, 0);
        const uint64_t kFwd1 = bw::PackSmartStateKey(10, 20, 3, false, 1);
        EXPECT(kFwd0 != kRev0);
        EXPECT(kFwd0 != kFwd1);
        EXPECT(kRev0 != kFwd1);

        bw::SmartAStarParams pSimple{};
        pSimple.turnAfterSteps = 0;
        pSimple.maxTurns = 4;
        EXPECT(bw::IsSmartAStarSimpleMode(pSimple));
        pSimple.maxTurns = 3;
        EXPECT(!bw::IsSmartAStarSimpleMode(pSimple));
        pSimple.maxTurns = 4;
        pSimple.turnAfterSteps = 1;
        EXPECT(!bw::IsSmartAStarSimpleMode(pSimple));
    }

    struct SyntheticGrid {
        int32_t width = 0;
        int32_t height = 0;
        std::vector<uint8_t> blocked;
        std::vector<float> cellCost;
        std::map<std::tuple<int32_t, int32_t, int32_t, int32_t, int32_t>, float> edgeOverrides;

        SyntheticGrid(int32_t w, int32_t h)
            : width(w), height(h),
              blocked(static_cast<size_t>(w * h), 0u),
              cellCost(static_cast<size_t>(w * h), 1.0f) {}

        bool InBounds(int32_t x, int32_t y) const noexcept {
            return x >= 0 && y >= 0 && x < width && y < height;
        }
        void SetWall(int32_t x, int32_t y) {
            if (InBounds(x, y)) {
                blocked[static_cast<size_t>(y * width + x)] = 1u;
            }
        }
        void ClearWall(int32_t x, int32_t y) {
            if (InBounds(x, y)) {
                blocked[static_cast<size_t>(y * width + x)] = 0u;
            }
        }
        void SetCellCost(int32_t x, int32_t y, float mult) {
            if (InBounds(x, y)) {
                cellCost[static_cast<size_t>(y * width + x)] = mult;
            }
        }
        bool IsBlocked(int32_t x, int32_t y) const noexcept {
            if (!InBounds(x, y)) return true;
            return blocked[static_cast<size_t>(y * width + x)] != 0u;
        }

        static float MoveCost(void* ud, int32_t fx, int32_t fy, int32_t tx, int32_t ty, int32_t facing) {
            const auto* g = static_cast<const SyntheticGrid*>(ud);
            if (!g || g->IsBlocked(tx, ty)) {
                return -1.0f;
            }
            const auto it = g->edgeOverrides.find(std::make_tuple(fx, fy, tx, ty, facing));
            if (it != g->edgeOverrides.end()) {
                return it->second;
            }
            const int32_t dx = tx - fx;
            const int32_t dy = ty - fy;
            const float dist = (dx != 0 && dy != 0) ? 1.41421356f : 1.0f;
            return dist * g->cellCost[static_cast<size_t>(ty * g->width + tx)];
        }

        static float FootprintCost(void* ud, int32_t x, int32_t y, int32_t /*dir*/) {
            const auto* g = static_cast<const SyntheticGrid*>(ud);
            if (!g || g->IsBlocked(x, y)) {
                return -1.0f;
            }
            return g->cellCost[static_cast<size_t>(y * g->width + x)];
        }

        bw::SmartAStarCallbacks Callbacks(bool withFootprint = false) {
            bw::SmartAStarCallbacks cb{};
            cb.moveCost = &SyntheticGrid::MoveCost;
            cb.footprintCost = withFootprint ? &SyntheticGrid::FootprintCost : nullptr;
            cb.userData = this;
            return cb;
        }
    };

    auto verifyChainIntegrity = [&](const bw::SmartAStarSolver& solver,
                                    const SyntheticGrid& grid,
                                    bool expectSimple,
                                    bool enforceDiagGuard) {
        EXPECT(solver.Succeeded());
        const auto& chain = solver.ResultChain();
        EXPECT(!chain.empty());
        const bw::RetailNode32* tail = solver.ResultNode();
        EXPECT(tail == &chain.back());

        // Walk linked list backwards from ResultNode() and confirm exact 1:1 correspondence.
        size_t walked = 0;
        const bw::RetailNode32* cur = tail;
        while (cur != nullptr && walked <= chain.size()) {
            const size_t expectedIdx = chain.size() - 1 - walked;
            EXPECT(cur == &chain[expectedIdx]);
            for (int c = 0; c < 8; ++c) {
                EXPECT(cur->children[c] == nullptr);
            }
            cur = cur->parent;
            ++walked;
        }
        EXPECT(walked == chain.size());
        EXPECT(cur == nullptr);

        // Root invariants.
        EXPECT(chain[0].parent == nullptr);
        EXPECT(std::fabs(chain[0].g) < 1e-6f);
        EXPECT(std::fabs(chain[0].edgeCost) < 1e-6f);

        // Step-by-step geometry, passability, and cost consistency.
        for (size_t i = 0; i < chain.size(); ++i) {
            const int32_t x = bw::UnpackRetailNodeX(chain[i].key);
            const int32_t y = bw::UnpackRetailNodeY(chain[i].key);
            const int32_t dir = bw::UnpackRetailNodeDir(chain[i].key);
            EXPECT(!grid.IsBlocked(x, y));
            if (expectSimple) {
                EXPECT(dir == 0);
                EXPECT(chain[i].backward == 0u);
            }
            if (i > 0) {
                const int32_t px = bw::UnpackRetailNodeX(chain[i - 1].key);
                const int32_t py = bw::UnpackRetailNodeY(chain[i - 1].key);
                const int32_t dx = x - px;
                const int32_t dy = y - py;
                EXPECT(std::abs(dx) <= 1 && std::abs(dy) <= 1 && (dx != 0 || dy != 0));
                EXPECT(chain[i].edgeCost > 0.0f);
                EXPECT(std::fabs((chain[i - 1].g + chain[i].edgeCost) - chain[i].g) < 1e-3f);
                if (enforceDiagGuard && dx != 0 && dy != 0) {
                    EXPECT(!grid.IsBlocked(px + dx, py));
                    EXPECT(!grid.IsBlocked(px, py + dy));
                }
                if (!expectSimple) {
                    const int32_t moveDir = chain[i].backward ? ((dir + 4) & 7) : dir;
                    EXPECT(dx == bw::kSmartAStarDirDelta[moveDir].dx);
                    EXPECT(dy == bw::kSmartAStarDirDelta[moveDir].dy);
                }
            }
        }
    };

    // 2. Simple mode: optimal routing around an L-shaped wall + diagonal corner-cutting guard.
    {
        SyntheticGrid grid(12, 12);
        // L-shaped barrier blocking direct path from (1,1) to (9,9).
        for (int32_t y = 1; y <= 7; ++y) {
            grid.SetWall(5, y);
        }
        for (int32_t x = 1; x <= 5; ++x) {
            grid.SetWall(x, 7);
        }
        // Leave a gap at (0,7) and (5,0) and (5,8).

        bw::SmartAStarParams p{};
        p.startX = 2;
        p.startY = 2;
        p.goalX = 9;
        p.goalY = 8;
        p.turnAfterSteps = 0;
        p.maxTurns = 4;
        p.allowDiagWithoutOrthogonals = false;
        p.maxExpansions = 1024;
        p.gridWidth = grid.width;
        p.gridHeight = grid.height;

        bw::SmartAStarSolver solver;
        EXPECT(solver.Begin(p, grid.Callbacks(true)));
        EXPECT(solver.IsSimpleMode());
        EXPECT(solver.StepSlice(1024) == bw::SmartAStarStatus::Succeeded);
        verifyChainIntegrity(solver, grid, true, true);
        EXPECT(bw::UnpackRetailNodeX(solver.ResultNode()->key) == 9);
        EXPECT(bw::UnpackRetailNodeY(solver.ResultNode()->key) == 8);
        EXPECT(std::fabs(solver.ResultNode()->h) < 1e-5f);
    }

    // 2b. Diagonal corner-cutting guard (false vs true) in simple mode.
    {
        SyntheticGrid grid(7, 7);
        // Vertical wall at x=3 except a diagonal pinch: wall at (3,0..2) and (3,4..6),
        // plus wall at (2,3) and (4,3) -> Wait: build a classic diagonal corner squeeze:
        // Start (2,2), Goal (4,4), walls at (3,2) and (2,3) so (2,2)->(3,3) is a diagonal corner cut!
        // Block the entire x=3 column except (3,3), and block (2,3) so the ONLY diagonal shortcut
        // from (2,2) to (3,3) cuts past both (3,2) and (2,3), while an alternate route goes around (3,0).
        for (int32_t y = 1; y <= 6; ++y) {
            grid.SetWall(3, y);
        }
        grid.ClearWall(3, 3);
        grid.SetWall(2, 3);
        grid.SetWall(4, 2);

        bw::SmartAStarParams p{};
        p.startX = 2;
        p.startY = 2;
        p.goalX = 4;
        p.goalY = 3;
        p.turnAfterSteps = 0;
        p.maxTurns = 4;
        p.maxExpansions = 512;
        p.gridWidth = grid.width;
        p.gridHeight = grid.height;

        // With guard enabled (false): cannot squeeze (2,2)->(3,3) past walls (3,2) and (2,3);
        // must route around y=0!
        p.allowDiagWithoutOrthogonals = false;
        bw::SmartAStarSolver guarded;
        EXPECT(guarded.Begin(p, grid.Callbacks()));
        EXPECT(guarded.StepSlice(512) == bw::SmartAStarStatus::Succeeded);
        verifyChainIntegrity(guarded, grid, true, true);
        const float guardedCost = guarded.ResultNode()->g;

        // With guard disabled (true): cuts directly (2,2)->(3,3)->(4,3).
        p.allowDiagWithoutOrthogonals = true;
        bw::SmartAStarSolver unguarded;
        EXPECT(unguarded.Begin(p, grid.Callbacks()));
        EXPECT(unguarded.StepSlice(512) == bw::SmartAStarStatus::Succeeded);
        verifyChainIntegrity(unguarded, grid, true, false);
        const float unguardedCost = unguarded.ResultNode()->g;

        EXPECT(unguardedCost < 2.5f); // 1.414 + 1.0 = 2.414
        EXPECT(guardedCost > unguardedCost + 2.0f);
    }

    // 2c. P1-01 regression: ExpandSimpleNode passes exact moveDir (0..7) to callbacks_.moveCost
    //     for both cardinal and diagonal checks while keeping normalized dir=0 in simple-mode keys.
    {
        struct DirCheckingEnv {
            uint32_t observedDirMask = 0u;
            bool anyMismatch = false;
            bool blockDir5AtCenter = false;

            static int32_t ExpectedDir(int32_t fx, int32_t fy, int32_t tx, int32_t ty) noexcept {
                const int32_t dx = tx - fx;
                const int32_t dy = ty - fy;
                for (int32_t d = 0; d < bw::kSmartAStarDirCount; ++d) {
                    if (bw::kSmartAStarDirDelta[d].dx == dx && bw::kSmartAStarDirDelta[d].dy == dy) {
                        return d;
                    }
                }
                return -1;
            }

            static float MoveCost(void* ud, int32_t fx, int32_t fy, int32_t tx, int32_t ty, int32_t facing) {
                auto* env = static_cast<DirCheckingEnv*>(ud);
                const int32_t expDir = ExpectedDir(fx, fy, tx, ty);
                if (expDir < 0 || facing != expDir) {
                    env->anyMismatch = true;
                    return -1.0f;
                }
                env->observedDirMask |= (1u << static_cast<uint32_t>(facing));
                if (env->blockDir5AtCenter && fx == 2 && fy == 2 && facing == 5) {
                    return -1.0f;
                }
                return ((facing & 1) != 0) ? 1.41421356f : 1.0f;
            }
        };

        DirCheckingEnv env{};
        bw::SmartAStarCallbacks cb{};
        cb.moveCost = &DirCheckingEnv::MoveCost;
        cb.userData = &env;

        bw::SmartAStarParams p{};
        p.startX = 2;
        p.startY = 2;
        p.goalX = 4;
        p.goalY = 4;
        p.turnAfterSteps = 0;
        p.maxTurns = 4;
        p.allowDiagWithoutOrthogonals = false;
        p.maxExpansions = 256;
        p.gridWidth = 5;
        p.gridHeight = 5;

        bw::SmartAStarSolver solver;
        EXPECT(solver.Begin(p, cb));
        EXPECT(solver.IsSimpleMode());
        EXPECT(solver.StepSlice(256) == bw::SmartAStarStatus::Succeeded);
        EXPECT(!env.anyMismatch);
        EXPECT(env.observedDirMask == 0xFFu); // All 8 directions (cardinal 0,2,4,6 + diagonal 1,3,5,7)
        for (const auto& node : solver.ResultChain()) {
            EXPECT(bw::UnpackRetailNodeDir(node.key) == 0);
            EXPECT(node.backward == 0u);
        }
        EXPECT(std::fabs(solver.ResultNode()->g - (2.0f * 1.41421356f)) < 1e-3f);

        // Direction-dependent obstacle on SE (facing == 5) at (2,2)->(3,3) must be honored
        // (would be missed if ExpandSimpleNode passed constant 0 instead of moveDir).
        DirCheckingEnv envBlocked{};
        envBlocked.blockDir5AtCenter = true;
        cb.userData = &envBlocked;
        p.allowDiagWithoutOrthogonals = true;
        bw::SmartAStarSolver solverBlocked;
        EXPECT(solverBlocked.Begin(p, cb));
        EXPECT(solverBlocked.StepSlice(256) == bw::SmartAStarStatus::Succeeded);
        EXPECT(!envBlocked.anyMismatch);
        EXPECT(solverBlocked.ResultNode()->g > (2.0f * 1.41421356f) + 0.5f);
        for (const auto& node : solverBlocked.ResultChain()) {
            EXPECT(bw::UnpackRetailNodeDir(node.key) == 0);
            EXPECT(node.backward == 0u);
        }
    }

    // 3. Directional mode: optimal forward routing + diagonal corner guard.
    {
        SyntheticGrid grid(16, 16);
        for (int32_t y = 2; y <= 10; ++y) {
            grid.SetWall(7, y);
        }
        bw::SmartAStarParams p{};
        p.startX = 2;
        p.startY = 6;
        p.startDir = 6; // East
        p.goalX = 12;
        p.goalY = 6;
        p.goalDir = -1;
        p.turnAfterSteps = 1;
        p.maxTurns = 1;
        p.turnPenalty = 1.05f;
        p.backwardAllowed = false;
        p.allowDiagWithoutOrthogonals = false;
        p.allowInitialTurn = true;
        p.maxExpansions = 2048;
        p.gridWidth = grid.width;
        p.gridHeight = grid.height;

        bw::SmartAStarSolver solver;
        EXPECT(solver.Begin(p, grid.Callbacks(true)));
        EXPECT(!solver.IsSimpleMode());
        EXPECT(solver.StepSlice(2048) == bw::SmartAStarStatus::Succeeded);
        verifyChainIntegrity(solver, grid, false, true);
        EXPECT(bw::UnpackRetailNodeX(solver.ResultNode()->key) == 12);
        EXPECT(bw::UnpackRetailNodeY(solver.ResultNode()->key) == 6);
        for (const auto& node : solver.ResultChain()) {
            EXPECT(node.backward == 0u);
        }
    }

    // 4. Directional mode: tight dead-end reversing (forward blocked, reverses out cleanly).
    {
        SyntheticGrid grid(16, 16);
        // 1-cell wide dead-end chute at x=4, y=2..6 facing North into wall at (4,1).
        grid.SetWall(4, 1);
        for (int32_t y = 1; y <= 6; ++y) {
            grid.SetWall(3, y);
            grid.SetWall(5, y);
        }
        // Opens up at y >= 7; goal is East at (11, 8).

        bw::SmartAStarParams p{};
        p.startX = 4;
        p.startY = 2;
        p.startDir = 0; // North (directly into dead-end wall!)
        p.goalX = 11;
        p.goalY = 8;
        p.goalDir = -1;
        p.turnAfterSteps = 1;
        p.maxTurns = 1;
        p.turnPenalty = 1.05f;
        p.backwardAllowed = true;
        p.backwardPenalty = 1.35f;
        p.backwardChangePenalty = 1.5f;
        p.allowDiagWithoutOrthogonals = false;
        p.allowInitialTurn = true;
        p.maxExpansions = 4096;
        p.gridWidth = grid.width;
        p.gridHeight = grid.height;

        bw::SmartAStarSolver solver;
        EXPECT(solver.Begin(p, grid.Callbacks(true)));
        EXPECT(solver.StepSlice(4096) == bw::SmartAStarStatus::Succeeded);
        verifyChainIntegrity(solver, grid, false, true);
        EXPECT(bw::UnpackRetailNodeX(solver.ResultNode()->key) == 11);
        EXPECT(bw::UnpackRetailNodeY(solver.ResultNode()->key) == 8);

        // Must have reversed out of the dead-end chute at least through y=3..6.
        int32_t reverseSteps = 0;
        for (size_t i = 1; i < solver.ResultChain().size(); ++i) {
            if (solver.ResultChain()[i].backward != 0u) {
                ++reverseSteps;
            }
        }
        EXPECT(reverseSteps >= 4);
        EXPECT(solver.ResultChain()[1].backward == 1u);
        EXPECT(bw::UnpackRetailNodeX(solver.ResultChain()[1].key) == 4);
        EXPECT(bw::UnpackRetailNodeY(solver.ResultChain()[1].key) == 3);

        // Same dead-end with backwardAllowed=false MUST fail cleanly.
        p.backwardAllowed = false;
        bw::SmartAStarSolver noReverse;
        EXPECT(noReverse.Begin(p, grid.Callbacks(true)));
        EXPECT(noReverse.StepSlice(4096) == bw::SmartAStarStatus::Failed);
        EXPECT(!noReverse.Succeeded());
        EXPECT(noReverse.ResultNode() == nullptr);
        EXPECT(noReverse.ResultChain().empty());
    }

    // 5. Zero forward/reverse CLOSED collision at identical (x, y, dir).
    //    Forward detour reaches (5, 5, dir=0, backward=false) at g ~ 4.33 and closes FIRST.
    //    Direct reverse reaches (5, 5, dir=0, backward=true) at g = 11.35 and must NOT collide
    //    with CLOSED, because continuing reverse to goal (4, 6, dir=7) costs ~13.35 whereas
    //    shifting from forward to reverse at (5, 5) with backwardChangePenalty=10 costs ~16.34.
    {
        SyntheticGrid grid(10, 8);
        for (int32_t y = 0; y < grid.height; ++y) {
            for (int32_t x = 0; x < grid.width; ++x) {
                grid.SetWall(x, y);
            }
        }
        grid.ClearWall(5, 4); // start
        grid.ClearWall(6, 5); // forward detour hop 1
        grid.ClearWall(5, 6); // forward detour hop 2
        grid.ClearWall(5, 5); // convergence cell (both fwd and rev reach (5,5,dir=0))
        grid.ClearWall(4, 6); // goal (goalDir=7, only reachable by reversing SW from (5,5))
        for (int32_t d = 0; d < 8; ++d) {
            grid.edgeOverrides[std::make_tuple(5, 6, 4, 6, d)] = -1.0f;
            grid.edgeOverrides[std::make_tuple(4, 6, 5, 6, d)] = -1.0f;
        }

        bw::SmartAStarParams p{};
        p.startX = 5;
        p.startY = 4;
        p.startDir = 0;
        p.goalX = 4;
        p.goalY = 6;
        p.goalDir = 7;
        p.turnAfterSteps = 0;
        p.maxTurns = 3; // directional (< 4)
        p.turnPenalty = 1.05f;
        p.backwardAllowed = true;
        p.backwardPenalty = 1.35f;
        p.backwardChangePenalty = 10.0f;
        p.allowDiagWithoutOrthogonals = true;
        p.allowInitialTurn = true;
        p.maxExpansions = 1024;
        p.gridWidth = grid.width;
        p.gridHeight = grid.height;

        bw::SmartAStarSolver solver;
        EXPECT(solver.Begin(p, grid.Callbacks()));
        EXPECT(solver.StepSlice(1024) == bw::SmartAStarStatus::Succeeded);
        verifyChainIntegrity(solver, grid, false, false);
        // Must take the 2-step pure-reverse route (~13.35), NOT the 4-step forward+shift route (~16.34).
        EXPECT(solver.ResultChain().size() == 3u);
        EXPECT(solver.ResultNode()->g < 14.0f);
        EXPECT(bw::UnpackRetailNodeDir(solver.ResultNode()->key) == 7);
        EXPECT(solver.ResultChain()[1].backward == 1u);
        EXPECT(solver.ResultChain()[2].backward == 1u);
    }

    // 5b. Zero straightStepsCapped CLOSED collision at identical (x, y, dir, backward):
    //     Path A ((2,5)->(3,4)->(4,4)) reaches (4,4,dir=6,fwd,straight=0) first at g~2.46 but
    //     cannot turn at (4,4) because straight=0 < turnAfterSteps=1 and (5,4) is walled.
    //     Path B ((2,5)->(2,4)->(3,4)->(4,4)) reaches (4,4,dir=6,fwd,straight=1) at g~3.10 and
    //     turns cleanly into goal (5,5,dir=5).
    {
        SyntheticGrid grid(8, 8);
        for (int32_t y = 0; y < grid.height; ++y) {
            for (int32_t x = 0; x < grid.width; ++x) {
                grid.SetWall(x, y);
            }
        }
        grid.ClearWall(2, 5); // start
        grid.ClearWall(2, 4); // Path B hop 1
        grid.ClearWall(3, 4); // shared (3,4)
        grid.ClearWall(4, 4); // convergence cell (wall at (5,4))
        grid.ClearWall(5, 5); // goal (requires turning 6->5 at (4,4))

        bw::SmartAStarParams p{};
        p.startX = 2;
        p.startY = 5;
        p.startDir = -1; // allStartDirections
        p.goalX = 5;
        p.goalY = 5;
        p.goalDir = 5;
        p.turnAfterSteps = 1;
        p.maxTurns = 2;
        p.turnPenalty = 1.05f;
        p.backwardAllowed = false;
        p.allowDiagWithoutOrthogonals = true;
        p.allowInitialTurn = true;
        p.maxExpansions = 1024;
        p.gridWidth = grid.width;
        p.gridHeight = grid.height;

        bw::SmartAStarSolver solver;
        EXPECT(solver.Begin(p, grid.Callbacks()));
        EXPECT(solver.StepSlice(1024) == bw::SmartAStarStatus::Succeeded);
        verifyChainIntegrity(solver, grid, false, false);
        EXPECT(bw::UnpackRetailNodeX(solver.ResultNode()->key) == 5);
        EXPECT(bw::UnpackRetailNodeY(solver.ResultNode()->key) == 5);
        EXPECT(bw::UnpackRetailNodeDir(solver.ResultNode()->key) == 5);
    }

    // 6. Forward preference over gratuitous long-distance reversing & gear-switch anti-oscillation.
    //    Vehicle faces West (dir=2), goal is 25 cells East (behind it) in an open field.
    //    Even when caller passes low vanilla penalties (1.0f), solver enforces sane floors
    //    (turn >= 1.05, backward >= 1.35, gearSwitch >= 1.5), so it executes a clean forward U-turn
    //    and drives forward rather than reversing 25 cells or zig-zagging gears!
    {
        SyntheticGrid grid(50, 30);
        bw::SmartAStarParams p{};
        p.startX = 10;
        p.startY = 15;
        p.startDir = 2; // West (directly away from goal)
        p.goalX = 35;
        p.goalY = 15;
        p.goalDir = -1;
        p.turnAfterSteps = 0;
        p.maxTurns = 1;
        p.turnPenalty = 1.0f;           // should be clamped to >= 1.05f
        p.backwardAllowed = true;
        p.backwardPenalty = 1.0f;       // should be clamped to >= 1.35f
        p.backwardChangePenalty = 0.0f; // should be clamped to >= 1.5f
        p.allowDiagWithoutOrthogonals = false;
        p.allowInitialTurn = true;
        p.maxExpansions = 8192;
        p.gridWidth = grid.width;
        p.gridHeight = grid.height;

        bw::SmartAStarSolver solver;
        EXPECT(solver.Begin(p, grid.Callbacks()));
        EXPECT(solver.StepSlice(8192) == bw::SmartAStarStatus::Succeeded);
        verifyChainIntegrity(solver, grid, false, true);
        EXPECT(bw::UnpackRetailNodeX(solver.ResultNode()->key) == 35);
        EXPECT(bw::UnpackRetailNodeY(solver.ResultNode()->key) == 15);

        int32_t forwardSteps = 0;
        int32_t reverseSteps = 0;
        int32_t gearSwitches = 0;
        uint8_t prevGear = solver.ResultChain()[0].backward;
        for (size_t i = 1; i < solver.ResultChain().size(); ++i) {
            const uint8_t gear = solver.ResultChain()[i].backward;
            if (gear != 0u) {
                ++reverseSteps;
            } else {
                ++forwardSteps;
            }
            if (gear != prevGear) {
                ++gearSwitches;
                prevGear = gear;
            }
        }
        // Must strongly prefer forward driving over long-distance reversing, with zero gear thrashing!
        EXPECT(forwardSteps >= 20);
        EXPECT(reverseSteps <= 4);
        EXPECT(gearSwitches <= 2);
    }

    // 7. Strict turnAfterSteps / maxTurns / allowInitialTurn enforcement & specific goalDir.
    {
        SyntheticGrid grid(24, 24);
        bw::SmartAStarParams p{};
        p.startX = 4;
        p.startY = 4;
        p.startDir = 6; // East
        p.goalX = 14;
        p.goalY = 12;
        p.goalDir = 4; // Must arrive facing South
        p.turnAfterSteps = 2;
        p.maxTurns = 1;
        p.turnPenalty = 1.1f;
        p.backwardAllowed = false;
        p.allowDiagWithoutOrthogonals = false;
        p.allowInitialTurn = false; // MUST drive 2 straight steps East before first turn!
        p.maxExpansions = 4096;
        p.gridWidth = grid.width;
        p.gridHeight = grid.height;

        bw::SmartAStarSolver solver;
        EXPECT(solver.Begin(p, grid.Callbacks()));
        EXPECT(solver.StepSlice(4096) == bw::SmartAStarStatus::Succeeded);
        verifyChainIntegrity(solver, grid, false, true);
        const auto& chain = solver.ResultChain();
        EXPECT(bw::UnpackRetailNodeX(chain.back().key) == 14);
        EXPECT(bw::UnpackRetailNodeY(chain.back().key) == 12);
        EXPECT(bw::UnpackRetailNodeDir(chain.back().key) == 4);

        // Verify allowInitialTurn=false + turnAfterSteps=2 + maxTurns=1 on EVERY step!
        int32_t straightSinceTurn = 0;
        for (size_t i = 1; i < chain.size(); ++i) {
            const int32_t prevDir = bw::UnpackRetailNodeDir(chain[i - 1].key);
            const int32_t curDir = bw::UnpackRetailNodeDir(chain[i].key);
            const int32_t diff = bw::SmartAStarDirStepDiff(prevDir, curDir);
            EXPECT(diff <= 1);
            if (diff > 0) {
                EXPECT(straightSinceTurn >= 2);
                straightSinceTurn = 0;
            } else {
                ++straightSinceTurn;
            }
        }
        // First 2 moves from root MUST be straight East (dir=6).
        EXPECT(chain.size() >= 3u);
        EXPECT(bw::UnpackRetailNodeDir(chain[1].key) == 6);
        EXPECT(bw::UnpackRetailNodeDir(chain[2].key) == 6);
    }

    // 8. Multi-slice incremental stepping equivalence & zero 26th-node drop.
    {
        SyntheticGrid grid(20, 20);
        for (int32_t y = 2; y <= 16; ++y) {
            grid.SetWall(10, y);
        }

        bw::SmartAStarParams p{};
        p.startX = 2;
        p.startY = 10;
        p.startDir = 6;
        p.goalX = 17;
        p.goalY = 10;
        p.goalDir = -1;
        p.turnAfterSteps = 1;
        p.maxTurns = 1;
        p.backwardAllowed = true;
        p.allowDiagWithoutOrthogonals = false;
        p.allowInitialTurn = true;
        p.maxExpansions = 4096;
        p.gridWidth = grid.width;
        p.gridHeight = grid.height;

        bw::SmartAStarSolver oneShot;
        EXPECT(oneShot.Begin(p, grid.Callbacks()));
        EXPECT(oneShot.StepSlice(4096) == bw::SmartAStarStatus::Succeeded);

        bw::SmartAStarSolver sliced;
        EXPECT(sliced.Begin(p, grid.Callbacks()));
        int32_t slices = 0;
        while (sliced.IsActive() && slices < 500) {
            sliced.StepSlice(7); // prime slice size forces many slice boundaries
            ++slices;
        }
        EXPECT(slices > 5);
        EXPECT(sliced.Succeeded());
        EXPECT(sliced.Expansions() == oneShot.Expansions());
        EXPECT(sliced.ResultChain().size() == oneShot.ResultChain().size());
        EXPECT(std::fabs(sliced.ResultNode()->g - oneShot.ResultNode()->g) < 1e-5f);
        for (size_t i = 0; i < sliced.ResultChain().size(); ++i) {
            EXPECT(sliced.ResultChain()[i].key == oneShot.ResultChain()[i].key);
            EXPECT(sliced.ResultChain()[i].backward == oneShot.ResultChain()[i].backward);
        }
    }

    // 9. allowPartial best-H fallback (both unreachable walled goal and maxExpansions cap)
    //    + FootprintCost fast-fail + move-semantics parent pointer stability.
    {
        SyntheticGrid grid(16, 10);
        // Complete vertical wall at x=8 dividing map in two; goal is on the far side at (14, 5).
        for (int32_t y = 0; y < grid.height; ++y) {
            grid.SetWall(8, y);
        }

        bw::SmartAStarParams p{};
        p.startX = 2;
        p.startY = 5;
        p.goalX = 14;
        p.goalY = 5;
        p.turnAfterSteps = 0;
        p.maxTurns = 4;
        p.allowDiagWithoutOrthogonals = false;
        p.maxExpansions = 512;
        p.gridWidth = grid.width;
        p.gridHeight = grid.height;

        // allowPartial=false -> clean failure, ResultNode() == nullptr.
        p.allowPartial = false;
        bw::SmartAStarSolver noPartial;
        EXPECT(noPartial.Begin(p, grid.Callbacks()));
        EXPECT(noPartial.StepSlice(512) == bw::SmartAStarStatus::Failed);
        EXPECT(!noPartial.Succeeded());
        EXPECT(!noPartial.IsPartialResult());
        EXPECT(noPartial.ResultNode() == nullptr);
        EXPECT(noPartial.ResultChain().empty());

        // allowPartial=true -> succeeds with partial chain ending right at (7, 5) (minimum H = 7.0)!
        p.allowPartial = true;
        bw::SmartAStarSolver withPartial;
        EXPECT(withPartial.Begin(p, grid.Callbacks()));
        EXPECT(withPartial.StepSlice(512) == bw::SmartAStarStatus::Succeeded);
        EXPECT(withPartial.IsPartialResult());
        verifyChainIntegrity(withPartial, grid, true, true);
        EXPECT(bw::UnpackRetailNodeX(withPartial.ResultNode()->key) == 7);
        EXPECT(bw::UnpackRetailNodeY(withPartial.ResultNode()->key) == 5);
        EXPECT(std::fabs(withPartial.ResultNode()->h - 7.0f) < 1e-4f);

        // Move-constructing SmartAStarSolver keeps ResultNode() and parent links valid.
        bw::SmartAStarSolver movedSolver(std::move(withPartial));
        verifyChainIntegrity(movedSolver, grid, true, true);
        EXPECT(bw::UnpackRetailNodeX(movedSolver.ResultNode()->key) == 7);
        EXPECT(bw::UnpackRetailNodeY(movedSolver.ResultNode()->key) == 5);

        // maxExpansions cap hit on an open path with allowPartial=true returns best-H progress.
        SyntheticGrid openGrid(40, 10);
        p.startX = 1;
        p.startY = 5;
        p.goalX = 35;
        p.goalY = 5;
        p.maxExpansions = 10;
        p.allowPartial = true;
        p.gridWidth = openGrid.width;
        p.gridHeight = openGrid.height;

        bw::SmartAStarSolver capped;
        EXPECT(capped.Begin(p, openGrid.Callbacks()));
        EXPECT(capped.StepSlice(100) == bw::SmartAStarStatus::Succeeded);
        EXPECT(capped.IsPartialResult());
        EXPECT(capped.Expansions() == 10);
        verifyChainIntegrity(capped, openGrid, true, true);
        EXPECT(bw::UnpackRetailNodeX(capped.ResultNode()->key) > 5);
        EXPECT(capped.ResultNode()->h < 30.0f);

        // FootprintCost pre-validation rejects blocked goal immediately when allowPartial=false,
        // but still runs partial search when allowPartial=true.
        openGrid.SetWall(35, 5);
        p.allowPartial = false;
        p.maxExpansions = 256;
        bw::SmartAStarSolver fpReject;
        EXPECT(!fpReject.Begin(p, openGrid.Callbacks(true)));
        EXPECT(fpReject.Status() == bw::SmartAStarStatus::Failed);
        EXPECT(fpReject.Expansions() == 0);
        EXPECT(fpReject.ResultNode() == nullptr);

        p.allowPartial = true;
        bw::SmartAStarSolver fpPartial;
        EXPECT(fpPartial.Begin(p, openGrid.Callbacks(true)));
        EXPECT(fpPartial.StepSlice(256) == bw::SmartAStarStatus::Succeeded);
        EXPECT(fpPartial.IsPartialResult());
        verifyChainIntegrity(fpPartial, openGrid, true, true);
    }

    // 10. Directional diagonal corner-cutting guard (false vs true), open-field straightness,
    //     start==goal trivial chain, and invalid precondition guards.
    {
        // 10a. Directional diagonal pinch: wall at (3,2) and (2,3), start (2,2) facing SE (5),
        //      goal (3,3). With allowDiagWithoutOrthogonals=false must go around; with true steps directly.
        SyntheticGrid grid(8, 8);
        for (int32_t y = 1; y <= 6; ++y) {
            grid.SetWall(3, y);
        }
        grid.ClearWall(3, 3);
        grid.SetWall(2, 3);

        bw::SmartAStarParams p{};
        p.startX = 2;
        p.startY = 2;
        p.startDir = 5; // SE
        p.goalX = 3;
        p.goalY = 3;
        p.goalDir = -1;
        p.turnAfterSteps = 0;
        p.maxTurns = 2;
        p.backwardAllowed = true;
        p.allowInitialTurn = true;
        p.maxExpansions = 1024;
        p.gridWidth = grid.width;
        p.gridHeight = grid.height;

        p.allowDiagWithoutOrthogonals = false;
        bw::SmartAStarSolver dirGuarded;
        EXPECT(dirGuarded.Begin(p, grid.Callbacks()));
        EXPECT(dirGuarded.StepSlice(1024) == bw::SmartAStarStatus::Succeeded);
        verifyChainIntegrity(dirGuarded, grid, false, true);
        EXPECT(dirGuarded.ResultChain().size() > 2u);

        p.allowDiagWithoutOrthogonals = true;
        bw::SmartAStarSolver dirUnguarded;
        EXPECT(dirUnguarded.Begin(p, grid.Callbacks()));
        EXPECT(dirUnguarded.StepSlice(1024) == bw::SmartAStarStatus::Succeeded);
        verifyChainIntegrity(dirUnguarded, grid, false, false);
        EXPECT(dirUnguarded.ResultChain().size() == 2u);

        // 10b. Open-field optimality & straightness:
        //      Cardinal and diagonal open-field paths track the start->goal line with zero deviation,
        //      and off-axis open-field paths achieve exact octile-optimal cost without zig-zagging.
        SyntheticGrid open(25, 25);
        bw::SmartAStarParams straight{};
        straight.startX = 2;
        straight.startY = 5;
        straight.goalX = 22;
        straight.goalY = 5;
        straight.turnAfterSteps = 0;
        straight.maxTurns = 4;
        straight.allowDiagWithoutOrthogonals = false;
        straight.maxExpansions = 1024;
        straight.gridWidth = open.width;
        straight.gridHeight = open.height;

        bw::SmartAStarSolver horizSolver;
        EXPECT(horizSolver.Begin(straight, open.Callbacks()));
        EXPECT(horizSolver.StepSlice(1024) == bw::SmartAStarStatus::Succeeded);
        verifyChainIntegrity(horizSolver, open, true, true);
        EXPECT(std::fabs(horizSolver.ResultNode()->g - 20.0f) < 1e-4f);
        for (const auto& node : horizSolver.ResultChain()) {
            EXPECT(bw::UnpackRetailNodeY(node.key) == 5);
        }

        bw::SmartAStarParams diag = straight;
        diag.startX = 2;
        diag.startY = 2;
        diag.goalX = 18;
        diag.goalY = 18;
        bw::SmartAStarSolver diagSolver;
        EXPECT(diagSolver.Begin(diag, open.Callbacks()));
        EXPECT(diagSolver.StepSlice(1024) == bw::SmartAStarStatus::Succeeded);
        verifyChainIntegrity(diagSolver, open, true, true);
        EXPECT(std::fabs(diagSolver.ResultNode()->g - (16.0f * 1.41421356f)) < 1e-3f);
        for (const auto& node : diagSolver.ResultChain()) {
            EXPECT(bw::UnpackRetailNodeX(node.key) == bw::UnpackRetailNodeY(node.key));
        }

        bw::SmartAStarParams offAxis = straight;
        offAxis.startX = 2;
        offAxis.startY = 2;
        offAxis.goalX = 22;
        offAxis.goalY = 10;
        bw::SmartAStarSolver offAxisSolver;
        EXPECT(offAxisSolver.Begin(offAxis, open.Callbacks()));
        EXPECT(offAxisSolver.StepSlice(1024) == bw::SmartAStarStatus::Succeeded);
        verifyChainIntegrity(offAxisSolver, open, true, true);
        EXPECT(std::fabs(offAxisSolver.ResultNode()->g - (12.0f + 8.0f * 1.41421356f)) < 1e-3f);
        const double lineDx = static_cast<double>(offAxis.goalX - offAxis.startX);
        const double lineDy = static_cast<double>(offAxis.goalY - offAxis.startY);
        const double lineLen = std::hypot(lineDx, lineDy);
        for (size_t i = 0; i < offAxisSolver.ResultChain().size(); ++i) {
            const int32_t x = bw::UnpackRetailNodeX(offAxisSolver.ResultChain()[i].key);
            const int32_t y = bw::UnpackRetailNodeY(offAxisSolver.ResultChain()[i].key);
            const double perp = std::fabs((x - offAxis.startX) * lineDy - (y - offAxis.startY) * lineDx) / lineLen;
            EXPECT(perp < 1.5);
            if (i > 0) {
                const int32_t px = bw::UnpackRetailNodeX(offAxisSolver.ResultChain()[i - 1].key);
                const int32_t py = bw::UnpackRetailNodeY(offAxisSolver.ResultChain()[i - 1].key);
                EXPECT(x - px == 1);
                EXPECT(y - py == 0 || y - py == 1);
            }
        }

        // Directional open-field path with turn penalty avoids zig-zags (at most 2 heading changes).
        bw::SmartAStarParams dirSmooth = offAxis;
        dirSmooth.startDir = 6; // East
        dirSmooth.goalDir = -1;
        dirSmooth.turnAfterSteps = 0;
        dirSmooth.maxTurns = 1;
        dirSmooth.turnPenalty = 1.05f;
        bw::SmartAStarSolver dirSmoothSolver;
        EXPECT(dirSmoothSolver.Begin(dirSmooth, open.Callbacks()));
        EXPECT(dirSmoothSolver.StepSlice(2048) == bw::SmartAStarStatus::Succeeded);
        verifyChainIntegrity(dirSmoothSolver, open, false, true);
        int32_t dirTurns = 0;
        for (size_t i = 1; i < dirSmoothSolver.ResultChain().size(); ++i) {
            if (bw::UnpackRetailNodeDir(dirSmoothSolver.ResultChain()[i].key) !=
                bw::UnpackRetailNodeDir(dirSmoothSolver.ResultChain()[i - 1].key)) {
                ++dirTurns;
            }
        }
        EXPECT(dirTurns <= 2);

        // 10c. start == goal yields valid 1-node RetailNode32 chain; invalid args fail cleanly.
        bw::SmartAStarParams same = straight;
        same.goalX = same.startX;
        same.goalY = same.startY;
        bw::SmartAStarSolver sameSolver;
        EXPECT(sameSolver.Begin(same, open.Callbacks()));
        EXPECT(sameSolver.StepSlice(10) == bw::SmartAStarStatus::Succeeded);
        EXPECT(sameSolver.Expansions() == 1);
        EXPECT(sameSolver.ResultChain().size() == 1u);
        verifyChainIntegrity(sameSolver, open, true, true);

        bw::SmartAStarCallbacks nullCb{};
        bw::SmartAStarSolver badSolver;
        EXPECT(!badSolver.Begin(straight, nullCb));
        EXPECT(badSolver.Status() == bw::SmartAStarStatus::Failed);
        EXPECT(badSolver.ResultNode() == nullptr);

        bw::SmartAStarParams oob = straight;
        oob.startX = -1;
        EXPECT(!badSolver.Begin(oob, open.Callbacks()));
        EXPECT(badSolver.Status() == bw::SmartAStarStatus::Failed);

        bw::SmartAStarParams zeroBudget = straight;
        zeroBudget.maxExpansions = 0;
        EXPECT(!badSolver.Begin(zeroBudget, open.Callbacks()));
        EXPECT(badSolver.Status() == bw::SmartAStarStatus::Failed);
    }
}

void TestSmartAStarRouterIntegration() {
    auto writeU8 = [](uint8_t* base, size_t off, uint8_t v) {
        std::memcpy(base + off, &v, sizeof(v));
    };
    auto readU8 = [](const uint8_t* base, size_t off) -> uint8_t {
        uint8_t v = 0;
        std::memcpy(&v, base + off, sizeof(v));
        return v;
    };
    auto writeI32 = [](uint8_t* base, size_t off, int32_t v) {
        std::memcpy(base + off, &v, sizeof(v));
    };
    auto readI32 = [](const uint8_t* base, size_t off) -> int32_t {
        int32_t v = 0;
        std::memcpy(&v, base + off, sizeof(v));
        return v;
    };
    auto readU32 = [](const uint8_t* base, size_t off) -> uint32_t {
        uint32_t v = 0;
        std::memcpy(&v, base + off, sizeof(v));
        return v;
    };
    auto writeF32 = [](uint8_t* base, size_t off, float v) {
        std::memcpy(base + off, &v, sizeof(v));
    };
    auto writePtr = [](uint8_t* base, size_t off, void* v) {
        std::memcpy(base + off, &v, sizeof(v));
    };
    auto readPtr = [](const uint8_t* base, size_t off) -> void* {
        void* v = nullptr;
        std::memcpy(&v, base + off, sizeof(v));
        return v;
    };

    // 1. Negative byte-decoder checks for ResolveBeginSearchBindings.
    {
        std::vector<uint8_t> zeros(0x4000u, 0x00u);
        EXPECT(!bw::ResolveBeginSearchBindings(
            nullptr, 0x4000u, 0x00676000u, 0x006760F0u, 0x006761E0u, 0x00678FC0u, 0x00678D20u).has_value());
        EXPECT(!bw::ResolveBeginSearchBindings(
            zeros.data(), 0u, 0x00676000u, 0x006760F0u, 0x006761E0u, 0x00678FC0u, 0x00678D20u).has_value());
        EXPECT(!bw::ResolveBeginSearchBindings(
            zeros.data(), zeros.size(), 0x00676000u, 0x00675000u, 0x006761E0u, 0x00678FC0u, 0x00678D20u).has_value());
        EXPECT(!bw::ResolveBeginSearchBindings(
            zeros.data(), zeros.size(), 0x00676000u, 0x006760F0u, 0x006761E0u, 0x00678FC0u, 0x00678D20u).has_value());
    }

    // 2. Full synthetic CRouter + Job + UnitPath + Unit vtable + 2D grid environment.
    struct FakeUnit {
        const uintptr_t* vtable = nullptr;
        int32_t clearCount = 0;
        int32_t restoreCount = 0;
        bool footprintCleared = false;
    };

    struct FakeUnitPath {
        FakeUnit* owner = nullptr;
    };

    struct RouterInstance {
        alignas(16) uint8_t router[0x200]{};
        alignas(16) uint8_t job[0xD4]{};
        FakeUnit unit{};
        FakeUnitPath unitPath{};
    };

    struct RouterTestWorld {
        int32_t width = 20;
        int32_t height = 20;
        std::vector<uint8_t> blocked;
        int32_t adjustGoalCalls = 0;
        bool adjustGoalSawClearedFootprint = false;
        int32_t adjustGoalShiftDx = 0;
        int32_t adjustGoalShiftDy = 0;
        int32_t footprintCostCalls = 0;
        int32_t moveCostCalls = 0;
        bool allFootprintCallsSawClearedUnit = true;
        bool allMoveCallsSawClearedUnit = true;
        int32_t origBeginSearchCalls = 0;
        int32_t origSearchSliceCalls = 0;
        int32_t lastOrigMaxExp = 0;
        uint8_t lastOrigAdjust = 0;
        uint8_t lastOrigPartial = 0;
        int32_t fixedSliceIsEmptyCalls = 0;
        std::map<void*, RouterInstance*> routerMap;

        RouterTestWorld(int32_t w, int32_t h)
            : width(w), height(h), blocked(static_cast<size_t>(w * h), 0u) {}

        void SetWall(int32_t x, int32_t y) {
            if (x >= 0 && y >= 0 && x < width && y < height) {
                blocked[static_cast<size_t>(y * width + x)] = 1u;
            }
        }
        bool IsBlocked(int32_t x, int32_t y) const noexcept {
            if (x < 0 || y < 0 || x >= width || y >= height) return true;
            return blocked[static_cast<size_t>(y * width + x)] != 0u;
        }
    };

    static RouterTestWorld* s_world = nullptr;

    struct UnitVtableAdapters {
        static void __fastcall ClearFootprint(void* self, void* /*edx*/) {
            auto* u = static_cast<FakeUnit*>(self);
            ++u->clearCount;
            u->footprintCleared = true;
        }
        static void __fastcall RestoreFootprint(void* self, void* /*edx*/) {
            auto* u = static_cast<FakeUnit*>(self);
            ++u->restoreCount;
            u->footprintCleared = false;
        }
    };

    static uintptr_t s_smartUnitVtable[32]{};
    s_smartUnitVtable[bw::kUnitVtableClearFootprintOffset / sizeof(uintptr_t)] =
        reinterpret_cast<uintptr_t>(&UnitVtableAdapters::ClearFootprint);
    s_smartUnitVtable[bw::kUnitVtableRestoreFootprintOffset / sizeof(uintptr_t)] =
        reinterpret_cast<uintptr_t>(&UnitVtableAdapters::RestoreFootprint);

    struct SmartAdapters {
        static RouterInstance* Lookup(void* router) {
            if (!s_world) return nullptr;
            const auto it = s_world->routerMap.find(router);
            return (it != s_world->routerMap.end()) ? it->second : nullptr;
        }
        static void* __fastcall GetOwner(void* unitPathPtr, void* /*edx*/) {
            return static_cast<FakeUnitPath*>(unitPathPtr)->owner;
        }
        static void __fastcall AdjustGoal(void* router, void* /*edx*/, void* /*job*/, int32_t* gx, int32_t* gy) {
            ++s_world->adjustGoalCalls;
            if (auto* inst = Lookup(router)) {
                if (inst->unit.footprintCleared) {
                    s_world->adjustGoalSawClearedFootprint = true;
                }
            }
            if (gx) *gx += s_world->adjustGoalShiftDx;
            if (gy) *gy += s_world->adjustGoalShiftDy;
        }
        static float __fastcall RouterFootprintCost(void* router, void* /*edx*/, int32_t x, int32_t y, int32_t /*dir*/) {
            ++s_world->footprintCostCalls;
            if (auto* inst = Lookup(router)) {
                if (inst->unitPath.owner && !inst->unit.footprintCleared) {
                    s_world->allFootprintCallsSawClearedUnit = false;
                }
            }
            return s_world->IsBlocked(x, y) ? 0.0f : 1.0f;
        }
        static float __fastcall MoveCost(
            void* router,
            void* /*edx*/,
            int32_t fx,
            int32_t fy,
            int32_t tx,
            int32_t ty,
            int32_t /*facingDir*/
        ) {
            ++s_world->moveCostCalls;
            if (auto* inst = Lookup(router)) {
                if (inst->unitPath.owner && !inst->unit.footprintCleared) {
                    s_world->allMoveCallsSawClearedUnit = false;
                }
            }
            if (s_world->IsBlocked(tx, ty)) {
                return 0.0f;
            }
            return (fx != tx && fy != ty) ? 1.41421356f : 1.0f;
        }
        static void __fastcall OrigBeginSearch(
            void* /*router*/,
            void* /*edx*/,
            int32_t maxExp,
            uint8_t adjust,
            uint8_t partial
        ) {
            ++s_world->origBeginSearchCalls;
            s_world->lastOrigMaxExp = maxExp;
            s_world->lastOrigAdjust = adjust;
            s_world->lastOrigPartial = partial;
        }
        static void __fastcall OrigSearchSlice(void* /*router*/, void* /*edx*/) {
            ++s_world->origSearchSliceCalls;
        }
        static bool __fastcall DummyIsEmpty(void* /*setPtr*/, void* /*edx*/) {
            ++s_world->fixedSliceIsEmptyCalls;
            return true;
        }
        static void* __fastcall DummyTop(void* /*setPtr*/, void* /*edx*/) { return nullptr; }
        static void __fastcall DummyPop(void* /*setPtr*/, void* /*edx*/) {}
        static void __fastcall DummyPush(void* /*setPtr*/, void* /*edx*/, void* /*node*/) {}
        static void __fastcall DummyExpand(void* /*router*/, void* /*edx*/, void* /*node*/, int32_t, int32_t) {}
    };

    bw::SmartAStarHelpers smartHelpers{};
    smartHelpers.getOwnerUnit = reinterpret_cast<bw::UnitPathGetOwnerFn>(&SmartAdapters::GetOwner);
    smartHelpers.adjustGoal = reinterpret_cast<bw::CRouterAdjustGoalFn>(&SmartAdapters::AdjustGoal);
    smartHelpers.routerFootprintCost = reinterpret_cast<bw::CRouterFootprintCostFn>(&SmartAdapters::RouterFootprintCost);
    smartHelpers.moveCost = reinterpret_cast<bw::CRouterMoveCostFn>(&SmartAdapters::MoveCost);
    EXPECT(smartHelpers.IsValid());

    bw::SearchSliceHelpers sliceHelpers{};
    sliceHelpers.getOwnerUnit = reinterpret_cast<bw::UnitPathGetOwnerFn>(&SmartAdapters::GetOwner);
    sliceHelpers.nodeSetIsEmpty = reinterpret_cast<bw::NodeSetIsEmptyFn>(&SmartAdapters::DummyIsEmpty);
    sliceHelpers.nodeSetTop = reinterpret_cast<bw::NodeSetTopFn>(&SmartAdapters::DummyTop);
    sliceHelpers.nodeSetPop = reinterpret_cast<bw::NodeSetPopFn>(&SmartAdapters::DummyPop);
    sliceHelpers.nodeSetPush = reinterpret_cast<bw::NodeSetPushFn>(&SmartAdapters::DummyPush);
    sliceHelpers.expandSimple = reinterpret_cast<bw::CRouterExpandFn>(&SmartAdapters::DummyExpand);
    sliceHelpers.expandDirectional = reinterpret_cast<bw::CRouterExpandFn>(&SmartAdapters::DummyExpand);
    EXPECT(sliceHelpers.IsValid());

    const auto origBeginFn = reinterpret_cast<bw::CRouterBeginSearchFn>(&SmartAdapters::OrigBeginSearch);
    const auto origSliceFn = reinterpret_cast<bw::CRouterVoidFn>(&SmartAdapters::OrigSearchSlice);

    auto setupRouter = [&](RouterInstance& inst,
                           RouterTestWorld& world,
                           int32_t sx, int32_t sy, int32_t sdir,
                           int32_t gx, int32_t gy, int32_t gdir,
                           int32_t turnAfter, int32_t maxTurns, bool allowBackward) {
        inst = RouterInstance{};
        inst.unit.vtable = s_smartUnitVtable;
        inst.unitPath.owner = &inst.unit;
        writePtr(inst.job, bw::kJobUnitPathOffset, &inst.unitPath);
        writeI32(inst.job, bw::kJobStartDirOffset, (sdir >= 0) ? sdir : 0);
        writeI32(inst.job, bw::kJobTurnAfterStepsOffset, turnAfter);
        writeI32(inst.job, bw::kJobMaxTurnsOffset, maxTurns);
        writeF32(inst.job, bw::kJobTurnPenaltyOffset, 1.05f);
        writeU8(inst.job, bw::kJobBackwardAllowedOffset, allowBackward ? 1u : 0u);
        writeF32(inst.job, bw::kJobBackwardPenaltyOffset, 1.35f);
        writeF32(inst.job, bw::kJobBackwardChangePenaltyOffset, 1.5f);
        writeU8(inst.job, bw::kJobAllowDiagWithoutOrthogonalsOffset, 0u);

        writePtr(inst.router, bw::kRouterActiveJobOffset, inst.job);
        writeU8(inst.router, bw::kRouterActiveFlagOffset, 1u);
        writeI32(inst.router, bw::kRouterStartXOffset, sx);
        writeI32(inst.router, bw::kRouterStartYOffset, sy);
        writeI32(inst.router, bw::kRouterEndXOffset, gx);
        writeI32(inst.router, bw::kRouterEndYOffset, gy);
        writeI32(inst.router, bw::kRouterStartDirOffset, sdir);
        writeI32(inst.router, bw::kRouterEndDirOffset, gdir);
        writeU8(inst.router, bw::kRouterInitialBackwardOffset, 0u);
        writeU8(inst.router, bw::kRouterAllowInitialTurnOffset, 1u);
        writeI32(inst.router, bw::kRouterGridWidthOffset, world.width);
        writeI32(inst.router, bw::kRouterGridHeightOffset, world.height);
        world.routerMap[inst.router] = &inst;
    };

    auto verifyRetailChain = [&](const bw::RetailNode32* tail,
                                 int32_t expectStartX, int32_t expectStartY,
                                 int32_t expectEndX, int32_t expectEndY) {
        EXPECT(tail != nullptr);
        if (!tail) return;

        std::vector<const bw::RetailNode32*> chain;
        const bw::RetailNode32* cur = tail;
        while (cur != nullptr && chain.size() < 4096u) {
            for (int c = 0; c < 8; ++c) {
                EXPECT(cur->children[c] == nullptr);
            }
            chain.push_back(cur);
            cur = cur->parent;
        }
        EXPECT(cur == nullptr);
        EXPECT(chain.size() >= 2u);
        std::reverse(chain.begin(), chain.end());

        EXPECT(bw::UnpackRetailNodeX(chain.front()->key) == expectStartX);
        EXPECT(bw::UnpackRetailNodeY(chain.front()->key) == expectStartY);
        EXPECT(bw::UnpackRetailNodeX(chain.back()->key) == expectEndX);
        EXPECT(bw::UnpackRetailNodeY(chain.back()->key) == expectEndY);
        EXPECT(std::fabs(chain.front()->g) < 1e-6f);
        EXPECT(std::fabs(chain.front()->edgeCost) < 1e-6f);

        // Strict invariant: g[i] == g[i-1] + edgeCost[i] for every step in the DLL-owned chain.
        for (size_t i = 1; i < chain.size(); ++i) {
            EXPECT(chain[i]->edgeCost > 0.0f);
            EXPECT(std::isfinite(chain[i]->g));
            EXPECT(std::fabs((chain[i - 1]->g + chain[i]->edgeCost) - chain[i]->g) < 1e-3f);
        }
    };

    bw::PathfindingConfig pfSmart{};
    pfSmart.enabled = true;
    pfSmart.smartAStar = true;
    pfSmart.fixNodeDropBug = true;

    // 2a. Multi-slice FSM directional fine search with AdjustGoal=1 + chain lifetime until next BeginSearch.
    {
        RouterTestWorld world(20, 20);
        for (int32_t y = 2; y <= 14; ++y) {
            world.SetWall(9, y);
        }
        world.SetWall(16, 8); // Original goal is on a wall; AdjustGoal shifts it to (15, 8).
        world.adjustGoalShiftDx = -1;
        world.adjustGoalShiftDy = 0;
        s_world = &world;

        RouterInstance inst{};
        setupRouter(inst, world, 2, 8, 6, 16, 8, -1, 1, 1, true);

        bw::SmartAStarSessionStore store;
        // Slice size = 12 forces multi-slice FSM stepping across BeginSearch + SearchSlice.
        bw::ExecuteSmartAStarBeginSearch(
            inst.router, 2048, 1u, 0u, pfSmart, true, origBeginFn, smartHelpers, store, 12);

        EXPECT(world.origBeginSearchCalls == 0);
        EXPECT(world.adjustGoalCalls == 1);
        EXPECT(!world.adjustGoalSawClearedFootprint); // AdjustGoal manages its own clear/restore!
        EXPECT(world.footprintCostCalls == 2);        // Goal + start footprint validated.
        EXPECT(world.allFootprintCallsSawClearedUnit);
        EXPECT(world.allMoveCallsSawClearedUnit);
        EXPECT(readI32(inst.router, bw::kRouterEndXOffset) == 15);
        EXPECT(readI32(inst.router, bw::kRouterEndYOffset) == 8);
        EXPECT(readI32(inst.router, bw::kRouterIterLimitOffset) == 2048);
        EXPECT(readU8(inst.router, bw::kRouterPartialAllowedOffset) == 0u);
        EXPECT(readU32(inst.router, bw::kRouterGoalNodeIdOffset) == bw::PackRetailNodeKey(15, 8, -1));
        EXPECT(readU8(inst.router, bw::kRouterSearchActiveOffset) == 1u);
        EXPECT(readU8(inst.router, bw::kRouterSearchSucceededOffset) == 0u);
        EXPECT(readPtr(inst.router, bw::kRouterCurrentNodeOffset) == nullptr);
        EXPECT(inst.unit.clearCount == 1 && inst.unit.restoreCount == 1 && !inst.unit.footprintCleared);

        int32_t extraSlices = 0;
        while (readU8(inst.router, bw::kRouterSearchActiveOffset) != 0u && extraSlices < 300) {
            bw::ExecuteSmartAStarSearchSlice(
                inst.router, pfSmart, true, origSliceFn, sliceHelpers, smartHelpers, store, 12);
            ++extraSlices;
        }
        EXPECT(extraSlices >= 2);
        EXPECT(world.origSearchSliceCalls == 0);
        EXPECT(readU8(inst.router, bw::kRouterSearchActiveOffset) == 0u);
        EXPECT(readU8(inst.router, bw::kRouterSearchSucceededOffset) == 1u);
        EXPECT(readI32(inst.router, bw::kRouterIterCountOffset) > 12);
        EXPECT(inst.unit.clearCount == 1 + extraSlices);
        EXPECT(inst.unit.restoreCount == 1 + extraSlices);
        EXPECT(!inst.unit.footprintCleared);
        EXPECT(world.allMoveCallsSawClearedUnit);
        EXPECT(store.Size() == 1u);

        const auto* firstChainTail =
            static_cast<const bw::RetailNode32*>(readPtr(inst.router, bw::kRouterCurrentNodeOffset));
        verifyRetailChain(firstChainTail, 2, 8, 15, 8);

        // New BeginSearch on same router replaces the old session cleanly (store size stays 1).
        writeI32(inst.router, bw::kRouterStartXOffset, 15);
        writeI32(inst.router, bw::kRouterStartYOffset, 8);
        writeI32(inst.router, bw::kRouterEndXOffset, 18);
        writeI32(inst.router, bw::kRouterEndYOffset, 8);
        bw::ExecuteSmartAStarBeginSearch(
            inst.router, 512, 0u, 0u, pfSmart, true, origBeginFn, smartHelpers, store, 128);
        EXPECT(store.Size() == 1u);
        EXPECT(readU8(inst.router, bw::kRouterSearchActiveOffset) == 0u);
        EXPECT(readU8(inst.router, bw::kRouterSearchSucceededOffset) == 1u);
        const auto* secondChainTail =
            static_cast<const bw::RetailNode32*>(readPtr(inst.router, bw::kRouterCurrentNodeOffset));
        verifyRetailChain(secondChainTail, 15, 8, 18, 8);
    }

    // 2b. Synchronous coarse-edge evaluation loop (EvaluateCachedEdge 0x6757C0):
    //     startDir=-1, goalDir=-1 (allStartDirections), adjustGoal=0, allowPartial=0,
    //     while (searchActive) SearchSlice(), reading resultNode->g (+0x28).
    {
        RouterTestWorld world(20, 20);
        for (int32_t y = 3; y <= 12; ++y) {
            world.SetWall(10, y);
        }
        s_world = &world;

        RouterInstance inst{};
        setupRouter(inst, world, 4, 8, -1, 15, 8, -1, 0, 2, true);

        bw::SmartAStarSessionStore store;
        bw::ExecuteSmartAStarBeginSearch(
            inst.router, 1024, 0u, 0u, pfSmart, true, origBeginFn, smartHelpers, store, 16);
        int32_t loopSlices = 0;
        while (readU8(inst.router, bw::kRouterSearchActiveOffset) != 0u && loopSlices < 100) {
            bw::ExecuteSmartAStarSearchSlice(
                inst.router, pfSmart, true, origSliceFn, sliceHelpers, smartHelpers, store, 16);
            ++loopSlices;
        }
        EXPECT(world.adjustGoalCalls == 0);
        EXPECT(readU8(inst.router, bw::kRouterSearchActiveOffset) == 0u);
        EXPECT(readU8(inst.router, bw::kRouterSearchSucceededOffset) == 1u);
        const auto* tail =
            static_cast<const bw::RetailNode32*>(readPtr(inst.router, bw::kRouterCurrentNodeOffset));
        EXPECT(tail != nullptr); // Strict invariant: succeeded => (R+0x6C != nullptr)
        if (tail) {
            EXPECT(std::isfinite(tail->g) && tail->g > 10.0f);
            verifyRetailChain(tail, 4, 8, 15, 8);
        }
        // Budget verification accounting for up to 8 start-direction roots in allStartDirections.
        EXPECT(readI32(inst.router, bw::kRouterIterCountOffset) <= 1024);

        // Unreachable coarse edge (full barrier): must fail cleanly with R+0x6C == nullptr & session erased.
        for (int32_t y = 0; y < world.height; ++y) {
            world.SetWall(10, y);
        }
        bw::ExecuteSmartAStarBeginSearch(
            inst.router, 1024, 0u, 0u, pfSmart, true, origBeginFn, smartHelpers, store, 64);
        while (readU8(inst.router, bw::kRouterSearchActiveOffset) != 0u) {
            bw::ExecuteSmartAStarSearchSlice(
                inst.router, pfSmart, true, origSliceFn, sliceHelpers, smartHelpers, store, 64);
        }
        EXPECT(readU8(inst.router, bw::kRouterSearchSucceededOffset) == 0u);
        EXPECT(readPtr(inst.router, bw::kRouterCurrentNodeOffset) == nullptr);
        EXPECT(store.Size() == 0u);
    }

    // 2c. Partial fallback (allowPartial=1 vs 0) & immediate failure paths (start==goal, blocked fp, null job).
    {
        RouterTestWorld world(16, 12);
        for (int32_t y = 0; y < world.height; ++y) {
            world.SetWall(8, y);
        }
        s_world = &world;

        RouterInstance inst{};
        setupRouter(inst, world, 2, 6, 6, 13, 6, -1, 0, 4, false); // simple mode

        bw::SmartAStarSessionStore store;
        // allowPartial=1 on walled-off goal -> succeeds with best-H node at (7, 6) and non-null R+0x6C.
        bw::ExecuteSmartAStarBeginSearch(
            inst.router, 512, 0u, 1u, pfSmart, true, origBeginFn, smartHelpers, store, 128);
        EXPECT(readU8(inst.router, bw::kRouterSearchActiveOffset) == 0u);
        EXPECT(readU8(inst.router, bw::kRouterSearchSucceededOffset) == 1u);
        const auto* partialTail =
            static_cast<const bw::RetailNode32*>(readPtr(inst.router, bw::kRouterCurrentNodeOffset));
        verifyRetailChain(partialTail, 2, 6, 7, 6);
        EXPECT(store.Size() == 1u);

        // start == goal -> immediate failure (R+0x144=0, R+0x145=0, R+0x6C=nullptr), zero footprint/move calls.
        const int32_t fpBefore = world.footprintCostCalls;
        const int32_t mvBefore = world.moveCostCalls;
        writeI32(inst.router, bw::kRouterEndXOffset, 2);
        writeI32(inst.router, bw::kRouterEndYOffset, 6);
        bw::ExecuteSmartAStarBeginSearch(
            inst.router, 512, 0u, 1u, pfSmart, true, origBeginFn, smartHelpers, store, 128);
        EXPECT(readU8(inst.router, bw::kRouterSearchActiveOffset) == 0u);
        EXPECT(readU8(inst.router, bw::kRouterSearchSucceededOffset) == 0u);
        EXPECT(readPtr(inst.router, bw::kRouterCurrentNodeOffset) == nullptr);
        EXPECT(world.footprintCostCalls == fpBefore);
        EXPECT(world.moveCostCalls == mvBefore);
        EXPECT(store.Size() == 0u);

        // Blocked goal footprint -> immediate failure, zero MoveCost calls, balanced footprint clear/restore.
        writeI32(inst.router, bw::kRouterEndXOffset, 8);
        writeI32(inst.router, bw::kRouterEndYOffset, 6);
        const int32_t clearsBefore = inst.unit.clearCount;
        bw::ExecuteSmartAStarBeginSearch(
            inst.router, 512, 0u, 1u, pfSmart, true, origBeginFn, smartHelpers, store, 128);
        EXPECT(readU8(inst.router, bw::kRouterSearchActiveOffset) == 0u);
        EXPECT(readU8(inst.router, bw::kRouterSearchSucceededOffset) == 0u);
        EXPECT(readPtr(inst.router, bw::kRouterCurrentNodeOffset) == nullptr);
        EXPECT(world.moveCostCalls == mvBefore);
        EXPECT(inst.unit.clearCount == clearsBefore + 1 && inst.unit.restoreCount == clearsBefore + 1);
        EXPECT(!inst.unit.footprintCleared);

        // Blocked start footprint -> immediate failure, zero MoveCost calls, balanced footprint clear/restore.
        writeI32(inst.router, bw::kRouterStartXOffset, 8);
        writeI32(inst.router, bw::kRouterStartYOffset, 6);
        writeI32(inst.router, bw::kRouterEndXOffset, 12);
        writeI32(inst.router, bw::kRouterEndYOffset, 6);
        bw::ExecuteSmartAStarBeginSearch(
            inst.router, 512, 0u, 0u, pfSmart, true, origBeginFn, smartHelpers, store, 128);
        EXPECT(readU8(inst.router, bw::kRouterSearchActiveOffset) == 0u);
        EXPECT(readU8(inst.router, bw::kRouterSearchSucceededOffset) == 0u);
        EXPECT(readPtr(inst.router, bw::kRouterCurrentNodeOffset) == nullptr);
        EXPECT(world.moveCostCalls == mvBefore);
        EXPECT(inst.unit.clearCount == inst.unit.restoreCount && !inst.unit.footprintCleared);

        // Null Job* falls back cleanly to vanilla origBeginSearch.
        writePtr(inst.router, bw::kRouterActiveJobOffset, nullptr);
        bw::ExecuteSmartAStarBeginSearch(
            inst.router, 256, 1u, 1u, pfSmart, true, origBeginFn, smartHelpers, store, 128);
        EXPECT(world.origBeginSearchCalls == 1);
        EXPECT(world.lastOrigMaxExp == 256 && world.lastOrigAdjust == 1u && world.lastOrigPartial == 1u);
    }

    // 2d. Strict MP / unknown-network / disabled / SmartAStar=0 fallback + stale session clearing
    //     + multi-router session isolation & full teardown.
    {
        RouterTestWorld world(16, 16);
        s_world = &world;

        RouterInstance routerA{};
        RouterInstance routerB{};
        setupRouter(routerA, world, 1, 1, 6, 12, 12, -1, 0, 4, false);
        setupRouter(routerB, world, 2, 2, 6, 10, 10, -1, 0, 4, false);

        bw::SmartAStarSessionStore store;
        // Start routerA in-progress (slice size 4) and routerB completed.
        bw::ExecuteSmartAStarBeginSearch(
            routerA.router, 512, 0u, 0u, pfSmart, true, origBeginFn, smartHelpers, store, 4);
        bw::ExecuteSmartAStarBeginSearch(
            routerB.router, 512, 0u, 0u, pfSmart, true, origBeginFn, smartHelpers, store, 128);
        EXPECT(store.Size() == 2u);
        EXPECT(readU8(routerA.router, bw::kRouterSearchActiveOffset) == 1u);
        EXPECT(readU8(routerB.router, bw::kRouterSearchSucceededOffset) == 1u);

        // Mid-session MP / unknown network switch on routerA: MUST clear stale session and call vanilla!
        const int32_t mvSnap = world.moveCostCalls;
        bw::ExecuteSmartAStarSearchSlice(
            routerA.router, pfSmart, false, origSliceFn, sliceHelpers, smartHelpers, store, 128);
        EXPECT(world.origSearchSliceCalls == 1);
        EXPECT(world.moveCostCalls == mvSnap);
        EXPECT(store.Find(routerA.router) == nullptr);
        EXPECT(store.Find(routerB.router) != nullptr); // routerB unaffected!
        EXPECT(store.Size() == 1u);

        // BeginSearch with isSafeSinglePlayer == false on routerB clears routerB's stale session & calls vanilla!
        bw::ExecuteSmartAStarBeginSearch(
            routerB.router, 1024, 1u, 0u, pfSmart, false, origBeginFn, smartHelpers, store, 128);
        EXPECT(world.origBeginSearchCalls == 1);
        EXPECT(world.moveCostCalls == mvSnap);
        EXPECT(store.Size() == 0u);

        // SmartAStar=0 && FixNodeDropBug=1: BeginSearch -> vanilla, SearchSlice -> S3-02 ExecuteFixedSearchSlice!
        bw::PathfindingConfig pfSliceOnly = pfSmart;
        pfSliceOnly.smartAStar = false;
        pfSliceOnly.fixNodeDropBug = true;

        bw::ExecuteSmartAStarBeginSearch(
            routerA.router, 512, 0u, 0u, pfSliceOnly, true, origBeginFn, smartHelpers, store, 128);
        EXPECT(world.origBeginSearchCalls == 2);

        const int32_t fixedCallsBefore = world.fixedSliceIsEmptyCalls;
        bw::ExecuteSmartAStarSearchSlice(
            routerA.router, pfSliceOnly, true, origSliceFn, sliceHelpers, smartHelpers, store, 128);
        EXPECT(world.origSearchSliceCalls == 1); // Did NOT call vanilla!
        EXPECT(world.fixedSliceIsEmptyCalls > fixedCallsBefore); // Ran S3-02 ExecuteFixedSearchSlice!

        // SmartAStar=0 && FixNodeDropBug=0: both bypass cleanly to vanilla.
        bw::PathfindingConfig pfVanilla = pfSmart;
        pfVanilla.smartAStar = false;
        pfVanilla.fixNodeDropBug = false;
        bw::ExecuteSmartAStarSearchSlice(
            routerA.router, pfVanilla, true, origSliceFn, sliceHelpers, smartHelpers, store, 128);
        EXPECT(world.origSearchSliceCalls == 2);

        // Enabled=0: clears stale session and bypasses cleanly to vanilla.
        bw::ExecuteSmartAStarBeginSearch(
            routerA.router, 512, 0u, 0u, pfSmart, true, origBeginFn, smartHelpers, store, 128);
        EXPECT(store.Size() == 1u);
        bw::PathfindingConfig pfDisabled = pfSmart;
        pfDisabled.enabled = false;
        bw::ExecuteSmartAStarBeginSearch(
            routerA.router, 512, 0u, 0u, pfDisabled, true, origBeginFn, smartHelpers, store, 128);
        EXPECT(world.origBeginSearchCalls == 3);
        EXPECT(store.Size() == 0u);

        // Teardown Clear() matches UninstallPathfindingRouterPatch cleanup.
        bw::ExecuteSmartAStarBeginSearch(
            routerA.router, 512, 0u, 0u, pfSmart, true, origBeginFn, smartHelpers, store, 128);
        bw::ExecuteSmartAStarBeginSearch(
            routerB.router, 512, 0u, 0u, pfSmart, true, origBeginFn, smartHelpers, store, 128);
        EXPECT(store.Size() == 2u);
        store.Clear();
        EXPECT(store.Size() == 0u);
    }

    s_world = nullptr;
}

void TestMoveScriptCoopCore() {
    // 1. Policy configuration & clamping from PathfindingConfig.
    {
        bw::PathfindingConfig lowCfg{};
        lowCfg.vehicleWaitTimeoutMs = 100;
        lowCfg.deadlockStagger = false;
        lowCfg.antiOscillation = false;
        const bw::VehicleCoopPolicy lowPolicy = bw::VehicleCoopPolicy::FromConfig(lowCfg);
        EXPECT(lowPolicy.vehicleWaitTimeoutMs == bw::kVehicleWaitTimeoutMinMs);
        EXPECT(!lowPolicy.deadlockStagger);
        EXPECT(!lowPolicy.antiOscillation);

        bw::PathfindingConfig highCfg{};
        highCfg.vehicleWaitTimeoutMs = 25000;
        highCfg.deadlockStagger = true;
        highCfg.antiOscillation = true;
        const bw::VehicleCoopPolicy highPolicy = bw::VehicleCoopPolicy::FromConfig(highCfg);
        EXPECT(highPolicy.vehicleWaitTimeoutMs == bw::kVehicleWaitTimeoutMaxMs);
        EXPECT(highPolicy.deadlockStagger);
        EXPECT(highPolicy.antiOscillation);

        bw::VehicleCoopTracker tracker(lowCfg);
        EXPECT(tracker.Policy().vehicleWaitTimeoutMs == bw::kVehicleWaitTimeoutMinMs);
        tracker.Configure(highCfg);
        EXPECT(tracker.Policy().vehicleWaitTimeoutMs == bw::kVehicleWaitTimeoutMaxMs);
        EXPECT(tracker.Policy().deadlockStagger);
        EXPECT(tracker.Policy().antiOscillation);
    }

    // 2. Vehicle asymmetric priority tie-breaking (tick-order and eval-order independent):
    //    Two opposing vehicles (id=10, id=20, dist=4.0):
    //    - id=10 (lower priority): effectiveTimeout=1400ms, pollInterval=250ms
    //    - id=20 (higher priority): effectiveTimeout=2800ms, pollInterval=500ms
    {
        auto runHeadOnScenario = [](bool reverseOrder) {
            bw::VehicleCoopTracker tracker;
            constexpr uintptr_t kScriptA = 0x10010000u;
            constexpr uintptr_t kScriptB = 0x10020000u;
            constexpr uint32_t kUnitA = 10u;
            constexpr uint32_t kUnitB = 20u;

            if (!reverseOrder) {
                EXPECT(!tracker.OnTick(kScriptA, kUnitA, 10.0f, 10.0f, false, 20, true, false, false, false));
                EXPECT(!tracker.OnTick(kScriptB, kUnitB, 14.0f, 10.0f, false, 20, true, false, false, false));
            } else {
                EXPECT(!tracker.OnTick(kScriptB, kUnitB, 14.0f, 10.0f, false, 20, true, false, false, false));
                EXPECT(!tracker.OnTick(kScriptA, kUnitA, 10.0f, 10.0f, false, 20, true, false, false, false));
            }

            int32_t timerA = 1;
            int32_t timerB = 1;
            std::vector<int32_t> probesA;
            std::vector<int32_t> probesB;
            int32_t timeoutAtA = -1;
            int32_t timeoutAtB = -1;

            for (int step = 0; step < 200 && (timeoutAtA < 0 || timeoutAtB < 0); ++step) {
                auto stepA = [&]() {
                    if (timeoutAtA >= 0) {
                        return;
                    }
                    EXPECT(!tracker.OnTick(kScriptA, kUnitA, 10.0f, 10.0f, false, 20, true, true, false, false));
                    const auto dec = tracker.EvaluateWaitStep(kScriptA, kUnitA, timerA, 20, 2000, true, 0u);
                    EXPECT(dec.effectiveTimeoutMs == 1400);
                    EXPECT(dec.pollIntervalMs == 250);
                    EXPECT(dec.newWaitTimerMs == timerA + 20);
                    timerA = dec.newWaitTimerMs;
                    if (dec.action == bw::WaitStepAction::ProbeNow) {
                        probesA.push_back(timerA);
                    } else if (dec.action == bw::WaitStepAction::TriggerTimeout) {
                        timeoutAtA = timerA;
                    }
                };
                auto stepB = [&]() {
                    if (timeoutAtB >= 0) {
                        return;
                    }
                    EXPECT(!tracker.OnTick(kScriptB, kUnitB, 14.0f, 10.0f, false, 20, true, true, false, false));
                    const auto dec = tracker.EvaluateWaitStep(kScriptB, kUnitB, timerB, 20, 2000, true, 0u);
                    EXPECT(dec.effectiveTimeoutMs == 2800);
                    EXPECT(dec.pollIntervalMs == 500);
                    EXPECT(dec.newWaitTimerMs == timerB + 20);
                    timerB = dec.newWaitTimerMs;
                    if (dec.action == bw::WaitStepAction::ProbeNow) {
                        probesB.push_back(timerB);
                    } else if (dec.action == bw::WaitStepAction::TriggerTimeout) {
                        timeoutAtB = timerB;
                    }
                };

                if (!reverseOrder) {
                    stepA();
                    stepB();
                } else {
                    stepB();
                    stepA();
                }
            }

            EXPECT(timeoutAtA == 1401);
            EXPECT(timeoutAtB == 2801);
            // A probes roughly every 250ms before 1400ms (at 261, 521, 781, 1041, 1301 -> 5 probes).
            EXPECT(probesA.size() == 5u);
            if (probesA.size() == 5u) {
                EXPECT(probesA[0] == 261);
                EXPECT(probesA[1] == 521);
                EXPECT(probesA[4] == 1301);
            }
            // B probes roughly every 500ms before 2800ms (at 501, 1001, 1501, 2001, 2501 -> 5 probes).
            EXPECT(probesB.size() == 5u);
            if (probesB.size() == 5u) {
                EXPECT(probesB[0] == 501);
                EXPECT(probesB[1] == 1001);
                EXPECT(probesB[4] == 2501);
            }
        };

        runHeadOnScenario(false);
        runHeadOnScenario(true);
    }

    // 3. Explicit optionalBlockerUnitId, solo blocker, radius boundary, stale peer, DeadlockStagger=0,
    //    fresh wait episode reset, and recycled scriptKey with new unitId.
    {
        bw::VehicleCoopTracker tracker;
        constexpr uintptr_t kScriptA = 0x20010000u;
        constexpr uintptr_t kScriptFar = 0x20020000u;
        constexpr uintptr_t kScriptEdge = 0x20030000u;

        // Solo vehicle with no competing peers uses uniform base timeout (2000ms) and 350ms poll.
        tracker.OnTick(kScriptA, 50u, 0.0f, 0.0f, false, 20, true, false, false, false);
        const auto soloDec = tracker.EvaluateWaitStep(kScriptA, 50u, 1, 20, 2000, true, 0u);
        EXPECT(soloDec.effectiveTimeoutMs == 2000);
        EXPECT(soloDec.pollIntervalMs == 350);
        EXPECT(soloDec.action == bw::WaitStepAction::SkipProbe);

        // Explicit optionalBlockerUnitId overrides peer lookup even when solo.
        const auto explicitLow = tracker.EvaluateWaitStep(kScriptA, 50u, 1, 20, 2000, true, 99u);
        EXPECT(explicitLow.effectiveTimeoutMs == 1400);
        EXPECT(explicitLow.pollIntervalMs == 250);

        const auto explicitHigh = tracker.EvaluateWaitStep(kScriptA, 50u, 1, 20, 2000, true, 12u);
        EXPECT(explicitHigh.effectiveTimeoutMs == 2800);
        EXPECT(explicitHigh.pollIntervalMs == 500);

        // Peer outside corridor radius (> 10.0f) is ignored -> solo behavior.
        tracker.OnTick(kScriptFar, 99u, 10.1f, 0.0f, false, 20, true, false, false, false);
        const auto farDec = tracker.EvaluateWaitStep(kScriptA, 50u, 1, 20, 2000, true, 0u);
        EXPECT(farDec.effectiveTimeoutMs == 2000);
        EXPECT(farDec.pollIntervalMs == 350);

        // Peer at exact corridor radius boundary (dist == 10.0f) IS detected as competing peer.
        tracker.OnTick(kScriptEdge, 99u, 10.0f, 0.0f, false, 20, true, false, false, false);
        const auto edgeDec = tracker.EvaluateWaitStep(kScriptA, 50u, 1, 20, 2000, true, 0u);
        EXPECT(edgeDec.effectiveTimeoutMs == 1400);
        EXPECT(edgeDec.pollIntervalMs == 250);

        // DeadlockStagger=0 disables asymmetric priority even with a nearby peer or explicit blocker.
        const auto noStagger1 = tracker.EvaluateWaitStep(kScriptA, 50u, 1, 20, 2000, false, 0u);
        EXPECT(noStagger1.effectiveTimeoutMs == 2000);
        EXPECT(noStagger1.pollIntervalMs == 350);

        const auto noStagger2 = tracker.EvaluateWaitStep(kScriptA, 50u, 1, 20, 2000, false, 99u);
        EXPECT(noStagger2.effectiveTimeoutMs == 2000);
        EXPECT(noStagger2.pollIntervalMs == 350);

        // Convenience overload honors configured policy (DeadlockStagger=0 + custom base timeout).
        bw::PathfindingConfig customCfg{};
        customCfg.vehicleWaitTimeoutMs = 3000;
        customCfg.deadlockStagger = false;
        tracker.Configure(customCfg);
        const auto policyDec = tracker.EvaluateWaitStep(kScriptA, 50u, 1, 20, 99u);
        EXPECT(policyDec.effectiveTimeoutMs == 3000);
        EXPECT(policyDec.pollIntervalMs == 350);

        // Wait-episode reset when currentWaitTimerMs drops below lastWaitTimerMs.
        const auto midWait = tracker.EvaluateWaitStep(kScriptA, 50u, 340, 20, 2000, false, 0u);
        EXPECT(midWait.action == bw::WaitStepAction::ProbeNow); // 360 >= 350, nextProbeAtMs -> 710
        const auto skipAfterProbe = tracker.EvaluateWaitStep(kScriptA, 50u, 360, 20, 2000, false, 0u);
        EXPECT(skipAfterProbe.action == bw::WaitStepAction::SkipProbe); // 380 < 710
        const auto restartedWait = tracker.EvaluateWaitStep(kScriptA, 50u, 100, 20, 2000, false, 0u);
        EXPECT(restartedWait.action == bw::WaitStepAction::SkipProbe); // fresh episode: 120 < 350
        const auto restartedProbe = tracker.EvaluateWaitStep(kScriptA, 50u, 340, 20, 2000, false, 0u);
        EXPECT(restartedProbe.action == bw::WaitStepAction::ProbeNow); // 360 >= 350 again

        // Peer untouched for > 2000ms is ignored for corridor priority.
        for (int i = 0; i < 25; ++i) {
            tracker.OnTick(kScriptA, 50u, 0.0f, 0.0f, false, 100, true, false, false, false);
        }
        const auto stalePeerDec = tracker.EvaluateWaitStep(kScriptA, 50u, 1, 20, 2000, true, 0u);
        EXPECT(stalePeerDec.effectiveTimeoutMs == 2000);
        EXPECT(stalePeerDec.pollIntervalMs == 350);

        // Recycled scriptKey with new unitId resets wait & anti-oscillation state cleanly.
        bw::PathfindingConfig antiCfg{};
        antiCfg.antiOscillation = true;
        tracker.Configure(antiCfg);
        // Accumulate 2800ms of zero movement on unitId=50.
        tracker.OnTick(kScriptA, 50u, 5.0f, 5.0f, false, 100, true, false, false, false);
        for (int i = 0; i < 28; ++i) {
            EXPECT(!tracker.OnTick(kScriptA, 50u, 5.0f, 5.0f, false, 100, true, false, false, false));
        }
        // Now heap address kScriptA is recycled for unitId=777: must NOT trigger on next 300ms!
        EXPECT(!tracker.OnTick(kScriptA, 777u, 5.0f, 5.0f, false, 100, true, false, false, false));
        EXPECT(!tracker.OnTick(kScriptA, 777u, 5.0f, 5.0f, false, 300, true, false, false, false));
    }

    // 4. Stale-entry eviction (> 15000ms) & multi-vehicle virtual clock stability.
    {
        bw::VehicleCoopTracker tracker;
        // 20 active vehicles ticking 20ms together for 50 frames (1000ms) must NOT drift or evict.
        for (int frame = 0; frame < 50; ++frame) {
            for (uint32_t v = 1; v <= 20; ++v) {
                const uintptr_t key = static_cast<uintptr_t>(0x30000000u + v * 0x100u);
                tracker.OnTick(key, v, static_cast<float>(v) * 20.0f, 0.0f, false, 20, false, false, false, false);
            }
        }
        EXPECT(tracker.TrackedCount() == 20u);
        EXPECT(tracker.VirtualClockMs() == 980u); // 49 steps of 20ms after frame 0 registration

        // Stop ticking vehicles 2..20 while vehicle 1 keeps ticking past 15000ms.
        const uintptr_t kKeeper = 0x30000100u;
        for (int i = 0; i < 160; ++i) {
            tracker.OnTick(kKeeper, 1u, 20.0f, 0.0f, false, 100, false, false, false, false);
        }
        EXPECT(tracker.TrackedCount() == 1u);
    }

    // 5. Anti-oscillation & wedged-corner stuck detector:
    //    - Normal moving vehicle (>= 0.5 units / 3s) never triggers.
    //    - Wedged vehicle triggers with escalating backoff (3000 -> 5000 -> 8000 -> 8000).
    //    - Real progress (>= 1.0 units, both smooth and single-step) resets backoff back to 3000ms.
    //    - Rapid gear flips (>= 3 in < 3000ms with < 0.5 progress) via OnSegmentTransition and OnTick.
    //    - Suppression during pendingPath / waiting / finished / !activelyMoving / antiOscillation=false.
    {
        bw::VehicleCoopTracker tracker;
        constexpr uintptr_t kVehNormal = 0x40010000u;

        // Normal moving vehicle advancing 0.05 units per 100ms (1.5 units / 3s) over 12s never triggers.
        float x = 0.0f;
        for (int i = 0; i < 120; ++i) {
            x += 0.05f;
            EXPECT(!tracker.OnTick(kVehNormal, 100u, x, 0.0f, false, 100, true, false, false, false));
        }

        // Wedged vehicle (< 0.5 units over 3000ms): triggers at 3000, +3000 (6000), +5000 (11000), +8000 (19000).
        constexpr uintptr_t kVehWedged = 0x40020000u;
        EXPECT(!tracker.OnTick(kVehWedged, 101u, 50.0f, 50.0f, false, 100, true, false, false, false));

        std::vector<int32_t> triggerTimes;
        int32_t elapsed = 0;
        for (int i = 0; i < 200; ++i) {
            elapsed += 100;
            // Small jitter <= 0.2 units (well below 0.5 progress threshold).
            const float jitter = (i % 2 == 0) ? 0.1f : -0.1f;
            if (tracker.OnTick(kVehWedged, 101u, 50.0f + jitter, 50.0f, false, 100, true, false, false, false)) {
                triggerTimes.push_back(elapsed);
            }
        }
        EXPECT(triggerTimes.size() == 4u);
        if (triggerTimes.size() == 4u) {
            EXPECT(triggerTimes[0] == 3000);
            EXPECT(triggerTimes[1] == 6000);  // +3000ms backoff tier 1
            EXPECT(triggerTimes[2] == 11000); // +5000ms backoff tier 2
            EXPECT(triggerTimes[3] == 19000); // +8000ms backoff tier 3
        }

        // Sustained real progress (>= 1.5 units across 6 x 0.26-unit increments) triggers an
        // early mid-window anchor + backoff reset from 8000ms back to 3000ms.
        float moveX = 49.9f;
        for (int i = 0; i < 6; ++i) {
            moveX += 0.26f; // reaches +1.56 >= 1.5f on step 5 (early reset of anchor, window, flips, backoff)
            EXPECT(!tracker.OnTick(kVehWedged, 101u, moveX, 50.0f, false, 100, true, false, false, false));
        }
        // Now wedge again: first trigger at +3000ms, second trigger MUST be at +3000ms (reset backoff, not 8000ms!).
        int32_t postResetFirst = -1;
        int32_t postResetSecond = -1;
        int32_t postElapsed = 0;
        for (int i = 0; i < 70; ++i) {
            postElapsed += 100;
            if (tracker.OnTick(kVehWedged, 101u, moveX, 50.0f, false, 100, true, false, false, false)) {
                if (postResetFirst < 0) {
                    postResetFirst = postElapsed;
                } else if (postResetSecond < 0) {
                    postResetSecond = postElapsed;
                }
            }
        }
        EXPECT(postResetFirst == 3000);
        EXPECT(postResetSecond == 6000);

        // P1-03 regression: cyclic back-and-forth oscillation (0.0 -> 0.6 -> 0.0 -> 0.6 -> 0.0
        // over 3000ms, zero net displacement) MUST trigger recovery without premature 0.5-unit wipe!
        {
            constexpr uintptr_t kVehCyclic = 0x40025000u;
            EXPECT(!tracker.OnTick(kVehCyclic, 110u, 0.0f, 0.0f, false, 100, true, false, false, false));
            // 2 cycles of 1500ms each (15 ticks x 100ms): 0.0 -> 0.6 (ticks 1..8) -> 0.0 (ticks 9..15).
            int32_t cyclicTriggerAt = -1;
            int32_t cyclicElapsed = 0;
            for (int tick = 1; tick <= 30; ++tick) {
                cyclicElapsed += 100;
                const int phase = (tick - 1) % 15; // 0..14
                float wobbleX = 0.0f;
                if (phase < 7) {
                    wobbleX = 0.6f * (static_cast<float>(phase + 1) / 8.0f);
                } else if (phase == 7) {
                    wobbleX = 0.6f; // peak >= 0.5f, < 1.5f
                } else {
                    wobbleX = 0.6f * (static_cast<float>(14 - phase) / 7.0f);
                }
                if (tracker.OnTick(kVehCyclic, 110u, wobbleX, 0.0f, false, 100, true, false, false, false)) {
                    cyclicTriggerAt = cyclicElapsed;
                }
            }
            EXPECT(cyclicTriggerAt == 3000);
        }

        // P1-03 regression: rapid >= 3 gear flips with 0.6-unit excursion returning near anchor
        // MUST preserve recentGearFlips across the 0.6-unit wobble and trigger recovery!
        {
            constexpr uintptr_t kVehWobbleFlip = 0x40026000u;
            EXPECT(!tracker.OnTick(kVehWobbleFlip, 111u, 10.0f, 10.0f, false, 100, true, false, false, false));
            // Excursion to 10.6 (+0.6 units) and flip 1 -> MUST NOT wipe anchor or flips.
            EXPECT(!tracker.OnTick(kVehWobbleFlip, 111u, 10.6f, 10.0f, true, 200, true, false, false, false));
            // Return to 10.0 and flip 2.
            EXPECT(!tracker.OnTick(kVehWobbleFlip, 111u, 10.0f, 10.0f, false, 200, true, false, false, false));
            // Excursion to 10.6 and flip 3 (at 10.6 dist=0.6 >= 0.5 so wait until return near anchor).
            EXPECT(!tracker.OnTick(kVehWobbleFlip, 111u, 10.6f, 10.0f, true, 200, true, false, false, false));
            // Return to 10.2 (net displacement 0.2 < 0.5 with 3 flips in window) -> MUST trigger!
            EXPECT(tracker.OnTick(kVehWobbleFlip, 111u, 10.2f, 10.0f, true, 200, true, false, false, false));
        }

        // P1-03 regression: genuine steady slow forward travel (>= 0.5 net per 3000ms, strictly < 1.5
        // per window) MUST NEVER falsely trigger recovery, and >= 1.0 net at 3000ms resets backoff!
        {
            constexpr uintptr_t kVehSteadySlow = 0x40027000u;
            float steadyX = 0.0f;
            EXPECT(!tracker.OnTick(kVehSteadySlow, 112u, steadyX, 0.0f, false, 100, true, false, false, false));
            // 0.02 units per 100ms = 0.60 units per 3000ms window across 5 windows (15000ms).
            for (int i = 0; i < 150; ++i) {
                steadyX += 0.02f;
                EXPECT(!tracker.OnTick(kVehSteadySlow, 112u, steadyX, 0.0f, false, 100, true, false, false, false));
            }

            // Also verify >= 1.0 (sub-1.5) net progress at 3000ms resets escalated 8000ms backoff to 3000ms.
            constexpr uintptr_t kVehBoundaryReset = 0x40027500u;
            EXPECT(!tracker.OnTick(kVehBoundaryReset, 114u, 0.0f, 0.0f, false, 100, true, false, false, false));
            int32_t escalations = 0;
            for (int i = 0; i < 110; ++i) { // triggers at 3000 (tier1->5000), 6000 (tier2->8000), 11000 (tier3->8000)
                if (tracker.OnTick(kVehBoundaryReset, 114u, 0.0f, 0.0f, false, 100, true, false, false, false)) {
                    ++escalations;
                }
            }
            EXPECT(escalations == 3);
            // Move 1.2 units (< 1.5f early threshold, >= 1.0f backoff reset) over 3000ms (30 x 0.04).
            float bx = 0.0f;
            for (int i = 0; i < 30; ++i) {
                bx += 0.04f;
                EXPECT(!tracker.OnTick(kVehBoundaryReset, 114u, bx, 0.0f, false, 100, true, false, false, false));
            }
            // Wedge again: backoff was reset to 3000ms at the 3000ms boundary, so triggers at +3000 and +6000!
            int32_t bFirst = -1;
            int32_t bSecond = -1;
            int32_t bElapsed = 0;
            for (int i = 0; i < 70; ++i) {
                bElapsed += 100;
                if (tracker.OnTick(kVehBoundaryReset, 114u, bx, 0.0f, false, 100, true, false, false, false)) {
                    if (bFirst < 0) bFirst = bElapsed;
                    else if (bSecond < 0) bSecond = bElapsed;
                }
            }
            EXPECT(bFirst == 3000);
            EXPECT(bSecond == 6000);
        }

        // P1-03 regression: waiting/stopping pauses the window & gear-flip count across 0.6-unit wobble.
        {
            constexpr uintptr_t kVehPauseWobble = 0x40028000u;
            EXPECT(!tracker.OnTick(kVehPauseWobble, 113u, 0.0f, 0.0f, false, 100, true, false, false, false));
            // First 1500ms wobble 0.0 -> 0.6 -> 0.0 with 2 gear flips.
            EXPECT(!tracker.OnTick(kVehPauseWobble, 113u, 0.6f, 0.0f, true, 750, true, false, false, false));
            EXPECT(!tracker.OnTick(kVehPauseWobble, 113u, 0.0f, 0.0f, false, 750, true, false, false, false));
            // Pause while waiting for 2000ms: must NOT trigger or wipe elapsed time / gear flips.
            for (int i = 0; i < 20; ++i) {
                EXPECT(!tracker.OnTick(kVehPauseWobble, 113u, 0.0f, 0.0f, false, 100, true, true, false, false));
            }
            // Resume with 3rd gear flip at 0.0 -> triggers immediately because flips were preserved!
            EXPECT(tracker.OnTick(kVehPauseWobble, 113u, 0.1f, 0.0f, true, 100, true, false, false, false));
        }

        // Rapid gear flips via OnSegmentTransition (must NOT double-count with subsequent OnTick).
        constexpr uintptr_t kVehFlipSeg = 0x40030000u;
        EXPECT(!tracker.OnTick(kVehFlipSeg, 102u, 20.0f, 20.0f, false, 100, true, false, false, false));
        tracker.OnSegmentTransition(kVehFlipSeg, 102u, false, true, 0xA001u); // flip 1
        EXPECT(!tracker.OnTick(kVehFlipSeg, 102u, 20.1f, 20.0f, true, 200, true, false, false, false));
        tracker.OnSegmentTransition(kVehFlipSeg, 102u, true, false, 0xA002u); // flip 2
        EXPECT(!tracker.OnTick(kVehFlipSeg, 102u, 20.0f, 20.0f, false, 200, true, false, false, false));
        tracker.OnSegmentTransition(kVehFlipSeg, 102u, false, true, 0xA003u); // flip 3 in 600ms (< 3000ms)
        EXPECT(tracker.OnTick(kVehFlipSeg, 102u, 20.1f, 20.0f, true, 200, true, false, false, false));

        // While on 3000ms cooldown, another 3 rapid flips must be suppressed.
        tracker.OnSegmentTransition(kVehFlipSeg, 102u, true, false, 0xA004u);
        EXPECT(!tracker.OnTick(kVehFlipSeg, 102u, 20.0f, 20.0f, false, 100, true, false, false, false));
        tracker.OnSegmentTransition(kVehFlipSeg, 102u, false, true, 0xA005u);
        EXPECT(!tracker.OnTick(kVehFlipSeg, 102u, 20.1f, 20.0f, true, 100, true, false, false, false));
        tracker.OnSegmentTransition(kVehFlipSeg, 102u, true, false, 0xA006u);
        EXPECT(!tracker.OnTick(kVehFlipSeg, 102u, 20.0f, 20.0f, false, 100, true, false, false, false));

        // Direct OnTick gear-flip detection without OnSegmentTransition.
        constexpr uintptr_t kVehFlipTick = 0x40040000u;
        EXPECT(!tracker.OnTick(kVehFlipTick, 103u, 30.0f, 30.0f, false, 100, true, false, false, false));
        EXPECT(!tracker.OnTick(kVehFlipTick, 103u, 30.1f, 30.0f, true, 200, true, false, false, false));  // flip 1
        EXPECT(!tracker.OnTick(kVehFlipTick, 103u, 30.0f, 30.0f, false, 200, true, false, false, false)); // flip 2
        EXPECT(tracker.OnTick(kVehFlipTick, 103u, 30.1f, 30.0f, true, 200, true, false, false, false));   // flip 3 -> trigger!

        // Suppression checks: isWaiting, isPendingPath, isFinished, !isActivelyMoving, antiOscillation=false.
        constexpr uintptr_t kVehSup = 0x40050000u;
        EXPECT(!tracker.OnTick(kVehSup, 104u, 40.0f, 40.0f, false, 100, true, false, false, false));
        for (int i = 0; i < 40; ++i) {
            EXPECT(!tracker.OnTick(kVehSup, 104u, 40.0f, 40.0f, false, 100, true, true, false, false)); // waiting
            EXPECT(!tracker.OnTick(kVehSup, 104u, 40.0f, 40.0f, false, 100, true, false, true, false)); // pendingPath
            EXPECT(!tracker.OnTick(kVehSup, 104u, 40.0f, 40.0f, false, 100, true, false, false, true)); // finished
            EXPECT(!tracker.OnTick(kVehSup, 104u, 40.0f, 40.0f, false, 100, false, false, false, false)); // not moving
        }

        bw::PathfindingConfig noAntiCfg{};
        noAntiCfg.antiOscillation = false;
        tracker.Configure(noAntiCfg);
        for (int i = 0; i < 40; ++i) {
            EXPECT(!tracker.OnTick(kVehSup, 104u, 40.0f, 40.0f, (i % 2) != 0, 100, true, false, false, false));
        }

        // Clean mission teardown via Clear().
        EXPECT(tracker.TrackedCount() > 0u);
        tracker.Clear();
        EXPECT(tracker.TrackedCount() == 0u);
        EXPECT(tracker.VirtualClockMs() == 0u);
    }

    // 6. InfantryYieldTracker: retry counts (0/1/2), static-blocker immediate fallback,
    //    path/segment/unitId change reset, OnSegmentSuccess reset, stale eviction, and Clear().
    {
        bw::InfantryYieldTracker infantry;
        constexpr uintptr_t kInfScript = 0x50010000u;
        constexpr uint32_t kInfUnit = 301u;
        constexpr uintptr_t kPathA = 0x60010000u;
        constexpr uintptr_t kPathB = 0x60020000u;
        constexpr uintptr_t kSeg1 = 0x70010000u;
        constexpr uintptr_t kSeg2 = 0x70020000u;

        // maxYieldRetries = 2: initial H2 -> ShortYield150ms (#1), expiry #1 -> ShortYield150ms (#2), expiry #2 -> VanillaReroute.
        {
            const auto d0 = infantry.EvaluateBlockedSegment(kInfScript, kInfUnit, kPathA, kSeg1, true, 2, false);
            EXPECT(d0.action == bw::InfantryYieldAction::ShortYield150ms && d0.yieldDelayMs == 150);
            EXPECT(infantry.TrackedCount() == 1u);

            const auto d1 = infantry.EvaluateBlockedSegment(kInfScript, kInfUnit, kPathA, kSeg1, true, 2, true);
            EXPECT(d1.action == bw::InfantryYieldAction::ShortYield150ms && d1.yieldDelayMs == 150);
            EXPECT(infantry.TrackedCount() == 1u);

            const auto d2 = infantry.EvaluateBlockedSegment(kInfScript, kInfUnit, kPathA, kSeg1, true, 2, true);
            EXPECT(d2.action == bw::InfantryYieldAction::VanillaReroute && d2.yieldDelayMs == 0);
            EXPECT(infantry.TrackedCount() == 0u);
        }

        // maxYieldRetries = 1: initial H2 -> ShortYield150ms (#1), expiry #1 -> VanillaReroute.
        {
            const auto d0 = infantry.EvaluateBlockedSegment(kInfScript, kInfUnit, kPathA, kSeg1, true, 1, false);
            EXPECT(d0.action == bw::InfantryYieldAction::ShortYield150ms && d0.yieldDelayMs == 150);

            const auto d1 = infantry.EvaluateBlockedSegment(kInfScript, kInfUnit, kPathA, kSeg1, true, 1, true);
            EXPECT(d1.action == bw::InfantryYieldAction::VanillaReroute && d1.yieldDelayMs == 0);
            EXPECT(infantry.TrackedCount() == 0u);
        }

        // maxYieldRetries = 0: always passes through on H2 / reroutes on expiry with zero stored state.
        {
            const auto d0 = infantry.EvaluateBlockedSegment(kInfScript, kInfUnit, kPathA, kSeg1, true, 0, false);
            EXPECT(d0.action == bw::InfantryYieldAction::VanillaPassThrough && d0.yieldDelayMs == 0);
            EXPECT(infantry.TrackedCount() == 0u);

            const auto d1 = infantry.EvaluateBlockedSegment(kInfScript, kInfUnit, kPathA, kSeg1, true, 0, true);
            EXPECT(d1.action == bw::InfantryYieldAction::VanillaReroute && d1.yieldDelayMs == 0);
            EXPECT(infantry.TrackedCount() == 0u);
        }

        // Static blocker (isTransientMovingBlocker == false): immediate fallback without extra yields.
        {
            const auto dInit = infantry.EvaluateBlockedSegment(kInfScript, kInfUnit, kPathA, kSeg1, false, 2, false);
            EXPECT(dInit.action == bw::InfantryYieldAction::VanillaPassThrough && dInit.yieldDelayMs == 0);
            EXPECT(infantry.TrackedCount() == 0u);

            // Moving blocker becomes static mid-yield: expiry probe immediately falls back to VanillaReroute.
            const auto dStart = infantry.EvaluateBlockedSegment(kInfScript, kInfUnit, kPathA, kSeg1, true, 2, false);
            EXPECT(dStart.action == bw::InfantryYieldAction::ShortYield150ms && dStart.yieldDelayMs == 150);
            const auto dStatic = infantry.EvaluateBlockedSegment(kInfScript, kInfUnit, kPathA, kSeg1, false, 2, true);
            EXPECT(dStatic.action == bw::InfantryYieldAction::VanillaReroute && dStatic.yieldDelayMs == 0);
            EXPECT(infantry.TrackedCount() == 0u);
        }

        // Segment change, path change, unitId change, and OnSegmentSuccess each reset yieldCount cleanly.
        {
            // Consume yield #1 on (kPathA, kSeg1).
            EXPECT(infantry.EvaluateBlockedSegment(kInfScript, kInfUnit, kPathA, kSeg1, true, 2, false).action ==
                   bw::InfantryYieldAction::ShortYield150ms);
            // Switch to kSeg2 -> resets count, grants 2 full yields on kSeg2!
            EXPECT(infantry.EvaluateBlockedSegment(kInfScript, kInfUnit, kPathA, kSeg2, true, 2, false).action ==
                   bw::InfantryYieldAction::ShortYield150ms);
            EXPECT(infantry.EvaluateBlockedSegment(kInfScript, kInfUnit, kPathA, kSeg2, true, 2, true).action ==
                   bw::InfantryYieldAction::ShortYield150ms);
            EXPECT(infantry.EvaluateBlockedSegment(kInfScript, kInfUnit, kPathA, kSeg2, true, 2, true).action ==
                   bw::InfantryYieldAction::VanillaReroute);

            // Switch pathPtr (kPathA -> kPathB) resets count.
            EXPECT(infantry.EvaluateBlockedSegment(kInfScript, kInfUnit, kPathA, kSeg1, true, 2, false).action ==
                   bw::InfantryYieldAction::ShortYield150ms);
            EXPECT(infantry.EvaluateBlockedSegment(kInfScript, kInfUnit, kPathB, kSeg1, true, 2, false).action ==
                   bw::InfantryYieldAction::ShortYield150ms);
            EXPECT(infantry.EvaluateBlockedSegment(kInfScript, kInfUnit, kPathB, kSeg1, true, 2, true).action ==
                   bw::InfantryYieldAction::ShortYield150ms);

            // Recycled scriptKey with new unitId resets count.
            EXPECT(infantry.EvaluateBlockedSegment(kInfScript, kInfUnit + 1u, kPathB, kSeg1, true, 2, false).action ==
                   bw::InfantryYieldAction::ShortYield150ms);
            EXPECT(infantry.EvaluateBlockedSegment(kInfScript, kInfUnit + 1u, kPathB, kSeg1, true, 2, true).action ==
                   bw::InfantryYieldAction::ShortYield150ms);

            // OnSegmentSuccess erases script state so next block starts fresh.
            infantry.OnSegmentSuccess(kInfScript);
            EXPECT(infantry.TrackedCount() == 0u);
            EXPECT(infantry.EvaluateBlockedSegment(kInfScript, kInfUnit, kPathA, kSeg1, true, 2, false).action ==
                   bw::InfantryYieldAction::ShortYield150ms);
            EXPECT(infantry.EvaluateBlockedSegment(kInfScript, kInfUnit, kPathA, kSeg1, true, 2, true).action ==
                   bw::InfantryYieldAction::ShortYield150ms);
        }

        // Stale eviction (> 15000ms) and Clear() teardown.
        {
            infantry.Clear();
            EXPECT(infantry.TrackedCount() == 0u);
            EXPECT(infantry.VirtualClockMs() == 0u);

            EXPECT(infantry.EvaluateBlockedSegment(0x50020000u, 401u, kPathA, kSeg1, true, 2, false).action ==
                   bw::InfantryYieldAction::ShortYield150ms);
            infantry.AdvanceClock(10000);
            EXPECT(infantry.TrackedCount() == 1u);
            EXPECT(infantry.EvaluateBlockedSegment(0x50030000u, 402u, kPathA, kSeg1, true, 2, false).action ==
                   bw::InfantryYieldAction::ShortYield150ms);
            EXPECT(infantry.TrackedCount() == 2u);

            infantry.AdvanceClock(6000); // First script age 16000 > 15000 -> evicted; second age 6000 -> kept.
            EXPECT(infantry.TrackedCount() == 1u);

            infantry.Clear();
            EXPECT(infantry.TrackedCount() == 0u);
            EXPECT(infantry.VirtualClockMs() == 0u);
        }
    }
}

void TestPathfindingMoveScriptHooks() {
    auto readU8 = [](const void* p, size_t off) -> uint8_t {
        uint8_t v = 0;
        std::memcpy(&v, static_cast<const uint8_t*>(p) + off, sizeof(v));
        return v;
    };
    auto writeU8 = [](void* p, size_t off, uint8_t v) {
        std::memcpy(static_cast<uint8_t*>(p) + off, &v, sizeof(v));
    };
    auto readI32 = [](const void* p, size_t off) -> int32_t {
        int32_t v = 0;
        std::memcpy(&v, static_cast<const uint8_t*>(p) + off, sizeof(v));
        return v;
    };
    auto writeI32 = [](void* p, size_t off, int32_t v) {
        std::memcpy(static_cast<uint8_t*>(p) + off, &v, sizeof(v));
    };
    auto readU32 = [](const void* p, size_t off) -> uint32_t {
        uint32_t v = 0;
        std::memcpy(&v, static_cast<const uint8_t*>(p) + off, sizeof(v));
        return v;
    };
    auto writeU32 = [](void* p, size_t off, uint32_t v) {
        std::memcpy(static_cast<uint8_t*>(p) + off, &v, sizeof(v));
    };
    auto writeF32 = [](void* p, size_t off, float v) {
        std::memcpy(static_cast<uint8_t*>(p) + off, &v, sizeof(v));
    };
    auto writePtr = [](void* p, size_t off, void* v) {
        std::memcpy(static_cast<uint8_t*>(p) + off, &v, sizeof(v));
    };

    // Fake retail structures mirroring exact verified offsets.
    struct FakeSegment {
        alignas(8) uint8_t raw[0x2C]{};
        void SetEnd(float x, float y) {
            std::memcpy(raw + bw::kSegmentEndXOffset, &x, sizeof(x));
            std::memcpy(raw + bw::kSegmentEndYOffset, &y, sizeof(y));
        }
    };

    struct FakeUnitPath {
        alignas(8) uint8_t raw[0x18]{};
        void SetSegments(FakeSegment* begin, FakeSegment* cur, FakeSegment* end) {
            std::memcpy(raw + bw::kUnitPathBeginOffset, &begin, sizeof(begin));
            std::memcpy(raw + bw::kUnitPathEndOffset, &end, sizeof(end));
            std::memcpy(raw + bw::kUnitPathCurrentOffset, &cur, sizeof(cur));
        }
    };

    struct FakeUnit {
        alignas(8) uint8_t raw[0x360]{};
        bool movingFlag = true;
        int32_t objectType = 0; // 0 = infantry, 4 = vehicle, 9 = static prop

        static uint8_t __fastcall IsMovingVfunc(void* self, void* /*edx*/) {
            return static_cast<FakeUnit*>(self)->movingFlag ? 1u : 0u;
        }

        static const uintptr_t* Vtable() {
            static uintptr_t vt[0x100]{};
            static bool inited = false;
            if (!inited) {
                vt[bw::kUnitVtableIsMovingOffset / sizeof(uintptr_t)] =
                    reinterpret_cast<uintptr_t>(&IsMovingVfunc);
                inited = true;
            }
            return vt;
        }

        void Init(uint32_t id, float x, float y, FakeUnitPath* path, int32_t type = 4, bool moving = true) {
            std::memset(raw, 0, sizeof(raw));
            const uintptr_t* vt = Vtable();
            std::memcpy(raw, &vt, sizeof(vt));
            std::memcpy(raw + bw::kUnitObjectIdOffset, &id, sizeof(id));
            std::memcpy(raw + bw::kUnitPosXOffset, &x, sizeof(x));
            std::memcpy(raw + bw::kUnitPosYOffset, &y, sizeof(y));
            std::memcpy(raw + bw::kUnitPathPtrOffset, &path, sizeof(path));
            objectType = type;
            movingFlag = moving;
        }
    };

    struct FakeMapObject {
        alignas(8) uint8_t raw[0x64]{};
        void SetUnit(void* u) {
            std::memcpy(raw + bw::kMapObjectUnitOffset, &u, sizeof(u));
        }
    };

    struct FakeMap {
        alignas(8) uint8_t raw[0x40]{};
        int32_t width = 16;
        int32_t height = 16;
        std::vector<uint32_t> grid;
        std::map<std::pair<int32_t, int32_t>, FakeMapObject*> objects;

        void Init(int32_t w, int32_t h) {
            width = w;
            height = h;
            grid.assign(static_cast<size_t>(w * h), 0u);
            objects.clear();
            std::memset(raw, 0, sizeof(raw));
            std::memcpy(raw + bw::kMapWalkWidthOffset, &width, sizeof(width));
            std::memcpy(raw + bw::kMapWalkHeightOffset, &height, sizeof(height));
            uint32_t* gridPtr = grid.data();
            std::memcpy(raw + bw::kMapWalkGridOffset, &gridPtr, sizeof(gridPtr));
        }

        void PlaceDynamic(int32_t x, int32_t y, FakeMapObject* obj, uint32_t flags = bw::kWalkGridDynamicMask) {
            grid[static_cast<size_t>(y * width + x)] = flags;
            objects[{x, y}] = obj;
        }
    };

    struct FakeVehScript {
        alignas(8) uint8_t raw[0xE0]{};
        void BindUnit(FakeUnit* u) {
            void* owner = u ? (u->raw + bw::kMoveScriptOwnerToUnitDelta) : nullptr;
            std::memcpy(raw + bw::kMoveScriptOwnerOffset, &owner, sizeof(owner));
        }
    };

    struct FakeCharScript {
        alignas(8) uint8_t raw[0x100]{};
        void BindUnit(FakeUnit* u) {
            void* owner = u ? (u->raw + bw::kMoveScriptOwnerToUnitDelta) : nullptr;
            std::memcpy(raw + bw::kMoveScriptOwnerOffset, &owner, sizeof(owner));
        }
    };

    struct HookMockState {
        void* globalMapPtr = nullptr;
        int32_t origVehTickCalls = 0;
        int32_t origVehWaitCalls = 0;
        int32_t lastOrigVehWaitTimerObserved = -1;
        uint32_t lastOrigVehWaitDtAccumObserved = 0;
        int32_t origVehAdvanceCalls = 0;
        int32_t origVehInitSegCalls = 0;
        uint8_t nextBackwardOnSegTransition = 0;
        FakeSegment* nextSegOnTransition = nullptr;

        int32_t origCharTickCalls = 0;
        int32_t origCharTryNextSegCalls = 0;
        int32_t vanillaPathWipeCalls = 0;
        uint8_t nextCharTryNextResult = 0;
        int32_t retailRetryDelayMs = 380;
        bw::PathfindingConfig activeInfantryCfg{};
        bool activeInfantrySp = true;
        bw::MoveScriptRuntimeHelpers activeInfantryHelpers{};
        bw::InfantryYieldTracker* activeInfantryTracker = nullptr;
    };
    static HookMockState s_ms;
    s_ms = HookMockState{};

    struct MockFns {
        static void* __fastcall ObjectLookup(void* mapPtr, void* /*edx*/, int32_t x, int32_t y) {
            auto* map = static_cast<FakeMap*>(mapPtr);
            auto it = map->objects.find({x, y});
            return (it != map->objects.end()) ? static_cast<void*>(it->second) : nullptr;
        }

        static uint8_t __fastcall IsObjectType(void* unitPtr, void* /*edx*/, int32_t type) {
            const auto* u = static_cast<const FakeUnit*>(unitPtr);
            if (!u) return 0u;
            if (type == 0) return (u->objectType == 0 || u->objectType == 13) ? 1u : 0u;
            return (u->objectType == type) ? 1u : 0u;
        }

        static uint8_t __fastcall OrigVehWait(void* script, void* /*edx*/) {
            ++s_ms.origVehWaitCalls;
            int32_t wt = 0;
            uint32_t dtAcc = 0;
            std::memcpy(&wt, static_cast<const uint8_t*>(script) + bw::kVehMoveWaitTimerOffset, sizeof(wt));
            std::memcpy(&dtAcc, static_cast<const uint8_t*>(script) + bw::kVehMoveDtAccumOffset, sizeof(dtAcc));
            s_ms.lastOrigVehWaitTimerObserved = wt;
            s_ms.lastOrigVehWaitDtAccumObserved = dtAcc;
            const int32_t newTimer = wt + static_cast<int32_t>(dtAcc);
            std::memcpy(static_cast<uint8_t*>(script) + bw::kVehMoveWaitTimerOffset, &newTimer, sizeof(newTimer));
            if (newTimer > 8000) {
                const uint8_t pending = 1u;
                const int32_t zeroI = 0;
                const uint32_t zeroU = 0u;
                std::memcpy(static_cast<uint8_t*>(script) + bw::kVehMovePendingPathOffset, &pending, sizeof(pending));
                std::memcpy(static_cast<uint8_t*>(script) + bw::kVehMoveWaitTimerOffset, &zeroI, sizeof(zeroI));
                std::memcpy(static_cast<uint8_t*>(script) + bw::kVehMoveDtAccumOffset, &zeroU, sizeof(zeroU));
                return 0u;
            }
            return 1u;
        }

        static void __fastcall OrigVehTick(void* script, void* /*edx*/, uint32_t dt) {
            ++s_ms.origVehTickCalls;
            uint32_t acc = 0;
            std::memcpy(&acc, static_cast<const uint8_t*>(script) + bw::kVehMoveDtAccumOffset, sizeof(acc));
            acc += dt;
            if (acc >= bw::kVehMoveMinDtAccumMs) {
                acc = 0u;
            }
            std::memcpy(static_cast<uint8_t*>(script) + bw::kVehMoveDtAccumOffset, &acc, sizeof(acc));
        }

        static uint8_t __fastcall OrigVehAdvance(void* script, void* /*edx*/, uint8_t* changed) {
            ++s_ms.origVehAdvanceCalls;
            if (changed) *changed = 1u;
            void* unit = bw::ResolveMoveScriptUnit(script);
            if (unit) {
                std::memcpy(static_cast<uint8_t*>(unit) + bw::kUnitBackwardOffset, &s_ms.nextBackwardOnSegTransition, 1u);
            }
            std::memcpy(static_cast<uint8_t*>(script) + bw::kVehMoveCurrentSegOffset, &s_ms.nextSegOnTransition, sizeof(void*));
            return 1u;
        }

        static uint8_t __fastcall OrigVehInitSeg(void* script, void* /*edx*/) {
            ++s_ms.origVehInitSegCalls;
            void* unit = bw::ResolveMoveScriptUnit(script);
            if (unit) {
                std::memcpy(static_cast<uint8_t*>(unit) + bw::kUnitBackwardOffset, &s_ms.nextBackwardOnSegTransition, 1u);
            }
            std::memcpy(static_cast<uint8_t*>(script) + bw::kVehMoveCurrentSegOffset, &s_ms.nextSegOnTransition, sizeof(void*));
            return 1u;
        }

        static uint8_t __fastcall OrigCharTryNextSeg(void* script, void* /*edx*/) {
            ++s_ms.origCharTryNextSegCalls;
            if (s_ms.nextCharTryNextResult != 0u) {
                return 1u;
            }
            std::memcpy(
                static_cast<uint8_t*>(script) + bw::kCharMoveRetryTimerOffset,
                &s_ms.retailRetryDelayMs,
                sizeof(s_ms.retailRetryDelayMs)
            );
            return 0u;
        }

        // Models retail H1 calling HookedCharMoveTryNextSeg (H2) when retryTimer expires,
        // and calling 0x6CA110 path wipe if H2 returns 0.
        static void __fastcall OrigCharTick(void* script, void* /*edx*/, uint32_t dt) {
            ++s_ms.origCharTickCalls;
            int32_t finishTimer = 0;
            int32_t retryTimer = 0;
            float dtScale = 1.0f;
            std::memcpy(&finishTimer, static_cast<const uint8_t*>(script) + bw::kCharMoveFinishTimerOffset, sizeof(finishTimer));
            std::memcpy(&retryTimer, static_cast<const uint8_t*>(script) + bw::kCharMoveRetryTimerOffset, sizeof(retryTimer));
            std::memcpy(&dtScale, static_cast<const uint8_t*>(script) + bw::kCharMoveDtScaleOffset, sizeof(dtScale));
            const int32_t scaledDt = static_cast<int32_t>(static_cast<double>(dt) * static_cast<double>(dtScale));
            if (finishTimer > 0) {
                finishTimer -= scaledDt;
                std::memcpy(static_cast<uint8_t*>(script) + bw::kCharMoveFinishTimerOffset, &finishTimer, sizeof(finishTimer));
                return;
            }
            if (retryTimer > 0) {
                retryTimer -= scaledDt;
                std::memcpy(static_cast<uint8_t*>(script) + bw::kCharMoveRetryTimerOffset, &retryTimer, sizeof(retryTimer));
                if (retryTimer <= 0) {
                    const auto origTryFn = reinterpret_cast<bw::CharMoveTryNextSegFn>(&OrigCharTryNextSeg);
                    const uint8_t ok = s_ms.activeInfantryTracker
                        ? bw::ExecuteCharMoveTryNextSegHook(
                              script,
                              s_ms.activeInfantryCfg,
                              s_ms.activeInfantrySp,
                              origTryFn,
                              s_ms.activeInfantryHelpers,
                              *s_ms.activeInfantryTracker)
                        : OrigCharTryNextSeg(script, nullptr);
                    if (ok != 0u) {
                        const int32_t zero = 0;
                        std::memcpy(static_cast<uint8_t*>(script) + bw::kCharMoveRetryTimerOffset, &zero, sizeof(zero));
                    } else {
                        ++s_ms.vanillaPathWipeCalls;
                    }
                }
            }
        }
    };

    const auto origVehWaitFn = reinterpret_cast<bw::VehMoveWaitFn>(&MockFns::OrigVehWait);
    const auto origVehTickFn = reinterpret_cast<bw::VehMoveTickFn>(&MockFns::OrigVehTick);
    const auto origVehAdvanceFn = reinterpret_cast<bw::VehMoveAdvanceFn>(&MockFns::OrigVehAdvance);
    const auto origVehInitSegFn = reinterpret_cast<bw::VehMoveInitSegFn>(&MockFns::OrigVehInitSeg);
    const auto origCharTickFn = reinterpret_cast<bw::CharMoveTickFn>(&MockFns::OrigCharTick);
    const auto origCharTryNextFn = reinterpret_cast<bw::CharMoveTryNextSegFn>(&MockFns::OrigCharTryNextSeg);

    FakeMap map{};
    map.Init(16, 16);
    s_ms.globalMapPtr = map.raw;

    bw::MoveScriptRuntimeHelpers rtHelpers{};
    rtHelpers.globalMapPtrSlot = &s_ms.globalMapPtr;
    rtHelpers.objectLookup = reinterpret_cast<bw::MapObjectLookupFn>(&MockFns::ObjectLookup);
    rtHelpers.isObjectType = reinterpret_cast<bw::UnitIsObjectTypeFn>(&MockFns::IsObjectType);
    EXPECT(rtHelpers.IsValid());

    bw::PathfindingConfig pfCfg{};
    pfCfg.enabled = true;
    pfCfg.vehicleWaitTimeoutMs = 2000;
    pfCfg.deadlockStagger = true;
    pfCfg.antiOscillation = true;
    pfCfg.infantryYieldRetries = 2;

    // 1. InfantryYieldTracker::CanAttemptShortYield semantics & f1 multi-script + small dtScale test.
    {
        bw::InfantryYieldTracker tracker;
        constexpr uintptr_t kScript0 = 0x61000000u;
        constexpr uintptr_t kDeadScript = 0x6100FF00u;
        constexpr uintptr_t kPath = 0x62000000u;
        constexpr uintptr_t kSeg = 0x63000000u;

        // Untracked / max==0 -> false.
        EXPECT(!tracker.CanAttemptShortYield(0u, 2));
        EXPECT(!tracker.CanAttemptShortYield(kScript0, 2));
        EXPECT(!tracker.CanAttemptShortYield(kScript0, 0));

        // max==1: after initial H2 block (yieldCount=1), CanAttemptShortYield is false (final probe falls through to retail H1!).
        EXPECT(tracker.EvaluateBlockedSegment(kScript0, 1u, kPath, kSeg, true, 1, false).action ==
               bw::InfantryYieldAction::ShortYield150ms);
        EXPECT(!tracker.CanAttemptShortYield(kScript0, 1));
        tracker.OnSegmentSuccess(kScript0);

        // max==2: after initial H2 block (yieldCount=1) -> true; after expiry #1 (yieldCount=2) -> false (final probe!).
        EXPECT(tracker.EvaluateBlockedSegment(kScript0, 1u, kPath, kSeg, true, 2, false).action ==
               bw::InfantryYieldAction::ShortYield150ms);
        EXPECT(tracker.CanAttemptShortYield(kScript0, 2));
        EXPECT(tracker.EvaluateBlockedSegment(kScript0, 1u, kPath, kSeg, true, 2, true).action ==
               bw::InfantryYieldAction::ShortYield150ms);
        EXPECT(!tracker.CanAttemptShortYield(kScript0, 2));

        // Followup f1: 25 infantry scripts ticking 20ms/frame with small dtScale on blocked script0
        // MUST NOT accelerate clock eviction of active entries; dead script IS evicted after > 15s sim time.
        tracker.Clear();
        EXPECT(tracker.EvaluateBlockedSegment(kScript0, 10u, kPath, kSeg, true, 2, false).action ==
               bw::InfantryYieldAction::ShortYield150ms);
        EXPECT(tracker.EvaluateBlockedSegment(kDeadScript, 99u, kPath, kSeg, true, 2, false).action ==
               bw::InfantryYieldAction::ShortYield150ms);
        EXPECT(tracker.TrackedCount() == 2u);

        // 150 frames x 25 scripts x 20ms: undeduplicated would be 75,000ms (evicting kScript0!),
        // deduplicated must stay ~2980ms..3000ms and preserve kScript0's active record!
        for (int frame = 0; frame < 150; ++frame) {
            for (int i = 0; i < 25; ++i) {
                const uintptr_t sKey = kScript0 + static_cast<uintptr_t>(i) * 0x100u;
                tracker.OnTick(sKey, 20);
            }
        }
        EXPECT(tracker.VirtualClockMs() >= 2960u && tracker.VirtualClockMs() <= 3000u);
        EXPECT(tracker.TrackedCount() == 2u);
        EXPECT(tracker.CanAttemptShortYield(kScript0, 2));

        // Continue 650 more frames (+13,000ms -> total ~16,000ms > 15,000ms):
        // kDeadScript (stopped ticking) is evicted, while kScript0 (actively ticking) survives!
        for (int frame = 0; frame < 650; ++frame) {
            for (int i = 0; i < 25; ++i) {
                const uintptr_t sKey = kScript0 + static_cast<uintptr_t>(i) * 0x100u;
                tracker.OnTick(sKey, 20);
            }
        }
        EXPECT(tracker.VirtualClockMs() >= 15900u && tracker.VirtualClockMs() <= 16050u);
        EXPECT(tracker.TrackedCount() == 1u);
        EXPECT(tracker.CanAttemptShortYield(kScript0, 2));
        EXPECT(!tracker.CanAttemptShortYield(kDeadScript, 2));
    }

    // 2. Vehicle H6 Wait hook harness: asymmetric deadlock breaking via H4 blocker lookup,
    //    staggered ProbeNow/SkipProbe, stock waitTimer=8000 delegation, and MP bypass.
    {
        bw::VehicleCoopTracker vehTracker(pfCfg);

        FakeSegment segA[2]{};
        segA[0].SetEnd(5.5f, 5.5f);
        FakeUnitPath pathA{};
        pathA.SetSegments(&segA[0], &segA[0], &segA[1]);

        FakeUnit unitA{};
        unitA.Init(10u, 4.0f, 5.0f, &pathA, 4, true);
        FakeVehScript scriptA{};
        scriptA.BindUnit(&unitA);
        writePtr(scriptA.raw, bw::kVehMoveCurrentSegOffset, &segA[0]);

        FakeUnit blockerB{};
        blockerB.Init(20u, 5.5f, 5.5f, nullptr, 4, true);
        FakeMapObject mapObjB{};
        mapObjB.SetUnit(&blockerB);
        map.Init(16, 16);
        map.PlaceDynamic(5, 5, &mapObjB);

        // Verify ProbeSegmentBlockerUnitId resolves blockerB's id (20).
        EXPECT(bw::ProbeSegmentBlockerUnitId(&unitA, &segA[0], rtHelpers) == 20u);

        // Drive Vehicle A (id=10 < blocker id=20 -> low priority: 1400ms timeout, 250ms poll).
        writeI32(scriptA.raw, bw::kVehMoveWaitTimerOffset, 1);
        int32_t probeCount = 0;
        int32_t skipCount = 0;
        bool timedOut = false;
        s_ms.origVehWaitCalls = 0;

        for (int step = 0; step < 100 && !timedOut; ++step) {
            writeU32(scriptA.raw, bw::kVehMoveDtAccumOffset, 20u);
            const uint8_t ret = bw::ExecuteVehMoveWaitHook(
                scriptA.raw, pfCfg, true, origVehWaitFn, rtHelpers, vehTracker);
            if (s_ms.origVehWaitCalls > 0) {
                timedOut = true;
                EXPECT(ret == 0u);
                EXPECT(s_ms.lastOrigVehWaitTimerObserved == 8000);
                EXPECT(s_ms.lastOrigVehWaitDtAccumObserved == 20u);
                EXPECT(readU8(scriptA.raw, bw::kVehMovePendingPathOffset) == 1u);
                EXPECT(readI32(scriptA.raw, bw::kVehMoveWaitTimerOffset) == 0);
                EXPECT(readU32(scriptA.raw, bw::kVehMoveDtAccumOffset) == 0u);
            } else if (ret == 1u) {
                ++probeCount;
                EXPECT(readU32(scriptA.raw, bw::kVehMoveDtAccumOffset) == 20u);
            } else {
                ++skipCount;
                EXPECT(readU32(scriptA.raw, bw::kVehMoveDtAccumOffset) == 0u);
            }
        }
        EXPECT(timedOut);
        EXPECT(probeCount == 5); // 250ms staggered probes before 1400ms timeout
        EXPECT(skipCount > 50);

        // Edge case: TriggerTimeout when dtAccum == 0 must set waitTimer = 8001 so newTimer > 8000!
        s_ms.origVehWaitCalls = 0;
        writeU8(scriptA.raw, bw::kVehMovePendingPathOffset, 0u);
        writeI32(scriptA.raw, bw::kVehMoveWaitTimerOffset, 1401);
        writeU32(scriptA.raw, bw::kVehMoveDtAccumOffset, 0u);
        EXPECT(bw::ExecuteVehMoveWaitHook(
            scriptA.raw, pfCfg, true, origVehWaitFn, rtHelpers, vehTracker) == 0u);
        EXPECT(s_ms.origVehWaitCalls == 1);
        EXPECT(s_ms.lastOrigVehWaitTimerObserved == 8001);
        EXPECT(readU8(scriptA.raw, bw::kVehMovePendingPathOffset) == 1u);

        // MP 100% bypass: does not touch tracker or alter waitTimer to 8000.
        vehTracker.Clear();
        s_ms.origVehWaitCalls = 0;
        writeI32(scriptA.raw, bw::kVehMoveWaitTimerOffset, 1500);
        writeU32(scriptA.raw, bw::kVehMoveDtAccumOffset, 20u);
        EXPECT(bw::ExecuteVehMoveWaitHook(
            scriptA.raw, pfCfg, false, origVehWaitFn, rtHelpers, vehTracker) == 1u);
        EXPECT(s_ms.origVehWaitCalls == 1);
        EXPECT(s_ms.lastOrigVehWaitTimerObserved == 1500);
        EXPECT(vehTracker.TrackedCount() == 0u);
    }

    // 3. Vehicle H3 + H5 + H7 anti-oscillation harness:
    //    - H5/H7 record backward flips cleanly without calling origWait.
    //    - H3 triggers stock recovery via origWait(waitTimer=8000) ONLY when vfunc_304() != 0.
    //    - When vfunc_304() == 0, H3 safely falls through to origTick (never unbalanced vfunc_3A8!).
    //    - MP bypass calls origTick/origAdvance/origInitSeg directly with zero tracker writes.
    {
        bw::VehicleCoopTracker vehTracker(pfCfg);

        FakeSegment segs[2]{};
        segs[0].SetEnd(10.0f, 10.0f);
        FakeUnitPath path{};
        path.SetSegments(&segs[0], &segs[0], &segs[1]);

        FakeUnit unit{};
        unit.Init(33u, 8.0f, 8.0f, &path, 4, false); // Start with vfunc_304() == false!
        FakeVehScript script{};
        script.BindUnit(&unit);
        writeI32(script.raw, bw::kVehMoveStopStateOffset, 0);
        writeI32(script.raw, bw::kVehMoveWaitTimerOffset, 0);
        writeU8(script.raw, bw::kVehMovePendingPathOffset, 0u);
        writeU8(script.raw, bw::kVehMoveFinishedOffset, 0u);

        s_ms.origVehTickCalls = 0;
        s_ms.origVehWaitCalls = 0;
        s_ms.origVehAdvanceCalls = 0;
        s_ms.origVehInitSegCalls = 0;

        // First tick registers anchor.
        bw::ExecuteVehMoveTickHook(script.raw, 100u, pfCfg, true, origVehTickFn, origVehWaitFn, vehTracker);

        // 3 rapid gear flips via H7 + H5 + H5 while vfunc_304() == false -> must NOT call origWait!
        uint8_t changed = 0u;
        s_ms.nextBackwardOnSegTransition = 1u;
        s_ms.nextSegOnTransition = &segs[0];
        EXPECT(bw::ExecuteVehMoveInitSegHook(script.raw, pfCfg, true, origVehInitSegFn, vehTracker) == 1u);
        bw::ExecuteVehMoveTickHook(script.raw, 100u, pfCfg, true, origVehTickFn, origVehWaitFn, vehTracker);

        s_ms.nextBackwardOnSegTransition = 0u;
        EXPECT(bw::ExecuteVehMoveAdvanceHook(script.raw, &changed, pfCfg, true, origVehAdvanceFn, vehTracker) == 1u);
        bw::ExecuteVehMoveTickHook(script.raw, 100u, pfCfg, true, origVehTickFn, origVehWaitFn, vehTracker);

        s_ms.nextBackwardOnSegTransition = 1u;
        EXPECT(bw::ExecuteVehMoveAdvanceHook(script.raw, &changed, pfCfg, true, origVehAdvanceFn, vehTracker) == 1u);
        bw::ExecuteVehMoveTickHook(script.raw, 100u, pfCfg, true, origVehTickFn, origVehWaitFn, vehTracker);

        EXPECT(s_ms.origVehInitSegCalls == 1);
        EXPECT(s_ms.origVehAdvanceCalls == 2);
        EXPECT(s_ms.origVehWaitCalls == 0); // Refused unsafe recovery while vfunc_304() == 0!
        EXPECT(s_ms.origVehTickCalls == 4);

        // Once vfunc_304() returns true, the latched gear-flip recovery MUST fire on the next
        // eligible tick (not dropped or wasted on cooldown while vfunc_304() was false!).
        unit.movingFlag = true;
        writeU32(script.raw, bw::kVehMoveDtAccumOffset, 0u);
        bw::ExecuteVehMoveTickHook(script.raw, 100u, pfCfg, true, origVehTickFn, origVehWaitFn, vehTracker);
        EXPECT(s_ms.origVehWaitCalls == 1);
        EXPECT(s_ms.lastOrigVehWaitTimerObserved == 8000);
        EXPECT(readU8(script.raw, bw::kVehMovePendingPathOffset) == 1u);

        // 3b. Retail H5 gear-shift braking sequence (stopState = 2, movingFlag = false across
        //     braking ticks before 0x739900 restores stopState = 0 & movingFlag = true, including
        //     same-tick H5 transition after 0x739900 clears stopState) MUST preserve recentGearFlips
        //     and trigger recovery once stopState returns to 0 with vfunc_304() == true!
        vehTracker.Clear();
        unit.movingFlag = true;
        writeU8(unit.raw, bw::kUnitBackwardOffset, 0u);
        writeI32(script.raw, bw::kVehMoveStopStateOffset, 0);
        writeI32(script.raw, bw::kVehMoveWaitTimerOffset, 0);
        writeU8(script.raw, bw::kVehMovePendingPathOffset, 0u);
        writeU8(script.raw, bw::kVehMoveFinishedOffset, 0u);
        writeU32(script.raw, bw::kVehMoveDtAccumOffset, 0u);
        s_ms.origVehTickCalls = 0;
        s_ms.origVehWaitCalls = 0;

        // Tick 0: register anchor while moving forward (stopState=0, movingFlag=true).
        bw::ExecuteVehMoveTickHook(script.raw, 40u, pfCfg, true, origVehTickFn, origVehWaitFn, vehTracker);

        // Flip 1 (0 -> 1): retail H5 sets stopState=2 and vfunc_3A8(0) (movingFlag=false).
        s_ms.nextBackwardOnSegTransition = 1u;
        s_ms.nextSegOnTransition = &segs[0];
        EXPECT(bw::ExecuteVehMoveAdvanceHook(script.raw, &changed, pfCfg, true, origVehAdvanceFn, vehTracker) == 1u);
        writeI32(script.raw, bw::kVehMoveStopStateOffset, 2);
        unit.movingFlag = false;

        // 3 braking ticks at stopState=2 (MUST pause window, NOT wipe recentGearFlips!).
        for (int b = 0; b < 3; ++b) {
            bw::ExecuteVehMoveTickHook(script.raw, 40u, pfCfg, true, origVehTickFn, origVehWaitFn, vehTracker);
        }
        EXPECT(s_ms.origVehWaitCalls == 0);

        // Same-tick braking completion + H5 flip 2 (1 -> 0): H3 entered with stopState=2 (state.isWaiting=true),
        // then 0x739900 cleared stopState=0 & restored movingFlag=true, then H4->H5 flipped 1 -> 0 and set stopState=2.
        s_ms.nextBackwardOnSegTransition = 0u;
        EXPECT(bw::ExecuteVehMoveAdvanceHook(script.raw, &changed, pfCfg, true, origVehAdvanceFn, vehTracker) == 1u);
        writeI32(script.raw, bw::kVehMoveStopStateOffset, 2);
        unit.movingFlag = false;

        for (int b = 0; b < 3; ++b) {
            bw::ExecuteVehMoveTickHook(script.raw, 40u, pfCfg, true, origVehTickFn, origVehWaitFn, vehTracker);
        }
        EXPECT(s_ms.origVehWaitCalls == 0);

        // Flip 3 (0 -> 1): H5 sets stopState=2, movingFlag=false.
        s_ms.nextBackwardOnSegTransition = 1u;
        EXPECT(bw::ExecuteVehMoveAdvanceHook(script.raw, &changed, pfCfg, true, origVehAdvanceFn, vehTracker) == 1u);
        writeI32(script.raw, bw::kVehMoveStopStateOffset, 2);
        unit.movingFlag = false;

        // While braking (stopState=2, movingFlag=false), recovery MUST NOT fire yet!
        for (int b = 0; b < 3; ++b) {
            bw::ExecuteVehMoveTickHook(script.raw, 40u, pfCfg, true, origVehTickFn, origVehWaitFn, vehTracker);
        }
        EXPECT(s_ms.origVehWaitCalls == 0);

        // Braking completes (stopState=0, movingFlag=true): next H3 tick fires stock recovery immediately!
        writeI32(script.raw, bw::kVehMoveStopStateOffset, 0);
        unit.movingFlag = true;
        writeU32(script.raw, bw::kVehMoveDtAccumOffset, 0u);
        bw::ExecuteVehMoveTickHook(script.raw, 40u, pfCfg, true, origVehTickFn, origVehWaitFn, vehTracker);
        EXPECT(s_ms.origVehWaitCalls == 1);
        EXPECT(s_ms.lastOrigVehWaitTimerObserved == 8000);
        EXPECT(readU8(script.raw, bw::kVehMovePendingPathOffset) == 1u);

        // 3c. Obstacle wait (stopState=3, waitTimer>0) pauses progress window without wiping it.
        vehTracker.Clear();
        unit.movingFlag = true;
        writeI32(script.raw, bw::kVehMoveStopStateOffset, 0);
        writeI32(script.raw, bw::kVehMoveWaitTimerOffset, 0);
        writeU8(script.raw, bw::kVehMovePendingPathOffset, 0u);
        writeU32(script.raw, bw::kVehMoveDtAccumOffset, 0u);
        s_ms.origVehWaitCalls = 0;

        bw::ExecuteVehMoveTickHook(script.raw, 100u, pfCfg, true, origVehTickFn, origVehWaitFn, vehTracker); // register
        for (int i = 0; i < 25; ++i) { // accumulate 2500ms of zero progress
            bw::ExecuteVehMoveTickHook(script.raw, 100u, pfCfg, true, origVehTickFn, origVehWaitFn, vehTracker);
        }
        EXPECT(s_ms.origVehWaitCalls == 0);
        // Enter obstacle wait (stopState=3, waitTimer=1) for 10 ticks: window pauses (does NOT trigger or wipe).
        writeI32(script.raw, bw::kVehMoveStopStateOffset, 3);
        writeI32(script.raw, bw::kVehMoveWaitTimerOffset, 1);
        for (int i = 0; i < 10; ++i) {
            bw::ExecuteVehMoveTickHook(script.raw, 100u, pfCfg, true, origVehTickFn, origVehWaitFn, vehTracker);
        }
        EXPECT(s_ms.origVehWaitCalls == 0);
        // Exit obstacle wait: only 500ms more (5 ticks) needed to reach 3000ms (proving window was paused, not wiped!).
        writeI32(script.raw, bw::kVehMoveStopStateOffset, 0);
        writeI32(script.raw, bw::kVehMoveWaitTimerOffset, 0);
        for (int i = 0; i < 5; ++i) {
            bw::ExecuteVehMoveTickHook(script.raw, 100u, pfCfg, true, origVehTickFn, origVehWaitFn, vehTracker);
        }
        EXPECT(s_ms.origVehWaitCalls == 1);

        // 3d. High-FPS sub-20ms ticks (100 FPS dt=10ms & ~144 FPS dt=7ms):
        //     Must NOT drop recovery when exact 3000ms/backoff expiry lands on combinedDtAccum < 20!
        auto runSub20MsWedge = [&](uint32_t dtMs, int32_t totalMs, int32_t expectedTriggers) {
            vehTracker.Clear();
            unit.movingFlag = true;
            writeI32(script.raw, bw::kVehMoveStopStateOffset, 0);
            writeI32(script.raw, bw::kVehMoveWaitTimerOffset, 0);
            writeU8(script.raw, bw::kVehMovePendingPathOffset, 0u);
            writeU32(script.raw, bw::kVehMoveDtAccumOffset, 0u);
            s_ms.origVehWaitCalls = 0;

            const int32_t frames = totalMs / static_cast<int32_t>(dtMs);
            for (int32_t f = 0; f < frames; ++f) {
                // Simulate completed re-route clearing pendingPath after each recovery trigger.
                if (readU8(script.raw, bw::kVehMovePendingPathOffset) != 0u) {
                    writeU8(script.raw, bw::kVehMovePendingPathOffset, 0u);
                }
                bw::ExecuteVehMoveTickHook(script.raw, dtMs, pfCfg, true, origVehTickFn, origVehWaitFn, vehTracker);
            }
            EXPECT(s_ms.origVehWaitCalls == expectedTriggers);
        };
        // At 100 FPS (dt=10ms), over 20000ms wedged: triggers at ~3010, ~6010, ~11010, ~19010 -> 4 triggers!
        runSub20MsWedge(10u, 20000, 4);
        // At ~144 FPS (dt=7ms), over 12000ms wedged: triggers at ~3010, ~6020, ~11030 -> 3 triggers!
        runSub20MsWedge(7u, 12000, 3);

        // Now verify standard 100ms wedged ticks (register + 29 non-trigger + 30th trigger).
        unit.movingFlag = true;
        vehTracker.Clear();
        writeI32(script.raw, bw::kVehMoveStopStateOffset, 0);
        writeI32(script.raw, bw::kVehMoveWaitTimerOffset, 0);
        writeU8(script.raw, bw::kVehMovePendingPathOffset, 0u);
        s_ms.origVehTickCalls = 0;
        s_ms.origVehWaitCalls = 0;

        // Initial tick registers anchor at (8, 8).
        bw::ExecuteVehMoveTickHook(script.raw, 100u, pfCfg, true, origVehTickFn, origVehWaitFn, vehTracker);
        for (int i = 0; i < 30; ++i) {
            writeU32(script.raw, bw::kVehMoveDtAccumOffset, 0u);
            bw::ExecuteVehMoveTickHook(script.raw, 100u, pfCfg, true, origVehTickFn, origVehWaitFn, vehTracker);
        }
        EXPECT(s_ms.origVehWaitCalls == 1);
        EXPECT(s_ms.lastOrigVehWaitTimerObserved == 8000);
        EXPECT(s_ms.lastOrigVehWaitDtAccumObserved == 100u);
        EXPECT(readU8(script.raw, bw::kVehMovePendingPathOffset) == 1u);
        EXPECT(s_ms.origVehTickCalls == 30); // 1 register + 29 non-trigger ticks; 30th tick invoked origWait instead!

        // 3e. P1-04 (followup f2) regression: cfg.antiOscillation=false suppresses recovery in
        //     ExecuteVehMoveTickHook even when tracker's internal policy has antiOscillation=true,
        //     while still updating spatial positions for corridor deadlock priority!
        {
            bw::PathfindingConfig trackerPolicyCfg = pfCfg;
            trackerPolicyCfg.antiOscillation = true;
            bw::VehicleCoopTracker mismatchedTracker(trackerPolicyCfg);

            bw::PathfindingConfig callCfg = pfCfg;
            callCfg.antiOscillation = false;

            FakeUnit peerUnit{};
            peerUnit.Init(99u, 11.0f, 8.0f, &path, 4, true); // 3.0 units away from unit (id=33 at 8,8)
            FakeVehScript peerScript{};
            peerScript.BindUnit(&peerUnit);
            writeI32(peerScript.raw, bw::kVehMoveStopStateOffset, 0);
            writeI32(peerScript.raw, bw::kVehMoveWaitTimerOffset, 0);
            writeU8(peerScript.raw, bw::kVehMovePendingPathOffset, 0u);
            writeU8(peerScript.raw, bw::kVehMoveFinishedOffset, 0u);

            unit.movingFlag = true;
            writeI32(script.raw, bw::kVehMoveStopStateOffset, 0);
            writeI32(script.raw, bw::kVehMoveWaitTimerOffset, 0);
            writeU8(script.raw, bw::kVehMovePendingPathOffset, 0u);
            writeU8(script.raw, bw::kVehMoveFinishedOffset, 0u);
            s_ms.origVehTickCalls = 0;
            s_ms.origVehWaitCalls = 0;

            for (int i = 0; i < 40; ++i) {
                writeU32(script.raw, bw::kVehMoveDtAccumOffset, 0u);
                writeU32(peerScript.raw, bw::kVehMoveDtAccumOffset, 0u);
                bw::ExecuteVehMoveTickHook(
                    script.raw, 100u, callCfg, true, origVehTickFn, origVehWaitFn, mismatchedTracker);
                bw::ExecuteVehMoveTickHook(
                    peerScript.raw, 100u, callCfg, true, origVehTickFn, origVehWaitFn, mismatchedTracker);
            }
            EXPECT(s_ms.origVehWaitCalls == 0);
            EXPECT(s_ms.origVehTickCalls == 80);
            EXPECT(mismatchedTracker.TrackedCount() == 2u);

            // Spatial tracking remained active: unit (id=33) sees peerUnit (id=99) within corridor radius!
            const auto peerDec = mismatchedTracker.EvaluateWaitStep(
                reinterpret_cast<uintptr_t>(script.raw), 33u, 1, 20, 2000, true, 0u);
            EXPECT(peerDec.effectiveTimeoutMs == 1400);
            EXPECT(peerDec.pollIntervalMs == 250);
        }

        // MP bypass on H3/H5/H7: zero tracker state written.
        vehTracker.Clear();
        s_ms.origVehWaitCalls = 0;
        bw::ExecuteVehMoveTickHook(script.raw, 100u, pfCfg, false, origVehTickFn, origVehWaitFn, vehTracker);
        bw::ExecuteVehMoveInitSegHook(script.raw, pfCfg, false, origVehInitSegFn, vehTracker);
        bw::ExecuteVehMoveAdvanceHook(script.raw, &changed, pfCfg, false, origVehAdvanceFn, vehTracker);
        EXPECT(vehTracker.TrackedCount() == 0u);
        EXPECT(s_ms.origVehWaitCalls == 0);
    }

    // 4. Infantry H1 + H2 hook harness:
    //    - Moving-unit blocker gets exact InfantryYieldRetries (2) short 150ms yields, then single-probe
    //      vanilla re-route with zero double TryNextSeg calls.
    //    - Small dtScale with multiple infantry scripts (f1 end-to-end through H1).
    //    - Clearing on expiry #1 and clearing on expiry #2 both succeed cleanly with zero wipes.
    //    - Blocker turning static mid-yield immediately falls back to vanilla re-route.
    //    - Initial static blocker bypasses short yield completely.
    //    - MP 100% bypass: zero tracker writes, zero extra TryNextSeg calls!
    {
        bw::InfantryYieldTracker infTracker;
        s_ms.activeInfantryCfg = pfCfg;
        s_ms.activeInfantrySp = true;
        s_ms.activeInfantryHelpers = rtHelpers;
        s_ms.activeInfantryTracker = &infTracker;

        FakeSegment infSegs[2]{};
        infSegs[0].SetEnd(7.5f, 9.5f);
        FakeUnitPath infPath{};
        infPath.SetSegments(&infSegs[0], &infSegs[0], &infSegs[1]);

        FakeUnit soldier{};
        soldier.Init(501u, 6.5f, 9.5f, &infPath, 0, true);
        FakeCharScript charScript{};
        charScript.BindUnit(&soldier);
        writeF32(charScript.raw, bw::kCharMoveDtScaleOffset, 0.25f); // small dtScale!
        writeI32(charScript.raw, bw::kCharMoveFinishTimerOffset, 0);
        writeI32(charScript.raw, bw::kCharMoveRetryTimerOffset, 0);

        FakeUnit allyMoving{};
        allyMoving.Init(502u, 7.5f, 9.5f, nullptr, 0, true);
        FakeMapObject allyObj{};
        allyObj.SetUnit(&allyMoving);
        map.Init(16, 16);
        map.PlaceDynamic(7, 9, &allyObj);

        EXPECT(bw::IsTargetCellBlockedByMovingUnit(&soldier, &infPath, rtHelpers));

        // 4a. Exhausting 2 short yields under small dtScale (0.25) with 10 other infantry scripts ticking.
        s_ms.nextCharTryNextResult = 0u;
        s_ms.retailRetryDelayMs = 380;
        s_ms.origCharTryNextSegCalls = 0;
        s_ms.vanillaPathWipeCalls = 0;

        // Initial H2 collision -> overwrites 380ms with 150ms (yield #1).
        EXPECT(bw::ExecuteCharMoveTryNextSegHook(
            charScript.raw, pfCfg, true, origCharTryNextFn, rtHelpers, infTracker) == 0u);
        EXPECT(readI32(charScript.raw, bw::kCharMoveRetryTimerOffset) == 150);
        EXPECT(s_ms.origCharTryNextSegCalls == 1);
        EXPECT(infTracker.TrackedCount() == 1u);

        // Tick 29 frames of dt=20ms (scaledDt = 5ms -> 145ms elapsed, retryTimer = 5ms) with 10 sibling scripts.
        FakeCharScript siblings[10]{};
        for (int s = 0; s < 10; ++s) {
            writeF32(siblings[s].raw, bw::kCharMoveDtScaleOffset, 1.0f);
        }
        for (int f = 0; f < 29; ++f) {
            bw::ExecuteCharMoveTickHook(
                charScript.raw, 20u, pfCfg, true, origCharTickFn, origCharTryNextFn, rtHelpers, infTracker);
            for (int s = 0; s < 10; ++s) {
                bw::ExecuteCharMoveTickHook(
                    siblings[s].raw, 20u, pfCfg, true, origCharTickFn, origCharTryNextFn, rtHelpers, infTracker);
            }
        }
        EXPECT(readI32(charScript.raw, bw::kCharMoveRetryTimerOffset) == 5);
        EXPECT(s_ms.origCharTryNextSegCalls == 1);
        EXPECT(s_ms.vanillaPathWipeCalls == 0);

        // Frame 30 (Expiry #1): managed probe sees still-moving blocker -> grants yield #2 (150ms), zero wipes!
        bw::ExecuteCharMoveTickHook(
            charScript.raw, 20u, pfCfg, true, origCharTickFn, origCharTryNextFn, rtHelpers, infTracker);
        EXPECT(readI32(charScript.raw, bw::kCharMoveRetryTimerOffset) == 150);
        EXPECT(s_ms.origCharTryNextSegCalls == 2);
        EXPECT(s_ms.vanillaPathWipeCalls == 0);
        EXPECT(infTracker.TrackedCount() == 1u);

        // Tick 29 more frames (retryTimer -> 5ms).
        for (int f = 0; f < 29; ++f) {
            bw::ExecuteCharMoveTickHook(
                charScript.raw, 20u, pfCfg, true, origCharTickFn, origCharTryNextFn, rtHelpers, infTracker);
        }
        EXPECT(readI32(charScript.raw, bw::kCharMoveRetryTimerOffset) == 5);
        EXPECT(s_ms.origCharTryNextSegCalls == 2);

        // Frame 60 (Expiry #2, final allowed probe): falls through to retail H1 -> single TryNextSeg probe ->
        // still blocked -> erases state and triggers vanilla 6CA110 path wipe with ZERO double TryNextSeg calls!
        bw::ExecuteCharMoveTickHook(
            charScript.raw, 20u, pfCfg, true, origCharTickFn, origCharTryNextFn, rtHelpers, infTracker);
        EXPECT(s_ms.origCharTryNextSegCalls == 3); // Exactly 1 probe on expiry #2 (no double call!)
        EXPECT(s_ms.vanillaPathWipeCalls == 1);
        EXPECT(infTracker.TrackedCount() == 0u);

        // 4b. Clearing on Expiry #1 -> resumes smoothly without path wipe and invokes TryNextSeg ONCE!
        //     4b-1: Ally vacates the map cell (!isMovingBlocker) -> falls through to retail H1 single probe.
        s_ms.origCharTryNextSegCalls = 0;
        s_ms.vanillaPathWipeCalls = 0;
        s_ms.nextCharTryNextResult = 0u;
        writeF32(charScript.raw, bw::kCharMoveDtScaleOffset, 1.0f);
        map.Init(16, 16);
        allyMoving.movingFlag = true;
        map.PlaceDynamic(7, 9, &allyObj);
        EXPECT(bw::ExecuteCharMoveTryNextSegHook(
            charScript.raw, pfCfg, true, origCharTryNextFn, rtHelpers, infTracker) == 0u);
        EXPECT(readI32(charScript.raw, bw::kCharMoveRetryTimerOffset) == 150);
        EXPECT(s_ms.origCharTryNextSegCalls == 1);
        map.Init(16, 16); // Ally moved out of (7, 9): cell is now clear!
        s_ms.nextCharTryNextResult = 1u;
        bw::ExecuteCharMoveTickHook(
            charScript.raw, 150u, pfCfg, true, origCharTickFn, origCharTryNextFn, rtHelpers, infTracker);
        EXPECT(readI32(charScript.raw, bw::kCharMoveRetryTimerOffset) == 0);
        EXPECT(s_ms.origCharTryNextSegCalls == 2); // 1 initial + 1 expiry (zero extra probe!)
        EXPECT(s_ms.vanillaPathWipeCalls == 0);
        EXPECT(infTracker.TrackedCount() == 0u);

        //     4b-2: Cell still reports moving ally, managed probe succeeds -> also invokes TryNextSeg ONCE!
        s_ms.origCharTryNextSegCalls = 0;
        s_ms.vanillaPathWipeCalls = 0;
        s_ms.nextCharTryNextResult = 0u;
        map.Init(16, 16);
        allyMoving.movingFlag = true;
        map.PlaceDynamic(7, 9, &allyObj);
        EXPECT(bw::ExecuteCharMoveTryNextSegHook(
            charScript.raw, pfCfg, true, origCharTryNextFn, rtHelpers, infTracker) == 0u);
        EXPECT(readI32(charScript.raw, bw::kCharMoveRetryTimerOffset) == 150);
        EXPECT(s_ms.origCharTryNextSegCalls == 1);
        s_ms.nextCharTryNextResult = 1u;
        bw::ExecuteCharMoveTickHook(
            charScript.raw, 150u, pfCfg, true, origCharTickFn, origCharTryNextFn, rtHelpers, infTracker);
        EXPECT(readI32(charScript.raw, bw::kCharMoveRetryTimerOffset) == 0);
        EXPECT(s_ms.origCharTryNextSegCalls == 2); // 1 initial + 1 managed probe (origTick sees retryTimer=0)
        EXPECT(s_ms.vanillaPathWipeCalls == 0);
        EXPECT(infTracker.TrackedCount() == 0u);

        // 4c. P1-05 regression: Moving blocker becomes static before Expiry #1 -> immediate VanillaReroute
        //     wipe with EXACTLY ONE TryNextSeg/PRNG invocation on expiry (no double probe, no re-insert!).
        s_ms.origCharTryNextSegCalls = 0;
        s_ms.vanillaPathWipeCalls = 0;
        s_ms.nextCharTryNextResult = 0u;
        map.Init(16, 16);
        allyMoving.movingFlag = true;
        map.PlaceDynamic(7, 9, &allyObj);
        EXPECT(bw::ExecuteCharMoveTryNextSegHook(
            charScript.raw, pfCfg, true, origCharTryNextFn, rtHelpers, infTracker) == 0u);
        EXPECT(readI32(charScript.raw, bw::kCharMoveRetryTimerOffset) == 150);
        EXPECT(s_ms.origCharTryNextSegCalls == 1);
        allyMoving.movingFlag = false; // Stopped moving -> static blocker!
        bw::ExecuteCharMoveTickHook(
            charScript.raw, 150u, pfCfg, true, origCharTickFn, origCharTryNextFn, rtHelpers, infTracker);
        EXPECT(s_ms.origCharTryNextSegCalls == 2); // Exactly 1 TryNextSeg call on expiry (never 2!)
        EXPECT(s_ms.vanillaPathWipeCalls == 1);
        EXPECT(infTracker.TrackedCount() == 0u);

        // 4d. Initial static blocker (movingFlag == false) -> untouched retail 380ms timer, zero tracker state!
        s_ms.vanillaPathWipeCalls = 0;
        allyMoving.movingFlag = false;
        EXPECT(!bw::IsTargetCellBlockedByMovingUnit(&soldier, &infPath, rtHelpers));
        EXPECT(bw::ExecuteCharMoveTryNextSegHook(
            charScript.raw, pfCfg, true, origCharTryNextFn, rtHelpers, infTracker) == 0u);
        EXPECT(readI32(charScript.raw, bw::kCharMoveRetryTimerOffset) == 380);
        EXPECT(infTracker.TrackedCount() == 0u);

        // 4e. MP 100% bypass: moving blocker in MP leaves retail 380ms timer untouched & zero extra probes!
        allyMoving.movingFlag = true;
        s_ms.activeInfantrySp = false;
        s_ms.origCharTryNextSegCalls = 0;
        s_ms.vanillaPathWipeCalls = 0;
        EXPECT(bw::ExecuteCharMoveTryNextSegHook(
            charScript.raw, pfCfg, false, origCharTryNextFn, rtHelpers, infTracker) == 0u);
        EXPECT(readI32(charScript.raw, bw::kCharMoveRetryTimerOffset) == 380);
        EXPECT(infTracker.TrackedCount() == 0u);
        bw::ExecuteCharMoveTickHook(
            charScript.raw, 380u, pfCfg, false, origCharTickFn, origCharTryNextFn, rtHelpers, infTracker);
        EXPECT(s_ms.origCharTryNextSegCalls == 2); // 1 initial H2 + 1 retail expiry H2 (zero extra calls!)
        EXPECT(s_ms.vanillaPathWipeCalls == 1);
        EXPECT(infTracker.TrackedCount() == 0u);

        s_ms.activeInfantryTracker = nullptr;
    }

    // 5. Mission lifecycle teardown integration & config toggle guards.
    {
        bw::Config disabledCfg{};
        disabledCfg.enabled = false;
        EXPECT(!bw::InstallPathfindingMoveScriptPatch(disabledCfg));

        bw::Config pathDisabledCfg{};
        pathDisabledCfg.enabled = true;
        pathDisabledCfg.pathfinding.enabled = false;
        EXPECT(!bw::InstallPathfindingMoveScriptPatch(pathDisabledCfg));

        // Verify RegisterMissionLifecycleCallback + TrackMissionTick/Ended clears external trackers.
        static bw::VehicleCoopTracker s_teardownVeh;
        static bw::InfantryYieldTracker s_teardownInf;
        s_teardownVeh.Clear();
        s_teardownInf.Clear();

        auto teardownCb = [](void* prev, void* cur) {
            if (prev != nullptr && prev != cur) {
                s_teardownVeh.Clear();
                s_teardownInf.Clear();
            }
        };

        bw::ResetTrackedMission();
        EXPECT(bw::RegisterMissionLifecycleCallback(teardownCb));

        int dummyMission = 0;
        bw::TrackMissionTick(&dummyMission);
        s_teardownVeh.OnTick(0x70010000u, 1u, 1.0f, 1.0f, false, 20, true, false, false, false);
        s_teardownInf.EvaluateBlockedSegment(0x70020000u, 2u, 0x10u, 0x20u, true, 2, false);
        EXPECT(s_teardownVeh.TrackedCount() == 1u);
        EXPECT(s_teardownInf.TrackedCount() == 1u);

        bw::TrackMissionEnded(&dummyMission);
        EXPECT(s_teardownVeh.TrackedCount() == 0u);
        EXPECT(s_teardownInf.TrackedCount() == 0u);

        bw::UnregisterMissionLifecycleCallback(teardownCb);
        bw::ResetTrackedMission();
    }
}

void TestDynamicLightsHarvestersLogic() {
    // 1. Strict particle vtable RVA whitelist classification.
    EXPECT(bw::ClassifyParticleVtableRva(bw::kVtableRvaExpPart01) == bw::ParticleLightKind::ExpPart01);
    EXPECT(bw::ClassifyParticleVtableRva(bw::kVtableRvaFire01) == bw::ParticleLightKind::Fire01);
    EXPECT(bw::ClassifyParticleVtableRva(bw::kVtableRvaFlameThrower) == bw::ParticleLightKind::FlameThrower);

    EXPECT(bw::ClassifyParticleVtableRva(bw::kVtableRvaExpSmoke01) == bw::ParticleLightKind::None);
    EXPECT(bw::ClassifyParticleVtableRva(bw::kVtableRvaExplosionJunk) == bw::ParticleLightKind::None);
    EXPECT(bw::ClassifyParticleVtableRva(bw::kVtableRvaShellHit) == bw::ParticleLightKind::None);
    EXPECT(bw::ClassifyParticleVtableRva(bw::kVtableRvaBloodSplash) == bw::ParticleLightKind::None);
    EXPECT(bw::ClassifyParticleVtableRva(0u) == bw::ParticleLightKind::None);
    EXPECT(bw::ClassifyParticleVtableRva(0x123456u) == bw::ParticleLightKind::None);

    // 2. Y2KFX_Light ID 27 (projected headlight / lamp / floodlight).
    {
        bw::Light27HarvestInput in{};
        in.fxPtr = reinterpret_cast<const void*>(0x10002700u);
        in.pos[0] = 10.0f; in.pos[1] = 20.0f; in.pos[2] = 3.0f;
        in.dir[0] = 0.0f; in.dir[1] = 3.0f; in.dir[2] = -4.0f; // downward beam
        in.groundCenter[0] = 10.0f; in.groundCenter[1] = 26.0f;
        in.groundHalfExtent = 4.0f;
        in.spotSize = 1.0f;
        in.renderedDiffuse = 0xFF646464u; // rendered (alpha == 0xFF)
        in.cachedDescriptorRgb = 0x004080FFu; // cool blue floodlight tint
        in.hasCachedDescriptorRgb = true;

        BwDx7DynamicLight light{};
        EXPECT(bw::BuildLight27DynamicLight(in, light));
        EXPECT(light.type == bw::dx7_bridge::kDynamicLightTypeSpot);
        EXPECT(light.sourceId != 0u);
        EXPECT(std::fabs(light.dir[1] - 0.6f) < 1e-4f && std::fabs(light.dir[2] - (-0.8f)) < 1e-4f);
        EXPECT(light.coneCos >= 0.45f && light.coneCos <= 0.94f);
        EXPECT(light.radius >= 7.0f && light.radius <= 36.0f);
        EXPECT(light.color[2] > light.color[0]); // blue floodlight tint preserved

        // Upward beam (dz > 0) rejected.
        bw::Light27HarvestInput upIn = in;
        upIn.dir[2] = 1.0f;
        EXPECT(!bw::BuildLight27DynamicLight(upIn, light));

        // Unrendered (alpha != 0xFF, including 0x00 and partial alpha) rejected to prevent stale brightness.
        bw::Light27HarvestInput skipIn = in;
        skipIn.renderedDiffuse = 0x00808080u;
        EXPECT(!bw::BuildLight27DynamicLight(skipIn, light));
        skipIn.renderedDiffuse = 0x80FFFFFFu;
        EXPECT(!bw::BuildLight27DynamicLight(skipIn, light));
        skipIn.renderedDiffuse = 0xFE646464u;
        EXPECT(!bw::BuildLight27DynamicLight(skipIn, light));
    }

    // 3. Y2KFX_Light ID 29 (omni light).
    {
        bw::Light29HarvestInput in{};
        in.fxPtr = reinterpret_cast<const void*>(0x10002900u);
        in.pos[0] = 5.0f; in.pos[1] = -3.0f; in.pos[2] = 2.0f;
        in.effectSize = 4.0f;
        in.rawColorRgb = 0x00FF8020u;

        BwDx7DynamicLight light{};
        EXPECT(bw::BuildLight29DynamicLight(in, light));
        EXPECT(light.type == bw::dx7_bridge::kDynamicLightTypePoint);
        EXPECT(light.sourceId != 0u);
        EXPECT(std::fabs(light.radius - 10.0f) < 1e-4f);
        EXPECT(light.color[0] > light.color[1] && light.color[1] > light.color[2]);

        in.effectSize = 0.0f;
        EXPECT(!bw::BuildLight29DynamicLight(in, light));
    }

    // 4. Particle FX wrapper (0x689D60 / CDXFXParticleSystem Bezier centroid).
    {
        // Two particles at t=0.5 along straight segments:
        // Particle 0: (0,0,0) -> (10,0,0) => (5,0,0)
        // Particle 1: (0,10,4) -> (10,10,4) => (5,10,4)
        // Centroid = (5, 5, 2)
        alignas(16) uint8_t particles[2 * 0x54]{};
        auto writeParticle = [&](size_t idx, const float p0[3], const float p3[3], uint32_t age, uint32_t life) {
            uint8_t* p = particles + idx * 0x54u;
            const float p1[3] = {
                p0[0] + (p3[0] - p0[0]) / 3.0f,
                p0[1] + (p3[1] - p0[1]) / 3.0f,
                p0[2] + (p3[2] - p0[2]) / 3.0f,
            };
            const float p2[3] = {
                p0[0] + 2.0f * (p3[0] - p0[0]) / 3.0f,
                p0[1] + 2.0f * (p3[1] - p0[1]) / 3.0f,
                p0[2] + 2.0f * (p3[2] - p0[2]) / 3.0f,
            };
            std::memcpy(p + 0x00u, p0, 12u);
            std::memcpy(p + 0x0Cu, p1, 12u);
            std::memcpy(p + 0x18u, p3, 12u); // P3 at +0x18 (verified in 0x6501CF)
            std::memcpy(p + 0x24u, p2, 12u); // P2 at +0x24 (verified in 0x6501D6)
            std::memcpy(p + 0x30u, &age, 4u);
            std::memcpy(p + 0x34u, &life, 4u);
        };
        const float a0[3] = {0.0f, 0.0f, 0.0f}, a3[3] = {10.0f, 0.0f, 0.0f};
        const float b0[3] = {0.0f, 10.0f, 4.0f}, b3[3] = {10.0f, 10.0f, 4.0f};
        writeParticle(0, a0, a3, 500u, 1000u);
        writeParticle(1, b0, b3, 500u, 1000u);

        alignas(16) uint8_t fakePs[0x30]{};
        const uint8_t* ptr = particles;
        uint32_t count = 2u;
        std::memcpy(fakePs + 0x0Cu, &ptr, sizeof(ptr));
        std::memcpy(fakePs + 0x24u, &count, sizeof(count));

        BwDx7DynamicLight expLight{};
        EXPECT(bw::BuildParticleSystemDynamicLight(bw::ParticleLightKind::ExpPart01, fakePs, fakePs, 1000u, expLight));
        EXPECT(expLight.type == bw::dx7_bridge::kDynamicLightTypePoint);
        EXPECT(std::fabs(expLight.pos[0] - 5.0f) < 1e-3f);
        EXPECT(std::fabs(expLight.pos[1] - 5.0f) < 1e-3f);
        EXPECT(std::fabs(expLight.pos[2] - 2.0f) < 1e-3f);

        BwDx7DynamicLight fireLight{};
        EXPECT(bw::BuildParticleSystemDynamicLight(bw::ParticleLightKind::Fire01, fakePs, fakePs, 1000u, fireLight));
        EXPECT(fireLight.sourceId != expLight.sourceId);

        BwDx7DynamicLight flameLight{};
        EXPECT(bw::BuildParticleSystemDynamicLight(bw::ParticleLightKind::FlameThrower, fakePs, fakePs, 1000u, flameLight));
        EXPECT(flameLight.sourceId != fireLight.sourceId);

        // Non-whitelisted kind or zero count rejected.
        EXPECT(!bw::BuildParticleSystemDynamicLight(bw::ParticleLightKind::None, fakePs, fakePs, 1000u, expLight));
        count = 0u;
        std::memcpy(fakePs + 0x24u, &count, sizeof(count));
        EXPECT(!bw::BuildParticleSystemDynamicLight(bw::ParticleLightKind::ExpPart01, fakePs, fakePs, 1000u, expLight));
    }

    // 5. FireShape01 & Ex01 quad harvesting + lifetime filtering.
    {
        alignas(16) uint8_t fx[0xE0]{};
        auto setU32 = [&](size_t off, uint32_t v) { std::memcpy(fx + off, &v, 4u); };
        auto setF32 = [&](size_t off, float v) { std::memcpy(fx + off, &v, 4u); };
        auto setVert = [&](size_t idx, float x, float y, float z) {
            const float v[3] = {x, y, z};
            std::memcpy(fx + 0x50u + idx * 0x18u, v, 12u);
        };
        setU32(0x38u, 500u);  // curTime
        setU32(0x3Cu, 100u);  // startTime
        setU32(0x40u, 2000u); // endTime
        setF32(0xD8u, 2.0f);  // scale
        setVert(0, 18.0f, 28.0f, 1.0f);
        setVert(1, 22.0f, 28.0f, 1.0f);
        setVert(2, 22.0f, 32.0f, 3.0f);
        setVert(3, 18.0f, 32.0f, 3.0f);

        BwDx7DynamicLight fireL{};
        EXPECT(bw::BuildFireShape01DynamicLight(fx, 1000u, fireL));
        EXPECT(std::fabs(fireL.pos[0] - 20.0f) < 1e-4f);
        EXPECT(std::fabs(fireL.pos[1] - 30.0f) < 1e-4f);
        EXPECT(std::fabs(fireL.pos[2] - 2.0f) < 1e-4f);

        BwDx7DynamicLight exL{};
        EXPECT(bw::BuildEx01DynamicLight(fx, exL));
        EXPECT(std::fabs(exL.pos[0] - 20.0f) < 1e-4f);
        EXPECT(exL.intensity > fireL.intensity);

        // Expired lifetime rejected on both FireShape01 and Ex01.
        setU32(0x38u, 2500u);
        EXPECT(!bw::BuildFireShape01DynamicLight(fx, 1000u, fireL));
        EXPECT(!bw::BuildEx01DynamicLight(fx, exL));
    }

    // 6. Weapon flash attachment hierarchy extraction & PreWorldEndCallback.
    {
        struct FakeSceneNode {
            void* const* vtable = nullptr;
            uint8_t pad[0x30]{};
            void* parent = nullptr; // +0x34
            float offset[3]{};

            static void __thiscall TransformPoint(void* self, float* pt) {
                const auto* n = static_cast<const FakeSceneNode*>(self);
                pt[0] += n->offset[0];
                pt[1] += n->offset[1];
                pt[2] += n->offset[2];
            }
        };
        static_assert(offsetof(FakeSceneNode, parent) == 0x34u, "FakeSceneNode parent offset");

        void* fakeNodeVt[0x60 / sizeof(void*)]{};
        fakeNodeVt[0x58 / sizeof(void*)] = reinterpret_cast<void*>(&FakeSceneNode::TransformPoint);

        FakeSceneNode rootNode{};
        rootNode.vtable = fakeNodeVt;
        rootNode.parent = nullptr;
        rootNode.offset[0] = 10.0f; rootNode.offset[1] = 20.0f; rootNode.offset[2] = 1.5f;

        FakeSceneNode flashNode{};
        flashNode.vtable = fakeNodeVt;
        flashNode.parent = &rootNode; // attached!
        flashNode.offset[0] = 2.0f; flashNode.offset[1] = 14.0f; flashNode.offset[2] = 3.5f;

        struct FakeFlashEntry {
            uint32_t unused = 0u;
            void* childNode = nullptr;  // +0x04
            void* parentNode = nullptr; // +0x08
        };
        FakeFlashEntry entry{0u, &flashNode, &rootNode};
        void* entryPtrs[1] = {&entry};

        alignas(16) uint8_t fakeWeapon[0xF8]{};
        void** beginPtr = &entryPtrs[0];
        void** endPtr = &entryPtrs[1];
        std::memcpy(fakeWeapon + 0xE8u, &beginPtr, sizeof(beginPtr));
        std::memcpy(fakeWeapon + 0xECu, &endPtr, sizeof(endPtr));

        float worldPos[3]{};
        EXPECT(bw::ExtractWeaponFlashActivePosition(fakeWeapon, worldPos));
        EXPECT(std::fabs(worldPos[0] - 12.0f) < 1e-4f);
        EXPECT(std::fabs(worldPos[1] - 34.0f) < 1e-4f);
        EXPECT(std::fabs(worldPos[2] - 5.0f) < 1e-4f);

        BwDx7DynamicLight muzzleL{};
        EXPECT(bw::BuildWeaponFlashDynamicLight(fakeWeapon, worldPos, muzzleL));
        EXPECT(muzzleL.type == bw::dx7_bridge::kDynamicLightTypePoint);
        EXPECT(muzzleL.radius > 5.0f && muzzleL.intensity > 1.0f);

        // Detached flash (parent == nullptr) must NOT emit a light.
        flashNode.parent = nullptr;
        EXPECT(!bw::ExtractWeaponFlashActivePosition(fakeWeapon, worldPos));

        // Config guards & MissionTracker requirement.
        bw::Config onlyDyn{};
        onlyDyn.cameraExpandLimits = false;
        onlyDyn.cameraFixZoomDrift = false;
        onlyDyn.cameraFastMultiplier = 1.0f;
        onlyDyn.activePause = false;
        onlyDyn.pathfinding.enabled = false;
        onlyDyn.controls.lootHighlight = false;
        onlyDyn.graphics.dynamicLights = true;
        EXPECT(bw::NeedsMissionTracker(onlyDyn));

        onlyDyn.graphics.dynamicLights = false;
        EXPECT(!bw::NeedsMissionTracker(onlyDyn));
        EXPECT(!bw::InstallDynamicLightsPatch(onlyDyn));
    }
}

void TestLootHighlightLogic() {
    // 1. Slot VA decoders (valid RU/EN bytes + negative edge cases).
    {
        const uint8_t ruObj[8] = {0x83u, 0xECu, 0x18u, 0xA1u, 0x50u, 0x5Au, 0x87u, 0x00u};
        const uint8_t enObj[8] = {0x83u, 0xECu, 0x18u, 0xA1u, 0x60u, 0x5Au, 0x87u, 0x00u};
        const uint8_t zeroObj[8] = {0x83u, 0xECu, 0x18u, 0xA1u, 0x00u, 0x00u, 0x00u, 0x00u};
        const auto decRuObj = bw::sig::DecodeObjectLibrarySlotVa(ruObj, sizeof(ruObj));
        const auto decEnObj = bw::sig::DecodeObjectLibrarySlotVa(enObj, sizeof(enObj));
        EXPECT(decRuObj.has_value() && *decRuObj == 0x00875A50u);
        EXPECT(decEnObj.has_value() && *decEnObj == 0x00875A60u);
        EXPECT(!bw::sig::DecodeObjectLibrarySlotVa(nullptr, 8u).has_value());
        EXPECT(!bw::sig::DecodeObjectLibrarySlotVa(ruObj, 7u).has_value());
        EXPECT(!bw::sig::DecodeObjectLibrarySlotVa(zeroObj, sizeof(zeroObj)).has_value());

        const uint8_t ruPl[6] = {0x8Bu, 0x0Du, 0x74u, 0x5Au, 0x87u, 0x00u};
        const uint8_t enPl[6] = {0x8Bu, 0x0Du, 0x84u, 0x5Au, 0x87u, 0x00u};
        const uint8_t zeroPl[6] = {0x8Bu, 0x0Du, 0x00u, 0x00u, 0x00u, 0x00u};
        const auto decRuPl = bw::sig::DecodePlayerLibrarySlotVa(ruPl, sizeof(ruPl));
        const auto decEnPl = bw::sig::DecodePlayerLibrarySlotVa(enPl, sizeof(enPl));
        EXPECT(decRuPl.has_value() && *decRuPl == 0x00875A74u);
        EXPECT(decEnPl.has_value() && *decEnPl == 0x00875A84u);
        EXPECT(!bw::sig::DecodePlayerLibrarySlotVa(nullptr, 6u).has_value());
        EXPECT(!bw::sig::DecodePlayerLibrarySlotVa(ruPl, 5u).has_value());
        EXPECT(!bw::sig::DecodePlayerLibrarySlotVa(zeroPl, sizeof(zeroPl)).has_value());
    }

    // 2. Runtime gating predicate (ShouldCollectLootMarkers).
    {
        bw::LootHighlightGateContext ok{};
        ok.sceneMode = bw::dx7_bridge::SceneMode::Mission;
        ok.featureEnabled = true;
        ok.windowForeground = true;
        ok.hasMission = true;
        ok.missionHotkeyAllowed = true;
        ok.highlightKeyHeld = true;
        EXPECT(bw::ShouldCollectLootMarkers(ok));

        auto c = ok; c.sceneMode = bw::dx7_bridge::SceneMode::Unknown; EXPECT(!bw::ShouldCollectLootMarkers(c));
        c = ok; c.sceneMode = bw::dx7_bridge::SceneMode::Start;        EXPECT(!bw::ShouldCollectLootMarkers(c));
        c = ok; c.sceneMode = bw::dx7_bridge::SceneMode::Bunker;       EXPECT(!bw::ShouldCollectLootMarkers(c));
        c = ok; c.featureEnabled = false;                              EXPECT(!bw::ShouldCollectLootMarkers(c));
        c = ok; c.windowForeground = false;                            EXPECT(!bw::ShouldCollectLootMarkers(c));
        c = ok; c.hasMission = false;                                  EXPECT(!bw::ShouldCollectLootMarkers(c));
        c = ok; c.missionHotkeyAllowed = false;                        EXPECT(!bw::ShouldCollectLootMarkers(c));
        c = ok; c.highlightKeyHeld = false;                            EXPECT(!bw::ShouldCollectLootMarkers(c));
    }

    // Helper structs modeling retail Player, PlayerLibrary, MSVC6 std::list, LootObject, ObjectLibrary.
    struct FakePlayer {
        alignas(8) uint8_t bytes[0x60]{};
        void SetLocalFlag(uint32_t flag) {
            std::memcpy(bytes + bw::kPlayerIsLocalFlagOffset, &flag, sizeof(flag));
        }
    };

    struct FakePlayerLibrary {
        alignas(8) uint8_t bytes[0x40]{};
        void SetCachedLocal(const void* ptr) {
            std::memcpy(bytes + bw::kPlayerLibraryCachedLocalOffset, &ptr, sizeof(ptr));
        }
        void SetVectorRaw(uintptr_t beginAddr, uintptr_t endAddr) {
            std::memcpy(bytes + bw::kPlayerLibraryVecBeginOffset, &beginAddr, sizeof(beginAddr));
            std::memcpy(bytes + bw::kPlayerLibraryVecEndOffset, &endAddr, sizeof(endAddr));
        }
        void SetPlayers(const std::vector<const void*>& vec) {
            const uintptr_t b = vec.empty() ? 0u : reinterpret_cast<uintptr_t>(vec.data());
            const uintptr_t e = b + vec.size() * sizeof(const void*);
            SetVectorRaw(b, e);
        }
    };

    struct SyntheticList {
        bw::RetailVisibilityNode sentinel{};
        std::vector<bw::RetailVisibilityNode> nodes;
        bw::RetailVisibilityList header{};

        void Build(const std::vector<const void*>& values) {
            nodes.clear();
            nodes.resize(values.size());
            if (values.empty()) {
                sentinel.next = &sentinel;
                sentinel.prev = &sentinel;
                sentinel.value = nullptr;
            } else {
                for (size_t i = 0; i < values.size(); ++i) {
                    nodes[i].value = values[i];
                    nodes[i].prev = (i == 0) ? &sentinel : &nodes[i - 1];
                    nodes[i].next = (i + 1 == values.size()) ? &sentinel : &nodes[i + 1];
                }
                sentinel.next = &nodes.front();
                sentinel.prev = &nodes.back();
                sentinel.value = nullptr;
            }
            header.head = &sentinel;
            header.size = static_cast<uint32_t>(values.size());
        }
    };

    struct FakeLootObj {
        alignas(8) uint8_t bytes[0x1D0]{};
        SyntheticList visList;
        SyntheticList exclList;
        std::vector<const void*> crateItems;
        uint32_t dummyPayload = 0x12345678u;

        void InitValid(
            uint32_t typeId,
            float x,
            float y,
            float z,
            const void* localPlayer
        ) {
            std::memset(bytes, 0, sizeof(bytes));
            std::memcpy(bytes + bw::kLootObjTypeIdOffset, &typeId, sizeof(typeId));
            std::memcpy(bytes + bw::kLootObjPosXOffset, &x, sizeof(x));
            std::memcpy(bytes + bw::kLootObjPosYOffset, &y, sizeof(y));
            std::memcpy(bytes + bw::kLootObjPosZOffset, &z, sizeof(z));
            bytes[bw::kLootObjActiveFlagOffset] = 1u;
            bytes[bw::kLootObjVisibleFlagOffset] = 1u;

            visList.Build({localPlayer});
            exclList.Build({});
            SyncLists();

            if (typeId == bw::kLootObjTypeGroundItem) {
                const void* p = &dummyPayload;
                std::memcpy(bytes + bw::kLootObjItemPayloadOffset, &p, sizeof(p));
            } else if (typeId == bw::kLootObjTypeSupplyCrate) {
                crateItems = {&dummyPayload};
                SyncCrateItems();
            }
        }

        void SyncLists() {
            std::memcpy(bytes + bw::kLootObjVisibilityListOffset, &visList.header, sizeof(visList.header));
            std::memcpy(bytes + bw::kLootObjExclusionListOffset, &exclList.header, sizeof(exclList.header));
        }

        void SyncCrateItems() {
            const uintptr_t b = crateItems.empty() ? 0u : reinterpret_cast<uintptr_t>(crateItems.data());
            const uintptr_t e = b + crateItems.size() * sizeof(const void*);
            std::memcpy(bytes + bw::kLootObjCrateItemsBeginOffset, &b, sizeof(b));
            std::memcpy(bytes + bw::kLootObjCrateItemsEndOffset, &e, sizeof(e));
        }
    };

    struct FakeObjectLibrary {
        alignas(8) uint8_t bytes[0x90]{};
        void SetVectorRaw(uintptr_t beginAddr, uintptr_t endAddr) {
            std::memcpy(bytes + bw::kObjectLibraryVecBeginOffset, &beginAddr, sizeof(beginAddr));
            std::memcpy(bytes + bw::kObjectLibraryVecEndOffset, &endAddr, sizeof(endAddr));
        }
        void SetObjects(const std::vector<const void*>& vec) {
            const uintptr_t b = vec.empty() ? 0u : reinterpret_cast<uintptr_t>(vec.data());
            const uintptr_t e = b + vec.size() * sizeof(const void*);
            SetVectorRaw(b, e);
        }
    };

    FakePlayer localPl{};
    localPl.SetLocalFlag(1u);
    FakePlayer aiPl1{};
    aiPl1.SetLocalFlag(0u);
    FakePlayer aiPl2{};
    aiPl2.SetLocalFlag(2u);
    FakePlayer extraLocalPl{};
    extraLocalPl.SetLocalFlag(1u);

    // 3. ResolveLocalPlayer tests (unique, cached match/null/mismatch, ambiguous, none, invalid vector).
    {
        FakePlayerLibrary plLib{};
        std::vector<const void*> plVec = {&aiPl1, &localPl, &aiPl2};
        plLib.SetPlayers(plVec);
        plLib.SetCachedLocal(nullptr);
        EXPECT(bw::ResolveLocalPlayer(&plLib) == &localPl);

        plLib.SetCachedLocal(&localPl);
        EXPECT(bw::ResolveLocalPlayer(&plLib) == &localPl);

        // Mismatched cached pointer -> fail closed.
        plLib.SetCachedLocal(&aiPl1);
        EXPECT(bw::ResolveLocalPlayer(&plLib) == nullptr);

        // Ambiguous (>1 local players) -> fail closed.
        std::vector<const void*> ambigVec = {&localPl, &extraLocalPl};
        plLib.SetPlayers(ambigVec);
        plLib.SetCachedLocal(nullptr);
        EXPECT(bw::ResolveLocalPlayer(&plLib) == nullptr);

        // Zero local players -> fail closed.
        std::vector<const void*> noLocalVec = {&aiPl1, &aiPl2};
        plLib.SetPlayers(noLocalVec);
        EXPECT(bw::ResolveLocalPlayer(&plLib) == nullptr);

        // Null / empty / unaligned / oversized (>64) vectors -> fail closed.
        EXPECT(bw::ResolveLocalPlayer(nullptr) == nullptr);
        plLib.SetVectorRaw(0u, 0u);
        EXPECT(bw::ResolveLocalPlayer(&plLib) == nullptr);
        plLib.SetVectorRaw(0x1001u, 0x1005u);
        EXPECT(bw::ResolveLocalPlayer(&plLib) == nullptr);
        std::vector<const void*> hugePl(65u, &aiPl1);
        hugePl[0] = &localPl;
        plLib.SetPlayers(hugePl);
        EXPECT(bw::ResolveLocalPlayer(&plLib) == nullptr);
    }

    // 4. Visibility list verification (valid, empty, null, size mismatch, bad backlink, cyclic, oversized).
    {
        SyntheticList list{};
        bool found = false;

        list.Build({});
        EXPECT(bw::ValidateAndSearchVisibilityList(&list.header, &localPl, found) && !found);
        EXPECT(!bw::VisibilityListContains(&list.header, &localPl));

        list.Build({&aiPl1, &localPl, &aiPl2});
        EXPECT(bw::ValidateAndSearchVisibilityList(&list.header, &localPl, found) && found);
        EXPECT(bw::VisibilityListContains(&list.header, &localPl));
        EXPECT(bw::ValidateAndSearchVisibilityList(&list.header, &extraLocalPl, found) && !found);

        // Null list / null head / null needle fail closed.
        EXPECT(!bw::ValidateAndSearchVisibilityList(nullptr, &localPl, found));
        bw::RetailVisibilityList nullHead{nullptr, 0u};
        EXPECT(!bw::ValidateAndSearchVisibilityList(&nullHead, &localPl, found));
        EXPECT(!bw::ValidateAndSearchVisibilityList(&list.header, nullptr, found));

        // Corrupt size (too small or too large).
        bw::RetailVisibilityList badSizeSmall = list.header;
        badSizeSmall.size = 2u;
        EXPECT(!bw::ValidateAndSearchVisibilityList(&badSizeSmall, &localPl, found));
        bw::RetailVisibilityList badSizeLarge = list.header;
        badSizeLarge.size = 4u;
        EXPECT(!bw::ValidateAndSearchVisibilityList(&badSizeLarge, &localPl, found));

        // Oversized (> 256) fails closed immediately.
        bw::RetailVisibilityList hugeSize = list.header;
        hugeSize.size = bw::kMaxVisibilityListNodes + 1u;
        EXPECT(!bw::ValidateAndSearchVisibilityList(&hugeSize, &localPl, found));

        // Broken backlink fails closed even if needle appeared earlier in the list.
        SyntheticList badBacklink{};
        badBacklink.Build({&localPl, &aiPl1});
        badBacklink.nodes[1].prev = &badBacklink.sentinel; // corrupt prev!
        EXPECT(!bw::ValidateAndSearchVisibilityList(&badBacklink.header, &localPl, found));
        EXPECT(!bw::VisibilityListContains(&badBacklink.header, &localPl));

        // Self-cycle fails closed with bounded loop (no infinite hang).
        SyntheticList selfCycle{};
        selfCycle.Build({&localPl, &aiPl1});
        selfCycle.nodes[1].next = &selfCycle.nodes[1];
        EXPECT(!bw::ValidateAndSearchVisibilityList(&selfCycle.header, &localPl, found));

        // Mutual 2-node cycle fails closed.
        SyntheticList mutualCycle{};
        mutualCycle.Build({&localPl, &aiPl1});
        mutualCycle.nodes[1].next = &mutualCycle.nodes[0];
        EXPECT(!bw::ValidateAndSearchVisibilityList(&mutualCycle.header, &localPl, found));

        // Null payload node fails closed even when needle appears on an earlier node.
        SyntheticList nullNodeAfterMatch{};
        nullNodeAfterMatch.Build({&localPl, nullptr});
        found = true;
        EXPECT(!bw::ValidateAndSearchVisibilityList(&nullNodeAfterMatch.header, &localPl, found));
        EXPECT(!found);
        EXPECT(!bw::VisibilityListContains(&nullNodeAfterMatch.header, &localPl));

        SyntheticList singleNullNode{};
        singleNullNode.Build({nullptr});
        EXPECT(!bw::ValidateAndSearchVisibilityList(&singleNullNode.header, &localPl, found));
    }

    // 5. Full synthetic loot filtering matrix.
    {
        FakePlayerLibrary plLib{};
        std::vector<const void*> plVec = {&aiPl1, &localPl};
        plLib.SetPlayers(plVec);
        plLib.SetCachedLocal(&localPl);

        // Accepted #1: non-empty 0x0B supply crate (exclusion list has only aiPl1, not localPl).
        FakeLootObj validCrate{};
        validCrate.InitValid(bw::kLootObjTypeSupplyCrate, 10.0f, 20.0f, 3.0f, &localPl);
        validCrate.exclList.Build({&aiPl1});
        validCrate.SyncLists();

        // Accepted #2: valid 0x05 ground item with non-null payload.
        FakeLootObj validItem{};
        validItem.InitValid(bw::kLootObjTypeGroundItem, -5.0f, 42.5f, 1.0f, &localPl);

        // Rejected: empty 0x0B crate (begin == end == 0, and non-null begin == end).
        FakeLootObj emptyCrateZero{};
        emptyCrateZero.InitValid(bw::kLootObjTypeSupplyCrate, 1.0f, 2.0f, 3.0f, &localPl);
        emptyCrateZero.crateItems.clear();
        emptyCrateZero.SyncCrateItems();

        FakeLootObj emptyCrateEqual{};
        emptyCrateEqual.InitValid(bw::kLootObjTypeSupplyCrate, 1.0f, 2.0f, 3.0f, &localPl);
        const uintptr_t eqAddr = reinterpret_cast<uintptr_t>(&emptyCrateEqual.dummyPayload);
        std::memcpy(emptyCrateEqual.bytes + bw::kLootObjCrateItemsBeginOffset, &eqAddr, sizeof(eqAddr));
        std::memcpy(emptyCrateEqual.bytes + bw::kLootObjCrateItemsEndOffset, &eqAddr, sizeof(eqAddr));

        // Rejected: null-payload 0x05 ground item.
        FakeLootObj nullPayloadItem{};
        nullPayloadItem.InitValid(bw::kLootObjTypeGroundItem, 1.0f, 2.0f, 3.0f, &localPl);
        const void* nullPtr = nullptr;
        std::memcpy(nullPayloadItem.bytes + bw::kLootObjItemPayloadOffset, &nullPtr, sizeof(nullPtr));

        // Rejected: ALL mines and bombs (0x0A, 0x0C, 0x10, 0x11) even with valid FoW + payload + crate items!
        auto initExplosive = [&](FakeLootObj& obj, uint32_t typeId) {
            obj.InitValid(typeId, 50.0f, 60.0f, 2.0f, &localPl);
            const void* p = &obj.dummyPayload;
            std::memcpy(obj.bytes + bw::kLootObjItemPayloadOffset, &p, sizeof(p));
            obj.crateItems = {p};
            obj.SyncCrateItems();
        };
        FakeLootObj mine{};            initExplosive(mine, bw::kLootObjTypeMine);
        FakeLootObj timeBomb{};        initExplosive(timeBomb, bw::kLootObjTypeTimeBomb);
        FakeLootObj followMine{};      initExplosive(followMine, bw::kLootObjTypeFollowMine);
        FakeLootObj followMineDecoy{}; initExplosive(followMineDecoy, bw::kLootObjTypeFollowMineDecoy);
        FakeLootObj randomUnit{};      initExplosive(randomUnit, 0x04u);

        // Rejected: hidden FoW (localPlayer absent, empty vis list, +0xB4 == 0, +0xB5 == 0).
        FakeLootObj fowOtherPlayer{};
        fowOtherPlayer.InitValid(bw::kLootObjTypeSupplyCrate, 7.0f, 8.0f, 9.0f, &aiPl1);

        FakeLootObj fowEmptyList{};
        fowEmptyList.InitValid(bw::kLootObjTypeGroundItem, 7.0f, 8.0f, 9.0f, &localPl);
        fowEmptyList.visList.Build({});
        fowEmptyList.SyncLists();

        FakeLootObj inactiveObj{};
        inactiveObj.InitValid(bw::kLootObjTypeSupplyCrate, 7.0f, 8.0f, 9.0f, &localPl);
        inactiveObj.bytes[bw::kLootObjActiveFlagOffset] = 0u;

        FakeLootObj invisibleObj{};
        invisibleObj.InitValid(bw::kLootObjTypeGroundItem, 7.0f, 8.0f, 9.0f, &localPl);
        invisibleObj.bytes[bw::kLootObjVisibleFlagOffset] = 0u;

        // Rejected: exclusion list contains localPlayer.
        FakeLootObj excludedObj{};
        excludedObj.InitValid(bw::kLootObjTypeSupplyCrate, 11.0f, 12.0f, 13.0f, &localPl);
        excludedObj.exclList.Build({&aiPl1, &localPl});
        excludedObj.SyncLists();

        // Rejected: corrupt/cyclic +0xE8 visibility list & corrupt/null +0x190 exclusion list.
        FakeLootObj corruptVisObj{};
        corruptVisObj.InitValid(bw::kLootObjTypeSupplyCrate, 14.0f, 15.0f, 16.0f, &localPl);
        corruptVisObj.visList.nodes[0].next = &corruptVisObj.visList.nodes[0]; // self-cycle!

        FakeLootObj corruptExclObj{};
        corruptExclObj.InitValid(bw::kLootObjTypeGroundItem, 14.0f, 15.0f, 16.0f, &localPl);
        corruptExclObj.exclList.header.head = nullptr; // null sentinel fails closed!
        corruptExclObj.SyncLists();

        // Rejected: non-finite world position.
        FakeLootObj nanPosObj{};
        nanPosObj.InitValid(bw::kLootObjTypeGroundItem, std::numeric_limits<float>::quiet_NaN(), 2.0f, 3.0f, &localPl);

        // Rejected: null payload node in FoW visibility list or exclusion list.
        FakeLootObj nullNodeVisCrate{};
        nullNodeVisCrate.InitValid(bw::kLootObjTypeSupplyCrate, 15.0f, 16.0f, 17.0f, &localPl);
        nullNodeVisCrate.visList.Build({&localPl, nullptr});
        nullNodeVisCrate.SyncLists();

        FakeLootObj nullNodeExclItem{};
        nullNodeExclItem.InitValid(bw::kLootObjTypeGroundItem, 15.0f, 16.0f, 17.0f, &localPl);
        nullNodeExclItem.exclList.Build({&aiPl1, nullptr});
        nullNodeExclItem.SyncLists();

        // Rejected: unaligned crateBegin on CY2KKIBox [+0x1B0, +0x1B4) even with pointer-multiple span.
        FakeLootObj unalignedCrate{};
        unalignedCrate.InitValid(bw::kLootObjTypeSupplyCrate, 18.0f, 19.0f, 20.0f, &localPl);
        alignas(void*) uint8_t unalignedCrateBuf[sizeof(void*) * 2u]{};
        const uintptr_t unalignedBegin = reinterpret_cast<uintptr_t>(unalignedCrateBuf) + 1u;
        const uintptr_t unalignedEnd = unalignedBegin + sizeof(void*);
        std::memcpy(unalignedCrate.bytes + bw::kLootObjCrateItemsBeginOffset, &unalignedBegin, sizeof(unalignedBegin));
        std::memcpy(unalignedCrate.bytes + bw::kLootObjCrateItemsEndOffset, &unalignedEnd, sizeof(unalignedEnd));

        std::vector<const void*> allObjs = {
            nullptr,
            &emptyCrateZero,
            &emptyCrateEqual,
            &nullPayloadItem,
            &mine,
            &timeBomb,
            &followMine,
            &followMineDecoy,
            &randomUnit,
            &fowOtherPlayer,
            &fowEmptyList,
            &inactiveObj,
            &invisibleObj,
            &excludedObj,
            &corruptVisObj,
            &corruptExclObj,
            &nanPosObj,
            &nullNodeVisCrate,
            &nullNodeExclItem,
            &unalignedCrate,
            &validCrate,
            &validItem,
        };

        FakeObjectLibrary objLib{};
        objLib.SetObjects(allObjs);

        BwDx7LootMarker out[16]{};
        const uint32_t count = bw::CollectVisibleLootMarkers(&objLib, &plLib, out, 16u);
        EXPECT(count == 2u);
        if (count == 2u) {
            EXPECT(out[0].kind == bw::dx7_bridge::kLootMarkerKindCrate);
            EXPECT(std::fabs(out[0].pos[0] - 10.0f) < 1e-5f);
            EXPECT(std::fabs(out[0].pos[1] - 20.0f) < 1e-5f);
            EXPECT(std::fabs(out[0].pos[2] - (3.0f + bw::kLootMarkerCrateZLift)) < 1e-5f);

            EXPECT(out[1].kind == bw::dx7_bridge::kLootMarkerKindItem);
            EXPECT(std::fabs(out[1].pos[0] - (-5.0f)) < 1e-5f);
            EXPECT(std::fabs(out[1].pos[1] - 42.5f) < 1e-5f);
            EXPECT(std::fabs(out[1].pos[2] - (1.0f + bw::kLootMarkerItemZLift)) < 1e-5f);
        }

        // Ambiguous PlayerLibrary -> returns 0 even when valid loot exists.
        std::vector<const void*> ambigPlayers = {&localPl, &extraLocalPl};
        plLib.SetPlayers(ambigPlayers);
        plLib.SetCachedLocal(nullptr);
        EXPECT(bw::CollectVisibleLootMarkers(&objLib, &plLib, out, 16u) == 0u);

        // Restore valid PlayerLibrary and verify max marker cap (300 objects -> capped at 256).
        plLib.SetPlayers(plVec);
        plLib.SetCachedLocal(&localPl);

        std::vector<const void*> manyCrates(300u, &validCrate);
        objLib.SetObjects(manyCrates);
        BwDx7LootMarker cappedOut[300]{};
        EXPECT(bw::CollectVisibleLootMarkers(&objLib, &plLib, cappedOut, 300u) ==
               bw::dx7_bridge::kMaxSubmittedLootMarkers);
        // Smaller caller cap is also honored.
        EXPECT(bw::CollectVisibleLootMarkers(&objLib, &plLib, cappedOut, 5u) == 5u);
    }

    // 6. NeedsMissionTracker & config toggle guards.
    {
        bw::Config onlyLoot{};
        onlyLoot.cameraExpandLimits = false;
        onlyLoot.cameraFixZoomDrift = false;
        onlyLoot.cameraFastMultiplier = 1.0f;
        onlyLoot.activePause = false;
        onlyLoot.pathfinding.enabled = false;
        onlyLoot.graphics.dynamicLights = false;
        onlyLoot.controls.lootHighlight = true;
        EXPECT(bw::NeedsMissionTracker(onlyLoot));

        onlyLoot.controls.lootHighlight = false;
        EXPECT(!bw::NeedsMissionTracker(onlyLoot));
        EXPECT(!bw::InstallLootHighlightPatch(onlyLoot));

        bw::Config disabledAll = onlyLoot;
        disabledAll.enabled = false;
        disabledAll.controls.lootHighlight = true;
        EXPECT(!bw::InstallLootHighlightPatch(disabledAll));
    }
}

void TestInputGuardLogic() {
    // 1. EditFocusTracker lifecycle: idempotent Gain, multiple edits, Loss, Destroy-while-focused, Reset.
    bw::EditFocusTracker tracker;
    EXPECT(!tracker.HasFocusedEdit());
    EXPECT(tracker.FocusedCount() == 0u);

    tracker.OnGain(0u); // null ID ignored
    EXPECT(!tracker.HasFocusedEdit());
    EXPECT(tracker.FocusedCount() == 0u);

    const uintptr_t editA = 0x1000A000u;
    const uintptr_t editB = 0x2000B000u;
    const uintptr_t editUnknown = 0x3000C000u;

    tracker.OnGain(editA);
    EXPECT(tracker.HasFocusedEdit());
    EXPECT(tracker.FocusedCount() == 1u);

    // Repeated Gain on same edit is idempotent.
    tracker.OnGain(editA);
    EXPECT(tracker.HasFocusedEdit());
    EXPECT(tracker.FocusedCount() == 1u);

    // Multiple focused edits tracked independently.
    tracker.OnGain(editB);
    EXPECT(tracker.HasFocusedEdit());
    EXPECT(tracker.FocusedCount() == 2u);

    // Losing unknown ID is a safe no-op.
    tracker.OnLoss(editUnknown);
    EXPECT(tracker.FocusedCount() == 2u);

    // Losing editA keeps editB focused.
    tracker.OnLoss(editA);
    EXPECT(tracker.HasFocusedEdit());
    EXPECT(tracker.FocusedCount() == 1u);

    // Destroying editB while focused clears focus cleanly without dereferencing.
    tracker.OnDestroy(editB);
    EXPECT(!tracker.HasFocusedEdit());
    EXPECT(tracker.FocusedCount() == 0u);

    // Reset clears all tracked instances.
    tracker.OnGain(editA);
    tracker.OnGain(editB);
    EXPECT(tracker.FocusedCount() == 2u);
    tracker.Reset();
    EXPECT(!tracker.HasFocusedEdit());
    EXPECT(tracker.FocusedCount() == 0u);

    // 1b. Reentrant FocusGain -> nested FocusLoss / Destructor ordering:
    //     OnGain runs BEFORE invoking original callback so nested OnLoss / OnDestroy wins cleanly.
    {
        auto simulateFocusGain = [&](uintptr_t id, auto&& origCallback) {
            tracker.OnGain(id);
            origCallback(id);
        };

        // Nested FocusLoss inside FocusGain callback leaves tracker unfocused.
        simulateFocusGain(editA, [&](uintptr_t id) {
            EXPECT(tracker.HasFocusedEdit());
            tracker.OnLoss(id);
        });
        EXPECT(!tracker.HasFocusedEdit());
        EXPECT(tracker.FocusedCount() == 0u);

        // Nested Destructor inside FocusGain callback leaves tracker unfocused.
        simulateFocusGain(editA, [&](uintptr_t id) {
            EXPECT(tracker.HasFocusedEdit());
            tracker.OnDestroy(id);
        });
        EXPECT(!tracker.HasFocusedEdit());
        EXPECT(tracker.FocusedCount() == 0u);

        // With another edit already focused, nested gain -> loss only removes the reentrant edit.
        tracker.OnGain(editB);
        simulateFocusGain(editA, [&](uintptr_t id) {
            EXPECT(tracker.FocusedCount() == 2u);
            tracker.OnLoss(id);
        });
        EXPECT(tracker.HasFocusedEdit());
        EXPECT(tracker.FocusedCount() == 1u);
        tracker.Reset();
    }

    // 2. Shared Mission/Modal/CEdit hotkey guard predicate.
    bw::MissionHotkeyGuardContext ok{};
    ok.hasActiveMission = true;
    ok.missionInputAllowed = true;
    ok.modalUiOpen = false;
    ok.anyEditFocused = false;
    EXPECT(bw::ShouldAllowMissionHotkey(ok));

    auto blocked = ok; blocked.hasActiveMission = false; EXPECT(!bw::ShouldAllowMissionHotkey(blocked));
    blocked = ok; blocked.missionInputAllowed = false; EXPECT(!bw::ShouldAllowMissionHotkey(blocked));
    blocked = ok; blocked.modalUiOpen = true; EXPECT(!bw::ShouldAllowMissionHotkey(blocked));
    blocked = ok; blocked.anyEditFocused = true; EXPECT(!bw::ShouldAllowMissionHotkey(blocked));

    // Disabled config guard.
    bw::Config disabledCfg{};
    disabledCfg.enabled = false;
    EXPECT(!bw::InstallInputGuardPatch(disabledCfg));
}

void TestModernControlsLogic() {
    // 1. Keymap table VA decoder & cross-check.
    {
        const uint8_t getDef[6] = {0xB8u, 0x20u, 0x58u, 0x86u, 0x00u, 0xC3u};
        const uint8_t loadTbl[6] = {0xBFu, 0x20u, 0x58u, 0x86u, 0x00u, 0x8Bu};
        const auto decoded = bw::DecodeAndCrossCheckKeymapTableVa(getDef, sizeof(getDef), loadTbl, sizeof(loadTbl));
        EXPECT(decoded.has_value() && *decoded == 0x00865820u);

        // Mismatch must fail.
        uint8_t badLoadTbl[6] = {0xBFu, 0x30u, 0x58u, 0x86u, 0x00u, 0x8Bu};
        EXPECT(!bw::DecodeAndCrossCheckKeymapTableVa(getDef, sizeof(getDef), badLoadTbl, sizeof(badLoadTbl)).has_value());

        // Wrong opcode / null / truncated / zero VA must fail.
        uint8_t badOp[6] = {0xB9u, 0x20u, 0x58u, 0x86u, 0x00u, 0xC3u};
        EXPECT(!bw::DecodeAndCrossCheckKeymapTableVa(badOp, sizeof(badOp), loadTbl, sizeof(loadTbl)).has_value());
        EXPECT(!bw::DecodeAndCrossCheckKeymapTableVa(nullptr, 6, loadTbl, 6).has_value());
        EXPECT(!bw::DecodeAndCrossCheckKeymapTableVa(getDef, 4, loadTbl, 6).has_value());
        const uint8_t zeroGetDef[5] = {0xB8u, 0x00u, 0x00u, 0x00u, 0x00u};
        const uint8_t zeroLoadTbl[5] = {0xBFu, 0x00u, 0x00u, 0x00u, 0x00u};
        EXPECT(!bw::DecodeAndCrossCheckKeymapTableVa(zeroGetDef, 5, zeroLoadTbl, 5).has_value());
    }

    // 2. Construct exact 67-entry retail classic default table & validate sentinel checker.
    const std::array<std::pair<const char*, bw::ActionKeyPair>, bw::kRetailActionKeyCount> kSyntheticSpec{{
        {"AK_PANLEFT",                 {0x00000067u, 0x67u, 0x24u}},
        {"AK_PANRIGHT",                {0x00000069u, 0x69u, 0x21u}},
        {"AK_TRUCKLEFT",               {0x00000064u, 0x64u, 0x25u}},
        {"AK_TRUCKRIGHT",              {0x00000066u, 0x66u, 0x27u}},
        {"AK_PEDESTALDOWN",            {0x00000061u, 0x61u, 0x23u}},
        {"AK_PEDESTALUP",              {0x00000063u, 0x63u, 0x22u}},
        {"AK_DOLLYIN",                 {0x00000068u, 0x68u, 0x26u}},
        {"AK_DOLLYOUT",                {0x00000062u, 0x62u, 0x28u}},
        {"AK_TILTDOWN",                {0x0000006Fu, 0x6Fu, bw::kKeyUnbound}},
        {"AK_TILTUP",                  {0x0000006Au, 0x6Au, bw::kKeyUnbound}},
        {"AK_POWUP",                   {0x0000006Du, 0x6Du, bw::kKeyUnbound}},
        {"AK_POWDOWN",                 {0x0000006Bu, 0x6Bu, bw::kKeyUnbound}},
        {"AK_FREELOOK",                {0x80000002u, 0x80000002u, 0x12u}},
        {"AK_CAMERA_DOWN",             {0x80000003u, 0x80000003u, bw::kKeyUnbound}},
        {"AK_CAMERA_UP",               {0x80000004u, 0x80000004u, bw::kKeyUnbound}},
        {"AK_FOLLOW_MODE",             {0x00000020u, 0x20u, bw::kKeyUnbound}},
        {"AK_SELECT",                  {0x80000000u, 0x80000000u, bw::kKeyUnbound}},
        {"AK_SELECTMODIFIER",          {0x00000011u, 0x11u, bw::kKeyUnbound}},
        {"AK_GROUP1",                  {0x0000040Au, 0x31u, bw::kKeyUnbound}},
        {"AK_GROUP2",                  {0x0000040Bu, 0x32u, bw::kKeyUnbound}},
        {"AK_GROUP3",                  {0x0000040Cu, 0x33u, bw::kKeyUnbound}},
        {"AK_GROUP4",                  {0x0000040Du, 0x34u, bw::kKeyUnbound}},
        {"AK_GROUP5",                  {0x0000040Eu, 0x35u, bw::kKeyUnbound}},
        {"AK_GROUP6",                  {0x0000040Fu, 0x36u, bw::kKeyUnbound}},
        {"AK_GROUP7",                  {0x00000410u, 0x37u, bw::kKeyUnbound}},
        {"AK_GROUP8",                  {0x00000411u, 0x38u, bw::kKeyUnbound}},
        {"AK_GROUP9",                  {0x00000412u, 0x39u, bw::kKeyUnbound}},
        {"AK_GROUP0",                  {0x00000413u, 0x30u, bw::kKeyUnbound}},
        {"AK_SELECT_CHAR",             {0x00000407u, 0x43u, bw::kKeyUnbound}},
        {"AK_SELECT_VEHICLE",          {0x00000408u, 0x56u, bw::kKeyUnbound}},
        {"AK_SELECT_ALL",              {0x00000409u, 0x42u, bw::kKeyUnbound}},
        {"AK_SELECT_NEXT",             {0x00000405u, 0x58u, bw::kKeyUnbound}},
        {"AK_SELECT_PREVIOUS",         {0x00000406u, 0x59u, bw::kKeyUnbound}},
        {"AK_ESCAPE",                  {0x0000001Bu, 0x1Bu, bw::kKeyUnbound}},
        {"AK_KEY_HELP",                {0x00000070u, 0x70u, bw::kKeyUnbound}},
        {"AK_MISSION_GOAL",            {0x00000071u, 0x71u, bw::kKeyUnbound}},
        {"AK_HELP_INTRODUCTION",       {0x00000072u, 0x72u, bw::kKeyUnbound}},
        {"AK_HELP_SPECIALSKILLS",      {0x00000073u, 0x73u, bw::kKeyUnbound}},
        {"AK_HELP_CONTEXTBUTTONS",     {0x00000074u, 0x74u, bw::kKeyUnbound}},
        {"AK_DIALOG_HISTORY",          {0x00000075u, 0x75u, bw::kKeyUnbound}},
        {"AK_MP_STATISTIC",            {0x00000076u, 0x76u, bw::kKeyUnbound}},
        {"AK_SAVE",                    {0x00000424u, 0x77u, bw::kKeyUnbound}},
        {"AK_LOAD",                    {0x00000425u, 0x78u, bw::kKeyUnbound}},
        {"AK_SCREENSHOT",              {0x0000007Bu, 0x7Bu, bw::kKeyUnbound}},
        {"AK_PAUSE",                   {0x00000419u, 0x50u, bw::kKeyUnbound}},
        {"AK_HINTS",                   {0x0000041Bu, 0x48u, bw::kKeyUnbound}},
        {"AK_TOGGLE_FORMATION",        {0x0000041Au, 0x4Au, bw::kKeyUnbound}},
        {"AK_CHAT",                    {0x0000000Du, 0x0Du, bw::kKeyUnbound}},
        {"AK_CONTEXT",                 {0x80000001u, 0x80000001u, bw::kKeyUnbound}},
        {"AK_COMMANDOSTACK",           {0x00000010u, 0x10u, bw::kKeyUnbound}},
        {"AK_THROW",                   {0x000003F1u, 0x09u, bw::kKeyUnbound}},
        {"AK_STOP",                    {0x000003E8u, 0x53u, bw::kKeyUnbound}},
        {"AK_LIEDOWN",                 {0x000003E9u, 0x44u, bw::kKeyUnbound}},
        {"AK_KNEEL",                   {0x000003EAu, 0x46u, bw::kKeyUnbound}},
        {"AK_STANDUP",                 {0x000003EBu, 0x47u, bw::kKeyUnbound}},
        {"AK_CHANGEKIMODE_PASSIVE",    {0x000003ECu, 0x51u, bw::kKeyUnbound}},
        {"AK_CHANGEKIMODE_DEFENSIVE",  {0x000003EDu, 0x57u, bw::kKeyUnbound}},
        {"AK_CHANGEKIMODE_AGGRESSIVE", {0x000003EEu, 0x45u, bw::kKeyUnbound}},
        {"AK_ALL_GET_OUT",             {0x000003EFu, 0x4Fu, bw::kKeyUnbound}},
        {"AK_LOOT",                    {0x000003F0u, 0x4Cu, bw::kKeyUnbound}},
        {"AK_ATTACK",                  {0x000003F2u, 0x41u, bw::kKeyUnbound}},
        {"AK_RELOAD",                  {0x000003F3u, 0x52u, bw::kKeyUnbound}},
        {"AK_MINIMAP_ZOOMIN",          {0x00000426u, 0xDBu, bw::kKeyUnbound}},
        {"AK_MINIMAP_ZOOMOUT",         {0x00000427u, 0xDDu, bw::kKeyUnbound}},
        {"AK_MINIMAP_ZOOMMAX",         {0x00000428u, 0xBAu, bw::kKeyUnbound}},
        {"AK_MINIMAP_ZOOMMIN",         {0x00000429u, 0xBBu, bw::kKeyUnbound}},
        {"AK_MINIMAP_SENDPING",        {0x0000042Au, 0x4Du, bw::kKeyUnbound}},
    }};

    std::array<bw::RetailActionKey, bw::kRetailActionKeyCount> retailTable{};
    std::array<bw::ActionKeyPair, bw::kRetailActionKeyCount> classicDefaults{};
    for (size_t i = 0; i < bw::kRetailActionKeyCount; ++i) {
        retailTable[i] = bw::RetailActionKey{
            kSyntheticSpec[i].second.actionId,
            kSyntheticSpec[i].first,
            kSyntheticSpec[i].second.primary,
            kSyntheticSpec[i].second.secondary
        };
        classicDefaults[i] = kSyntheticSpec[i].second;
    }

    EXPECT(bw::ValidateRetailActionTable(retailTable.data(), retailTable.size()));
    EXPECT(!bw::ValidateRetailActionTable(retailTable.data(), 66u));
    auto badTable = retailTable;
    badTable[50].name = "KEY_BAD";
    EXPECT(!bw::ValidateRetailActionTable(badTable.data(), badTable.size()));

    const auto modernDefaults = bw::BuildModernPresetDefaults(classicDefaults);
    size_t classicBound = 0;
    size_t modernBound = 0;
    EXPECT(bw::HasZeroKeyConflicts(classicDefaults, &classicBound) && classicBound == 76u);
    EXPECT(bw::HasZeroKeyConflicts(modernDefaults, &modernBound) && modernBound == 76u);

    auto buildBindingsFromPreset = [](const std::array<bw::ActionKeyPair, bw::kRetailActionKeyCount>& preset) {
        std::vector<bw::RuntimeBinding> out;
        for (const auto& entry : preset) {
            if (entry.primary != bw::kKeyUnbound) {
                out.push_back(bw::RuntimeBinding{entry.primary, entry.actionId, 1u, {}});
            }
            if (entry.secondary != bw::kKeyUnbound) {
                out.push_back(bw::RuntimeBinding{entry.secondary, entry.actionId, 0u, {}});
            }
        }
        return out;
    };

    // Exact replica of retail FillDefaults keymap loop (0x6C6CC3..0x6C6FBC).
    auto simulateRetailFillDefaults = [](std::vector<bw::RuntimeBinding>& bindings,
                                         const std::array<bw::ActionKeyPair, bw::kRetailActionKeyCount>& table) {
        for (const auto& entry : table) {
            size_t count = 0;
            for (const auto& b : bindings) {
                if (b.actionId == entry.actionId) ++count;
            }
            if (count >= 2u) {
                continue;
            }
            if (entry.primary != bw::kKeyUnbound) {
                const bool keyUsed = std::any_of(bindings.begin(), bindings.end(), [&](const bw::RuntimeBinding& b) {
                    return b.key == entry.primary;
                });
                if (!keyUsed) {
                    bindings.push_back(bw::RuntimeBinding{entry.primary, entry.actionId, count == 0u ? 1u : 0u, {}});
                    ++count;
                }
            }
            if (entry.secondary != bw::kKeyUnbound) {
                const bool keyUsed = std::any_of(bindings.begin(), bindings.end(), [&](const bw::RuntimeBinding& b) {
                    return b.key == entry.secondary;
                });
                if (!keyUsed) {
                    bindings.push_back(bw::RuntimeBinding{entry.secondary, entry.actionId, count == 0u ? 1u : 0u, {}});
                    ++count;
                }
            }
        }
    };

    auto countActionBinds = [](const std::vector<bw::RuntimeBinding>& bindings, uint32_t actionId) {
        size_t n = 0;
        for (const auto& b : bindings) {
            if (b.actionId == actionId) ++n;
        }
        return n;
    };

    auto findActionKey = [](const std::vector<bw::RuntimeBinding>& bindings, uint32_t actionId, bool wantPrimary) -> uint32_t {
        for (const auto& b : bindings) {
            if (b.actionId == actionId && ((b.primary != 0u) == wantPrimary)) {
                return b.key;
            }
        }
        return bw::kKeyUnbound;
    };

    // 3. Empty registry (NoOpEmpty) -> FillDefaults populates full modern preset cleanly.
    {
        std::vector<bw::RuntimeBinding> vec;
        bw::RuntimeBinding* begin = nullptr;
        bw::RuntimeBinding* end = nullptr;
        const auto res = bw::MigrateRuntimeBindingsInPlace(begin, end, bw::ControlPreset::Modern, classicDefaults, modernDefaults);
        EXPECT(res.status == bw::KeymapMigrationStatus::NoOpEmpty);
        EXPECT(!res.needsRetailFill);

        simulateRetailFillDefaults(vec, modernDefaults);
        EXPECT(vec.size() == 76u);
        EXPECT(findActionKey(vec, bw::kActionDollyIn, true) == 'W');
        EXPECT(findActionKey(vec, bw::kActionThrow, true) == VK_TAB);
        EXPECT(findActionKey(vec, bw::kActionFreelook, true) == bw::kMouseButtonMiddle);
        EXPECT(findActionKey(vec, bw::kActionFreelook, false) == bw::kKeyUnbound);
        EXPECT(findActionKey(vec, bw::kActionPause, true) == bw::kVkSpace);
        EXPECT(findActionKey(vec, bw::kActionPause, false) == bw::kVkPause);
        EXPECT(findActionKey(vec, bw::kActionFollowMode, true) == bw::kVkKeyP);
    }

    // 4. Classic -> Modern upgrade + Modern -> Classic reversible rollback with custom bind
    //    on one of the other 48 actions (AK_RELOAD = F10) AND trailing KEY_* garbage entries.
    {
        auto vec = buildBindingsFromPreset(classicDefaults);
        // Customize AK_RELOAD (one of the 48 untouched actions) to VK_F10 (0x79).
        for (auto& b : vec) {
            if (b.actionId == bw::kActionReload) {
                b.key = VK_F10;
            }
        }
        // Append two trailing non-AK_* KEY_* garbage entries (simulating vanilla's 106-iteration loop).
        vec.push_back(bw::RuntimeBinding{0x00000099u, 0x00010001u, 1u, {}});
        vec.push_back(bw::RuntimeBinding{0x0000009Au, 0x00010002u, 0u, {}});
        const size_t initialSize = vec.size(); // 76 + 2 = 78

        // 4a. Upgrade Classic -> Modern in-place (zero allocation).
        bw::RuntimeBinding* begin = vec.data();
        bw::RuntimeBinding* end = vec.data() + vec.size();
        const auto upRes = bw::MigrateRuntimeBindingsInPlace(
            begin, end, bw::ControlPreset::Modern, classicDefaults, modernDefaults);
        vec.resize(static_cast<size_t>(end - begin));

        EXPECT(upRes.status == bw::KeymapMigrationStatus::MigratedToModern);
        EXPECT(upRes.needsRetailFill);
        EXPECT(upRes.erasedEntries == 1u);
        EXPECT(upRes.updatedEntries == 22u);
        EXPECT(vec.size() == initialSize - 1u);

        // Verify modern keys, Alt freed, Pause/FollowMode updated, Tab preserved, custom AK_RELOAD preserved.
        EXPECT(findActionKey(vec, bw::kActionDollyIn, true) == 'W');
        EXPECT(findActionKey(vec, bw::kActionDollyIn, false) == VK_UP);
        EXPECT(findActionKey(vec, bw::kActionPanLeft, true) == 'Q');
        EXPECT(findActionKey(vec, bw::kActionPanLeft, false) == VK_NUMPAD7);
        EXPECT(findActionKey(vec, bw::kActionFreelook, true) == bw::kMouseButtonMiddle);
        EXPECT(findActionKey(vec, bw::kActionFreelook, false) == bw::kKeyUnbound);
        EXPECT(countActionBinds(vec, bw::kActionFreelook) == 1u);
        EXPECT(findActionKey(vec, bw::kActionPause, true) == bw::kVkSpace);
        EXPECT(findActionKey(vec, bw::kActionFollowMode, true) == bw::kVkKeyP);
        EXPECT(findActionKey(vec, bw::kActionThrow, true) == VK_TAB);
        EXPECT(findActionKey(vec, bw::kActionReload, true) == VK_F10);
        EXPECT(countActionBinds(vec, bw::kActionReload) == 1u);
        EXPECT(vec[vec.size() - 2u].actionId == 0x00010001u && vec[vec.size() - 2u].key == 0x99u);
        EXPECT(vec[vec.size() - 1u].actionId == 0x00010002u && vec[vec.size() - 1u].key == 0x9Au);

        // Simulated FillDefaults with masked table adds AK_PAUSE secondary (Pause) while
        // strictly preserving custom AK_RELOAD (no stray 'R') and keeping Alt freed.
        const auto maskedModern = bw::BuildTemporaryFillDefaultsTable(
            vec.data(), vec.data() + vec.size(), modernDefaults, upRes.needsRetailFill);
        simulateRetailFillDefaults(vec, maskedModern);
        EXPECT(countActionBinds(vec, bw::kActionReload) == 1u);
        EXPECT(findActionKey(vec, bw::kActionReload, true) == VK_F10);
        EXPECT(countActionBinds(vec, bw::kActionFreelook) == 1u);
        EXPECT(countActionBinds(vec, bw::kActionPause) == 2u);
        EXPECT(findActionKey(vec, bw::kActionPause, true) == bw::kVkSpace);
        EXPECT(findActionKey(vec, bw::kActionPause, false) == bw::kVkPause);

        // Idempotent second run on Modern -> AlreadyTarget.
        begin = vec.data();
        end = vec.data() + vec.size();
        const auto idempModern = bw::MigrateRuntimeBindingsInPlace(
            begin, end, bw::ControlPreset::Modern, classicDefaults, modernDefaults);
        EXPECT(idempModern.status == bw::KeymapMigrationStatus::AlreadyTarget);
        EXPECT(!idempModern.needsRetailFill);

        // 4b. Reversible rollback Modern -> Classic in-place + retail FillDefaults restoring Alt.
        begin = vec.data();
        end = vec.data() + vec.size();
        const auto downRes = bw::MigrateRuntimeBindingsInPlace(
            begin, end, bw::ControlPreset::Classic, classicDefaults, modernDefaults);
        vec.resize(static_cast<size_t>(end - begin));

        EXPECT(downRes.status == bw::KeymapMigrationStatus::MigratedToClassic);
        EXPECT(downRes.needsRetailFill);
        EXPECT(downRes.erasedEntries == 1u);
        EXPECT(downRes.updatedEntries == 22u);
        EXPECT(findActionKey(vec, bw::kActionDollyIn, true) == VK_NUMPAD8);
        EXPECT(findActionKey(vec, bw::kActionDollyIn, false) == VK_UP);
        EXPECT(findActionKey(vec, bw::kActionPanLeft, true) == VK_NUMPAD7);
        EXPECT(findActionKey(vec, bw::kActionPanLeft, false) == VK_HOME);
        EXPECT(findActionKey(vec, bw::kActionAttack, true) == 'A');
        EXPECT(findActionKey(vec, bw::kActionPause, true) == bw::kVkKeyP);
        EXPECT(findActionKey(vec, bw::kActionPause, false) == bw::kKeyUnbound);
        EXPECT(findActionKey(vec, bw::kActionFollowMode, true) == bw::kVkSpace);
        EXPECT(findActionKey(vec, bw::kActionFreelook, true) == bw::kMouseButtonMiddle);
        EXPECT(findActionKey(vec, bw::kActionFreelook, false) == bw::kKeyUnbound); // not yet filled

        // Retail FillDefaults with temporary masked table restores AK_FREELOOK secondary Alt (0x12)
        // while strictly preserving user's custom AK_RELOAD = F10 (no stray 'R')!
        const auto maskedClassic = bw::BuildTemporaryFillDefaultsTable(
            vec.data(), vec.data() + vec.size(), classicDefaults, downRes.needsRetailFill);
        simulateRetailFillDefaults(vec, maskedClassic);
        EXPECT(countActionBinds(vec, bw::kActionFreelook) == 2u);
        EXPECT(findActionKey(vec, bw::kActionFreelook, true) == bw::kMouseButtonMiddle);
        EXPECT(findActionKey(vec, bw::kActionFreelook, false) == bw::kVkAlt);
        EXPECT(countActionBinds(vec, bw::kActionReload) == 1u);
        EXPECT(findActionKey(vec, bw::kActionReload, true) == VK_F10);

        // Trailing KEY_* entries stayed intact across the full classic -> modern -> classic round-trip.
        bool foundGarbage1 = false;
        bool foundGarbage2 = false;
        for (const auto& b : vec) {
            if (b.actionId == 0x00010001u && b.key == 0x99u) foundGarbage1 = true;
            if (b.actionId == 0x00010002u && b.key == 0x9Au) foundGarbage2 = true;
        }
        EXPECT(foundGarbage1 && foundGarbage2);

        // Idempotent second run on Classic -> AlreadyTarget.
        begin = vec.data();
        end = vec.data() + vec.size();
        const auto idempClassic = bw::MigrateRuntimeBindingsInPlace(
            begin, end, bw::ControlPreset::Classic, classicDefaults, modernDefaults);
        EXPECT(idempClassic.status == bw::KeymapMigrationStatus::AlreadyTarget);
        EXPECT(!idempClassic.needsRetailFill);
    }

    // 5. User customization preservation (remapped action modified -> zero mutations, zero FillDefaults pollution).
    {
        auto vec = buildBindingsFromPreset(classicDefaults);
        for (auto& b : vec) {
            if (b.actionId == bw::kActionAttack) {
                b.key = VK_F11;
            }
        }
        const auto snapshot = vec;

        bw::RuntimeBinding* begin = vec.data();
        bw::RuntimeBinding* end = vec.data() + vec.size();
        const auto res = bw::MigrateRuntimeBindingsInPlace(
            begin, end, bw::ControlPreset::Modern, classicDefaults, modernDefaults);
        EXPECT(res.status == bw::KeymapMigrationStatus::PreservedCustom);
        EXPECT(!res.needsRetailFill);
        EXPECT(end == vec.data() + vec.size());
        EXPECT(std::memcmp(vec.data(), snapshot.data(), vec.size() * sizeof(bw::RuntimeBinding)) == 0);

        // Masked FillDefaults must NOT pollute classic actions with K/,/N/Z/T/U!
        const auto masked = bw::BuildTemporaryFillDefaultsTable(
            vec.data(), vec.data() + vec.size(), modernDefaults, res.needsRetailFill);
        simulateRetailFillDefaults(vec, masked);
        EXPECT(vec.size() == snapshot.size());
        EXPECT(countActionBinds(vec, bw::kActionSelectChar) == 1u);
        EXPECT(findActionKey(vec, bw::kActionSelectChar, true) == 'C');
    }

    // 6. Key-collision safety guard on the other 48 actions (both directions).
    {
        // Classic -> Modern collision: AK_RELOAD bound to 'W' (required by modern AK_DOLLYIN).
        auto vecClassic = buildBindingsFromPreset(classicDefaults);
        for (auto& b : vecClassic) {
            if (b.actionId == bw::kActionReload) {
                b.key = 'W';
            }
        }
        const auto snapClassic = vecClassic;
        bw::RuntimeBinding* b1 = vecClassic.data();
        bw::RuntimeBinding* e1 = vecClassic.data() + vecClassic.size();
        const auto r1 = bw::MigrateRuntimeBindingsInPlace(
            b1, e1, bw::ControlPreset::Modern, classicDefaults, modernDefaults);
        EXPECT(r1.status == bw::KeymapMigrationStatus::PreservedCustom);
        EXPECT(e1 == vecClassic.data() + vecClassic.size());
        EXPECT(std::memcmp(vecClassic.data(), snapClassic.data(), vecClassic.size() * sizeof(bw::RuntimeBinding)) == 0);

        // Modern -> Classic collision: AK_RELOAD bound to Alt (0x12, required by classic AK_FREELOOK).
        auto vecModern = buildBindingsFromPreset(modernDefaults);
        for (auto& b : vecModern) {
            if (b.actionId == bw::kActionReload) {
                b.key = bw::kVkAlt;
            }
        }
        const auto snapModern = vecModern;
        bw::RuntimeBinding* b2 = vecModern.data();
        bw::RuntimeBinding* e2 = vecModern.data() + vecModern.size();
        const auto r2 = bw::MigrateRuntimeBindingsInPlace(
            b2, e2, bw::ControlPreset::Classic, classicDefaults, modernDefaults);
        EXPECT(r2.status == bw::KeymapMigrationStatus::PreservedCustom);
        EXPECT(!r2.needsRetailFill);
        EXPECT(std::memcmp(vecModern.data(), snapModern.data(), vecModern.size() * sizeof(bw::RuntimeBinding)) == 0);
    }

    // 7. Disabled config guard.
    bw::Config disabledCfg{};
    disabledCfg.enabled = false;
    EXPECT(!bw::InstallModernControlsPatch(disabledCfg));
}

void TestMission5bVoiceLogic() {
    // 1. Bare filename and mixed-case matching.
    {
        std::string out = "stale";
        EXPECT(bw::TryBuildMission5bVoiceAlias("mis5b_Weingut_Dialog_A_008_fem.mp3", out));
        EXPECT(out == "mis5b_weingut_dialog_A_008 fem.mp3");

        EXPECT(bw::TryBuildMission5bVoiceAlias("MIS5B_WEINGUT_DIALOG_A_008_FEM.MP3", out));
        EXPECT(out == "mis5b_weingut_dialog_A_008 fem.mp3");

        EXPECT(bw::TryBuildMission5bVoiceAlias("Mis5B_weingut_DIALOG_a_008_FeM.Mp3", out));
        EXPECT(out == "mis5b_weingut_dialog_A_008 fem.mp3");
    }

    // 2. Preserved directory prefixes ('/', '\\', mixed separators, leading root separator).
    {
        std::string out;
        EXPECT(bw::TryBuildMission5bVoiceAlias("missions/mis5b/mis5b_Weingut_Dialog_A_008_fem.mp3", out));
        EXPECT(out == "missions/mis5b/mis5b_weingut_dialog_A_008 fem.mp3");

        EXPECT(bw::TryBuildMission5bVoiceAlias("missions\\mis5b\\MIS5B_Weingut_Dialog_A_008_FEM.mp3", out));
        EXPECT(out == "missions\\mis5b\\mis5b_weingut_dialog_A_008 fem.mp3");

        EXPECT(bw::TryBuildMission5bVoiceAlias("missions/mis5b\\mis5b_Weingut_Dialog_A_008_fem.mp3", out));
        EXPECT(out == "missions/mis5b\\mis5b_weingut_dialog_A_008 fem.mp3");

        EXPECT(bw::TryBuildMission5bVoiceAlias("/mis5b_Weingut_Dialog_A_008_fem.mp3", out));
        EXPECT(out == "/mis5b_weingut_dialog_A_008 fem.mp3");

        EXPECT(bw::TryBuildMission5bVoiceAlias("\\mis5b_Weingut_Dialog_A_008_fem.mp3", out));
        EXPECT(out == "\\mis5b_weingut_dialog_A_008 fem.mp3");
    }

    // 3. Explicit Mission 3 non-interference, already-spaced rejection, and unrelated/empty paths.
    {
        const char* const rejected[] = {
            "",
            "/",
            "\\",
            "mis3_sklaven_dialog_009.mp3",
            "missions/mis3/mis3_sklaven_dialog_009.mp3",
            "missions\\mis3\\MIS3_SKLAVEN_DIALOG_009.MP3",
            "mis5b_weingut_dialog_A_008 fem.mp3",
            "missions/mis5b/mis5b_weingut_dialog_A_008 fem.mp3",
            "mis5b_Weingut_Dialog_A_008_fem.mp3/",
            "mis5b_Weingut_Dialog_A_008_fem.mp3\\",
            "mis5b_Weingut_Dialog_A_008_fem.wav",
            "prefix_mis5b_Weingut_Dialog_A_008_fem.mp3",
            "mis5b_Weingut_Dialog_A_008_fem.mp3.bak",
            "sounds/InGame/explosion_house_1.wav",
        };
        for (const char* path : rejected) {
            std::string out = "sentinel";
            EXPECT(!bw::TryBuildMission5bVoiceAlias(path, out));
            EXPECT(out == "sentinel");
        }
    }

    // 4. Miss-only fallback orchestration: preserves self, returns retail pointer directly,
    //    records resolved alias, skips unrelated/Mission 3 paths, and blocks nested recursion.
    {
        struct MockResolveCtx {
            void* expectedSelf = nullptr;
            std::string matchPath;
            const char* returnPtr = nullptr;
            bool triggerRecursion = false;
            int calls = 0;
            int nestedHits = 0;
            bool selfMatched = true;
            std::vector<std::string> attempted;
        };

        auto mockLookup = [](void* self, const char* filename, void* rawCtx) -> const char* {
            auto* ctx = static_cast<MockResolveCtx*>(rawCtx);
            ++ctx->calls;
            if (self != ctx->expectedSelf) {
                ctx->selfMatched = false;
            }
            ctx->attempted.emplace_back(filename ? filename : "");

            if (ctx->triggerRecursion) {
                ctx->triggerRecursion = false;
                const char* nested = bw::TryMission5bVoiceFallback(
                    self,
                    "mis5b_Weingut_Dialog_A_008_fem.mp3",
                    +[](void*, const char*, void*) -> const char* { return "nested"; },
                    nullptr
                );
                if (nested != nullptr) {
                    ++ctx->nestedHits;
                }
            }

            if (filename && ctx->matchPath == filename) {
                return ctx->returnPtr;
            }
            return nullptr;
        };

        void* const fakeSelf = reinterpret_cast<void*>(0x10203040);
        const char* const fakeRetailBuf = "C:\\soa\\missions\\mis5b_weingut_dialog_A_008 fem.mp3";

        // 4a. Matching path hits alias and blocks recursion.
        {
            MockResolveCtx ctx{};
            ctx.expectedSelf = fakeSelf;
            ctx.matchPath = "missions\\mis5b\\mis5b_weingut_dialog_A_008 fem.mp3";
            ctx.returnPtr = fakeRetailBuf;
            ctx.triggerRecursion = true;

            std::string resolvedAlias;
            const char* res = bw::TryMission5bVoiceFallback(
                fakeSelf,
                "missions\\mis5b\\MIS5B_Weingut_Dialog_A_008_fem.mp3",
                mockLookup,
                &ctx,
                &resolvedAlias
            );
            EXPECT(res == fakeRetailBuf);
            EXPECT(resolvedAlias == ctx.matchPath);
            EXPECT(ctx.calls == 1);
            EXPECT(ctx.selfMatched);
            EXPECT(ctx.nestedHits == 0);
        }

        // 4b. Mission 3, unrelated, and null paths make zero retry lookups.
        {
            MockResolveCtx ctx{};
            ctx.expectedSelf = fakeSelf;
            EXPECT(bw::TryMission5bVoiceFallback(fakeSelf, "mis3_sklaven_dialog_009.mp3", mockLookup, &ctx) == nullptr);
            EXPECT(bw::TryMission5bVoiceFallback(fakeSelf, "missions/mis5b/other.mp3", mockLookup, &ctx) == nullptr);
            EXPECT(bw::TryMission5bVoiceFallback(fakeSelf, nullptr, mockLookup, &ctx) == nullptr);
            EXPECT(ctx.calls == 0);
        }

        // 4c. Alias lookup miss returns nullptr cleanly without touching resolvedAliasOut.
        {
            MockResolveCtx ctx{};
            ctx.expectedSelf = fakeSelf;
            ctx.matchPath = "never_matches";
            ctx.returnPtr = fakeRetailBuf;

            std::string resolvedAlias = "unchanged";
            const char* res = bw::TryMission5bVoiceFallback(
                fakeSelf,
                "mis5b_Weingut_Dialog_A_008_fem.mp3",
                mockLookup,
                &ctx,
                &resolvedAlias
            );
            EXPECT(res == nullptr);
            EXPECT(resolvedAlias == "unchanged");
            EXPECT(ctx.calls == 1);
        }
    }

    // 5. Config gating: FixMission5bVoice=0 disables cleanly even when FixMissingSounds=1,
    //    and Enabled=0 disables cleanly even when FixMission5bVoice=1.
    {
        bw::Config disabledVoice{};
        disabledVoice.enabled = true;
        disabledVoice.fixMissingSounds = true;
        disabledVoice.fixMission5bVoice = false;
        EXPECT(!bw::InstallMission5bVoicePatch(disabledVoice));

        bw::Config disabledAll{};
        disabledAll.enabled = false;
        disabledAll.fixMission5bVoice = true;
        EXPECT(!bw::InstallMission5bVoicePatch(disabledAll));
    }
}

void TestActivePauseOverlayLogic() {
    // 1. Bilinear heightmap sampling + bounds & null fallbacks.
    {
        int16_t hm[4] = {
            static_cast<int16_t>(1 * 256),  // (0,0) = 1.0
            static_cast<int16_t>(3 * 256),  // (1,0) = 3.0
            static_cast<int16_t>(5 * 256),  // (0,1) = 5.0
            static_cast<int16_t>(7 * 256),  // (1,1) = 7.0
        };
        std::vector<uint8_t> worldBuf(0x40, 0u);
        const uint32_t w = 2u, h = 2u;
        const int16_t* hmPtr = hm;
        std::memcpy(worldBuf.data() + bw::kPauseWorldHmWidthOffset, &w, sizeof(w));
        std::memcpy(worldBuf.data() + bw::kPauseWorldHmHeightOffset, &h, sizeof(h));
        std::memcpy(worldBuf.data() + bw::kPauseWorldHmDataOffset, &hmPtr, sizeof(hmPtr));

        const float center = bw::SamplePauseTerrainHeight(worldBuf.data(), 0.5f, 0.5f, -9.0f);
        EXPECT(std::fabs(center - 4.0f) < 1e-4f);
        EXPECT(std::fabs(bw::SamplePauseTerrainHeight(nullptr, 0.5f, 0.5f, 2.5f) - 2.5f) < 1e-4f);
    }

    // 2. Read-only route & destination collector distinguishing selected vs unselected allies
    //    while excluding enemies, dead/inactive units, and failed/pending UnitPaths.
    {
        auto writeField = [](std::vector<uint8_t>& buf, size_t off, const auto& val) {
            std::memcpy(buf.data() + off, &val, sizeof(val));
        };

        std::vector<uint8_t> localPlayer(0x60, 0u);
        std::vector<uint8_t> enemyPlayer(0x60, 0u);
        writeField(localPlayer, bw::kPlayerIsLocalFlagOffset, uint32_t{1u});
        writeField(enemyPlayer, bw::kPlayerIsLocalFlagOffset, uint32_t{2u});

        const void* players[2] = {localPlayer.data(), enemyPlayer.data()};
        std::vector<uint8_t> playerLib(0x40, 0u);
        const uintptr_t pBegin = reinterpret_cast<uintptr_t>(&players[0]);
        const uintptr_t pEnd = reinterpret_cast<uintptr_t>(&players[2]);
        writeField(playerLib, bw::kPlayerLibraryVecBeginOffset, pBegin);
        writeField(playerLib, bw::kPlayerLibraryVecEndOffset, pEnd);

        // Synthetic 2-segment UnitPath for selected unit & 1-segment UnitPath for unselected ally.
        std::vector<uint8_t> selSegs(2u * bw::kPauseUnitPathSegmentStride, 0u);
        writeField(selSegs, 0u * bw::kPauseUnitPathSegmentStride + bw::kPauseSegEndXOffset, 15.0f);
        writeField(selSegs, 0u * bw::kPauseUnitPathSegmentStride + bw::kPauseSegEndYOffset, 20.0f);
        writeField(selSegs, 1u * bw::kPauseUnitPathSegmentStride + bw::kPauseSegEndXOffset, 30.0f);
        writeField(selSegs, 1u * bw::kPauseUnitPathSegmentStride + bw::kPauseSegEndYOffset, 40.0f);

        std::vector<uint8_t> selPath(0x20, 0u);
        const uintptr_t sb = reinterpret_cast<uintptr_t>(selSegs.data());
        const uintptr_t se = sb + selSegs.size();
        writeField(selPath, bw::kPauseUnitPathBeginOffset, sb);
        writeField(selPath, bw::kPauseUnitPathEndOffset, se);
        writeField(selPath, bw::kPauseUnitPathCurrentOffset, sb);

        std::vector<uint8_t> allySegs(1u * bw::kPauseUnitPathSegmentStride, 0u);
        writeField(allySegs, bw::kPauseSegEndXOffset, 50.0f);
        writeField(allySegs, bw::kPauseSegEndYOffset, 60.0f);
        std::vector<uint8_t> allyPath(0x20, 0u);
        const uintptr_t ab = reinterpret_cast<uintptr_t>(allySegs.data());
        const uintptr_t ae = ab + allySegs.size();
        writeField(allyPath, bw::kPauseUnitPathBeginOffset, ab);
        writeField(allyPath, bw::kPauseUnitPathEndOffset, ae);
        writeField(allyPath, bw::kPauseUnitPathCurrentOffset, ab);

        std::vector<uint8_t> failedPath(0x20, 0u);
        const uintptr_t failSentinel = static_cast<uintptr_t>(-1);
        writeField(failedPath, bw::kPauseUnitPathBeginOffset, failSentinel);
        writeField(failedPath, bw::kPauseUnitPathEndOffset, failSentinel);
        writeField(failedPath, bw::kPauseUnitPathCurrentOffset, failSentinel);

        auto makeUnit = [&](uint32_t typeId, uint8_t active, uint8_t dead, void* owner, void* path, float x, float y, float z) {
            std::vector<uint8_t> u(0x300, 0u);
            writeField(u, bw::kPauseUnitTypeIdOffset, typeId);
            writeField(u, bw::kPauseUnitActiveFlagOffset, active);
            writeField(u, bw::kPauseUnitDeadFlagOffset, dead);
            writeField(u, bw::kPauseUnitOwnerPlayerOffset, owner);
            writeField(u, bw::kPauseUnitPathPtrOffset, path);
            writeField(u, bw::kPauseUnitPosXOffset, x);
            writeField(u, bw::kPauseUnitPosYOffset, y);
            writeField(u, bw::kPauseUnitPosZOffset, z);
            return u;
        };

        auto unitSel = makeUnit(bw::kPauseUnitTypeVehicle, 1u, 0u, localPlayer.data(), selPath.data(), 10.0f, 10.0f, 2.0f);
        auto unitAlly = makeUnit(bw::kPauseUnitTypeInfantry, 1u, 0u, localPlayer.data(), allyPath.data(), 45.0f, 55.0f, 1.0f);
        auto unitDead = makeUnit(bw::kPauseUnitTypeInfantry, 1u, 1u, localPlayer.data(), allyPath.data(), 1.0f, 1.0f, 0.0f);
        auto unitEnemy = makeUnit(bw::kPauseUnitTypeVehicle, 1u, 0u, enemyPlayer.data(), allyPath.data(), 2.0f, 2.0f, 0.0f);
        auto unitFailed = makeUnit(bw::kPauseUnitTypeInfantry, 1u, 0u, localPlayer.data(), failedPath.data(), 3.0f, 3.0f, 0.0f);

        // Build doubly-linked list for SelectorUI (contains only unitSel).
        bw::RetailVisibilityNode selHead{}, selN0{};
        selHead.next = &selN0; selHead.prev = &selN0;
        selN0.next = &selHead; selN0.prev = &selHead; selN0.value = unitSel.data();
        std::vector<uint8_t> selectorUi(0x40, 0u);
        bw::RetailVisibilityList selList{&selHead, 1u};
        writeField(selectorUi, bw::kPauseSelectorUiListOffset, selList);

        std::vector<uint8_t> mission(0x280, 0u);
        void* selectorPtr = selectorUi.data();
        writeField(mission, bw::kMissionSelectorUiOffset, selectorPtr);

        // Build doubly-linked list for ObjectLibrary tick list (all 5 units).
        bw::RetailVisibilityNode objHead{}, objNodes[5]{};
        void* objs[5] = {unitSel.data(), unitAlly.data(), unitDead.data(), unitEnemy.data(), unitFailed.data()};
        objHead.next = &objNodes[0];
        objHead.prev = &objNodes[4];
        for (int i = 0; i < 5; ++i) {
            objNodes[i].value = objs[i];
            objNodes[i].prev = (i == 0) ? &objHead : &objNodes[i - 1];
            objNodes[i].next = (i == 4) ? &objHead : &objNodes[i + 1];
        }
        std::vector<uint8_t> objLib(0xB0, 0u);
        bw::RetailVisibilityList tickList{&objHead, 5u};
        writeField(objLib, bw::kPauseObjLibTickListOffset, tickList);

        std::vector<BwDx7PauseSegment> segs;
        std::vector<BwDx7PauseMarker> markers;
        bw::CollectPauseOverlayRoutes(mission.data(), objLib.data(), playerLib.data(), nullptr, segs, markers);

        EXPECT(segs.size() == 3u);
        EXPECT(markers.size() == 2u);
        EXPECT((segs[0].flags & bw::dx7_bridge::kPauseSegmentFlagSelected) != 0u);
        EXPECT((segs[1].flags & bw::dx7_bridge::kPauseSegmentFlagSelected) != 0u);
        EXPECT((segs[2].flags & bw::dx7_bridge::kPauseSegmentFlagSelected) == 0u);
        EXPECT(markers[0].kind == bw::dx7_bridge::kPauseMarkerKindSelectedDest);
        EXPECT(std::fabs(markers[0].pos[0] - 30.0f) < 1e-4f && std::fabs(markers[0].pos[1] - 40.0f) < 1e-4f);
        EXPECT(markers[1].kind == bw::dx7_bridge::kPauseMarkerKindAllyDest);
        EXPECT(std::fabs(markers[1].pos[0] - 50.0f) < 1e-4f && std::fabs(markers[1].pos[1] - 60.0f) < 1e-4f);

        // 2b. Pause-issued move/Shift-stack/stop orders override or extend routes immediately
        //     without requiring MoveScript::OnStart or UnitPath to update while paused.
        bw::PausePendingOrderTracker pending;
        // Normal click on unitSel replaces its pre-pause (30, 40) path with (100, 120),
        // then Shift+Click appends a second leg to (140, 120).
        pending.RecordMoveTo(unitSel.data(), 100.0f, 120.0f, /*stacking=*/false);
        pending.RecordMoveTo(unitSel.data(), 140.0f, 120.0f, /*stacking=*/true);
        // Stop on unitAlly clears its pre-pause (50, 60) route immediately.
        pending.RecordStop(unitAlly.data(), /*stacking=*/false);
        // Normal click on unitFailed (which has no valid UnitPath) shows its new target immediately.
        pending.RecordMoveTo(unitFailed.data(), 80.0f, 90.0f, /*stacking=*/false);

        bw::CollectPauseOverlayRoutes(
            mission.data(), objLib.data(), playerLib.data(), nullptr, segs, markers, &pending);

        // Expect: unitSel intermediate joint marker (100, 120) + final selected reticle (140, 120)
        // + unitFailed ally destination (80, 90); unitAlly must have 0 markers because it was stopped.
        EXPECT(!segs.empty());
        EXPECT(markers.size() == 3u);
        EXPECT(markers[0].kind == bw::dx7_bridge::kPauseMarkerKindAllyDest);
        EXPECT(std::fabs(markers[0].pos[0] - 100.0f) < 1e-4f && std::fabs(markers[0].pos[1] - 120.0f) < 1e-4f);
        EXPECT(markers[1].kind == bw::dx7_bridge::kPauseMarkerKindSelectedDest);
        EXPECT(std::fabs(markers[1].pos[0] - 140.0f) < 1e-4f && std::fabs(markers[1].pos[1] - 120.0f) < 1e-4f);
        EXPECT(markers[2].kind == bw::dx7_bridge::kPauseMarkerKindAllyDest);
        EXPECT(std::fabs(markers[2].pos[0] - 80.0f) < 1e-4f && std::fabs(markers[2].pos[1] - 90.0f) < 1e-4f);

        // Default destination-only mode (includeSegments = false) emits zero route lines
        // while keeping all destination & intermediate markers intact.
        bw::CollectPauseOverlayRoutes(
            mission.data(), objLib.data(), playerLib.data(), nullptr, segs, markers, &pending, /*includeSegments=*/false);
        EXPECT(segs.empty());
        EXPECT(markers.size() == 3u);
        EXPECT(markers[1].kind == bw::dx7_bridge::kPauseMarkerKindSelectedDest);
        EXPECT(std::fabs(markers[1].pos[0] - 140.0f) < 1e-4f && std::fabs(markers[1].pos[1] - 120.0f) < 1e-4f);

        // Clear on unpause restores empty tracker.
        pending.Clear();
        EXPECT(pending.Snapshot().empty());
    }

    // 3. FailedPauseClickTracker deduplication, hold/fade curve, and expiration.
    {
        bw::FailedPauseClickTracker tracker;
        tracker.RecordFailure(10.0f, 20.0f, 1.0f, 1000u);
        tracker.RecordFailure(10.3f, 20.2f, 1.0f, 1100u); // deduplicated within 1.0 world unit

        std::vector<BwDx7PauseMarker> m;
        tracker.CollectActive(1500u, m);
        EXPECT(m.size() == 1u);
        EXPECT(m[0].kind == bw::dx7_bridge::kPauseMarkerKindFailed);
        EXPECT(std::fabs(m[0].alpha - 1.0f) < 1e-4f); // still in hold window (< 900ms)

        m.clear();
        tracker.CollectActive(1100u + 1350u, m); // halfway through fade (450ms of 900ms)
        EXPECT(m.size() == 1u);
        EXPECT(m[0].alpha > 0.45f && m[0].alpha < 0.55f);

        m.clear();
        tracker.CollectActive(1100u + bw::kPauseFailedMarkerDurationMs, m);
        EXPECT(m.empty());
    }
}

void TestLodPatchLogic() {
    // 1. Far fade-out alpha curve matches retail 90%..100% outermost LOD band.
    EXPECT(std::fabs(bw::ComputeObjectRenderLodFadeAlpha(0.0f, 1000.0f) - 1.0f) < 1e-6f);
    EXPECT(std::fabs(bw::ComputeObjectRenderLodFadeAlpha(900.0f, 1000.0f) - 1.0f) < 1e-5f);
    EXPECT(std::fabs(bw::ComputeObjectRenderLodFadeAlpha(950.0f, 1000.0f) - 0.5f) < 1e-5f);
    EXPECT(std::fabs(bw::ComputeObjectRenderLodFadeAlpha(1000.0f, 1000.0f) - 0.0f) < 1e-5f);
    EXPECT(std::fabs(bw::ComputeObjectRenderLodFadeAlpha(1200.0f, 1000.0f) - 0.0f) < 1e-6f);

    // 2. SelectMaxDetailObjectLod keeps highest-detail mesh (_h) across the full visible range
    // while preserving far draw-distance culling and smooth fade-out near outermost maxDist.
    int meshH = 1, meshM = 2, meshL = 3;
    const bw::ObjectLodEntry entries[3] = {
        {30.0f, &meshH},
        {70.0f, &meshM},
        {1000.0f, &meshL},
    };
    float alpha = 0.0f;
    EXPECT(bw::SelectMaxDetailObjectLod(entries, entries + 3, 15.0f, &alpha) == &meshH);
    EXPECT(std::fabs(alpha - 1.0f) < 1e-6f);
    EXPECT(bw::SelectMaxDetailObjectLod(entries, entries + 3, 150.0f, &alpha) == &meshH);
    EXPECT(std::fabs(alpha - 1.0f) < 1e-6f);
    EXPECT(bw::SelectMaxDetailObjectLod(entries, entries + 3, 950.0f, &alpha) == &meshH);
    EXPECT(std::fabs(alpha - 0.5f) < 1e-5f);
    EXPECT(bw::SelectMaxDetailObjectLod(entries, entries + 3, 1000.1f, &alpha) == nullptr);
    EXPECT(std::fabs(alpha - 1.0f) < 1e-6f);
    EXPECT(bw::SelectMaxDetailObjectLod(nullptr, nullptr, 10.0f, &alpha) == nullptr);
    EXPECT(bw::SelectMaxDetailObjectLod(entries, entries, 10.0f, &alpha) == nullptr);

    // 3. VerifyTerrainLodFldSite validates exact `D9 05 <disp32>` instruction bytes.
    const uint8_t validFld[6] = {0xD9u, 0x05u, 0x3Cu, 0xD1u, 0x7Bu, 0x00u};
    EXPECT(bw::VerifyTerrainLodFldSite(validFld, sizeof(validFld), bw::kTerrainLodStockRdataVa));
    EXPECT(!bw::VerifyTerrainLodFldSite(validFld, 5u, bw::kTerrainLodStockRdataVa));
    EXPECT(!bw::VerifyTerrainLodFldSite(validFld, sizeof(validFld), 0x007BD140u));
    const uint8_t wrongOp[6] = {0xD8u, 0x05u, 0x3Cu, 0xD1u, 0x7Bu, 0x00u};
    EXPECT(!bw::VerifyTerrainLodFldSite(wrongOp, sizeof(wrongOp), bw::kTerrainLodStockRdataVa));

    // 4. VerifyTerrainTileBakeLimitSite validates `mov dword ptr [esi+0x0C18], 4`.
    const uint8_t validBakeMov[10] = {
        0xC7u, 0x86u, 0x18u, 0x0Cu, 0x00u, 0x00u,
        0x04u, 0x00u, 0x00u, 0x00u,
    };
    EXPECT(bw::VerifyTerrainTileBakeLimitSite(validBakeMov, sizeof(validBakeMov)));
    EXPECT(!bw::VerifyTerrainTileBakeLimitSite(validBakeMov, 9u));
    uint8_t wrongBakeLimit[10] = {
        0xC7u, 0x86u, 0x18u, 0x0Cu, 0x00u, 0x00u,
        0x0Au, 0x00u, 0x00u, 0x00u,
    };
    EXPECT(!bw::VerifyTerrainTileBakeLimitSite(wrongBakeLimit, sizeof(wrongBakeLimit)));
}

void TestGrassBridgeLogic() {
    using namespace bw::dx7_bridge;

    // 1. ABI v3 POD size & constant checks.
    EXPECT(sizeof(BwDx7GrassBender) == 24u);
    EXPECT(kGrassBenderFlagVehicle == 1u);
    EXPECT(kMaxSubmittedGrassBenders == 256u);

    // 2. Pause-aware MissionSimClock: advance, freeze during ActivePause, resume,
    //    reset on landscape pointer change, explicit reset, and 86400s wrap.
    {
        bw::MissionSimClock clock{};
        const void* const landA = reinterpret_cast<const void*>(0x10001000u);
        const void* const landB = reinterpret_cast<const void*>(0x20002000u);

        EXPECT(clock.GetSeconds() == 0.0f);
        EXPECT(clock.GetLastLandscape() == nullptr);

        clock.Advance(landA, 500u, false);
        clock.Advance(landA, 250u, false);
        EXPECT(std::fabs(clock.GetSeconds() - 0.75f) < 1e-5f);
        EXPECT(clock.GetLastLandscape() == landA);

        // Tactical Active Pause freezes simTimeSec cleanly.
        clock.Advance(landA, 1000u, true);
        clock.Advance(landA, 2500u, true);
        EXPECT(std::fabs(clock.GetSeconds() - 0.75f) < 1e-5f);

        // Resuming Active Pause continues smoothly from 0.75s.
        clock.Advance(landA, 250u, false);
        EXPECT(std::fabs(clock.GetSeconds() - 1.00f) < 1e-5f);

        // Switching landscape pointer resets accumulated simTimeSec to 0 before adding dt.
        clock.Advance(landB, 100u, false);
        EXPECT(std::fabs(clock.GetSeconds() - 0.10f) < 1e-5f);
        EXPECT(clock.GetLastLandscape() == landB);

        // Explicit Reset clears both time and landscape pointer.
        clock.Reset();
        EXPECT(clock.GetSeconds() == 0.0f);
        EXPECT(clock.GetLastLandscape() == nullptr);

        // 86400s wrap preserves float32 precision.
        clock.Advance(landA, 86400000u, false);
        clock.Advance(landA, 500u, false);
        EXPECT(std::fabs(clock.GetSeconds() - 0.50f) < 1e-3f);
    }

    // 3. CollectGrassBenders Stage 5.7: vehicle/heli vector (+0x88/+0x8C, typeId == 0, 2-point ground Push,
    //    airstrike jet typeId == 13 & classId 2/10/22 skip, 4-phase helicopter downwash),
    //    infantry RetailVisibilityList (+0x30/+0x34, typeId == 4, moving-only Rustle, circular integrity rollback),
    //    and bad-data / SEH rejection.
    {
        struct FakeObj {
            uint8_t bytes[0x500]{};
        };
        struct FakeRotor {
            uint8_t bytes[0x80]{};
        };
        struct FakeObjLib {
            uint8_t bytes[0x100]{};
        };
        struct FakeWorld {
            uint8_t bytes[0x40]{};
        };
        struct FakeRenderItem {
            uint8_t bytes[0xA0]{};
        };
        struct FakePlayer {
            uint8_t bytes[0x80]{};
        };
        struct FakePlayerLib {
            uint8_t bytes[0x40]{};
        };

        FakePlayer localPlayer{};
        {
            const uint32_t isLocal = 1u;
            std::memcpy(localPlayer.bytes + bw::kPlayerIsLocalFlagOffset, &isLocal, sizeof(isLocal));
        }
        const void* playerPtrs[1] = {&localPlayer};
        FakePlayerLib playerLib{};
        {
            const void* cached = &localPlayer;
            const uintptr_t pBegin = reinterpret_cast<uintptr_t>(&playerPtrs[0]);
            const uintptr_t pEnd = reinterpret_cast<uintptr_t>(&playerPtrs[1]);
            std::memcpy(playerLib.bytes + bw::kPlayerLibraryCachedLocalOffset, &cached, sizeof(cached));
            std::memcpy(playerLib.bytes + bw::kPlayerLibraryVecBeginOffset, &pBegin, sizeof(pBegin));
            std::memcpy(playerLib.bytes + bw::kPlayerLibraryVecEndOffset, &pEnd, sizeof(pEnd));
        }

        FakeRenderItem visibleItem{};
        {
            const float fullAlpha = 1.0f;
            std::memcpy(visibleItem.bytes + bw::kGrassRenderItemFadeAlphaOffset, &fullAlpha, sizeof(fullAlpha));
        }

        bw::RetailVisibilityNode visibleVisHead{};
        bw::RetailVisibilityNode visibleVisNode{};
        visibleVisHead.next = &visibleVisNode;
        visibleVisHead.prev = &visibleVisNode;
        visibleVisNode.prev = &visibleVisHead;
        visibleVisNode.next = &visibleVisHead;
        visibleVisNode.value = &localPlayer;
        const bw::RetailVisibilityList visibleVisList{&visibleVisHead, 1u};

        auto initObj = [&](FakeObj& o, uint32_t classId, uint32_t typeId, uint8_t active, uint8_t dead,
                           float x, float y, float z, float yawRad = 0.0f, float scale = 1.0f) {
            std::memset(o.bytes, 0, sizeof(o.bytes));
            std::memcpy(o.bytes + bw::kGrassObjClassIdOffset, &classId, sizeof(classId));
            std::memcpy(o.bytes + bw::kGrassObjTypeIdOffset, &typeId, sizeof(typeId));
            o.bytes[bw::kGrassObjDeadFlagOffset] = dead;
            std::memcpy(o.bytes + bw::kGrassObjPosXOffset, &x, sizeof(x));
            std::memcpy(o.bytes + bw::kGrassObjPosYOffset, &y, sizeof(y));
            std::memcpy(o.bytes + bw::kGrassObjPosZOffset, &z, sizeof(z));
            std::memcpy(o.bytes + bw::kGrassObjYawRadiansOffset, &yawRad, sizeof(yawRad));
            std::memcpy(o.bytes + bw::kGrassObjScaleOffset, &scale, sizeof(scale));
            const void* itemPtr = &visibleItem;
            std::memcpy(o.bytes + bw::kGrassObjRenderItemOffset, &itemPtr, sizeof(itemPtr));
            o.bytes[bw::kGrassObjActiveFlagOffset] = active;
            o.bytes[bw::kGrassObjVisibleFlagOffset] = 1u;
            std::memcpy(o.bytes + bw::kGrassObjVisibilityListOffset, &visibleVisList, sizeof(visibleVisList));
        };

        auto setInfantryMoving = [](FakeObj& o, int32_t state) {
            std::memcpy(o.bytes + bw::kGrassCharMovingStateOffset, &state, sizeof(state));
        };

        auto setHeliRotor = [](FakeObj& o, const FakeRotor* rotor) {
            std::memcpy(o.bytes + bw::kGrassHeliMainRotorOffset, &rotor, sizeof(rotor));
        };

        auto setHeliFlight = [](FakeObj& o, uint32_t flightState, float curOffZ, float startOffZ) {
            std::memcpy(o.bytes + bw::kGrassHeliFlightStateOffset, &flightState, sizeof(flightState));
            std::memcpy(o.bytes + bw::kGrassHeliRotorOffsetCurZ, &curOffZ, sizeof(curOffZ));
            std::memcpy(o.bytes + bw::kGrassHeliRotorOffsetStartZ, &startOffZ, sizeof(startOffZ));
        };

        auto initRotor = [](FakeRotor& r, float maxRpm, float currentSpeed) {
            std::memset(r.bytes, 0, sizeof(r.bytes));
            std::memcpy(r.bytes + bw::kGrassRotorMaxRpmOffset, &maxRpm, sizeof(maxRpm));
            std::memcpy(r.bytes + bw::kGrassRotorCurrentSpeedOffset, &currentSpeed, sizeof(currentSpeed));
        };

        // Helper to attach a std::vector<Obj*> span at lib+0x88/+0x8C (vehicles, helicopters, jets).
        auto attachVehicleVector = [](FakeObjLib& lib, const std::vector<const void*>& ptrs) {
            const uintptr_t beginAddr = reinterpret_cast<uintptr_t>(ptrs.data());
            const uintptr_t endAddr = reinterpret_cast<uintptr_t>(ptrs.data() + ptrs.size());
            std::memcpy(lib.bytes + bw::kGrassObjLibVehicleVecBeginOffset, &beginAddr, sizeof(beginAddr));
            std::memcpy(lib.bytes + bw::kGrassObjLibVehicleVecEndOffset, &endAddr, sizeof(endAddr));
        };

        // Helper to build a valid circular sentinel-headed MSVC6 std::list at lib+0x30 (infantry).
        auto attachInfantryList = [](FakeObjLib& lib, bw::RetailVisibilityNode& head,
                                     std::vector<bw::RetailVisibilityNode>& nodes,
                                     const std::vector<const void*>& ptrs) {
            nodes.resize(ptrs.size());
            head.next = &head;
            head.prev = &head;
            head.value = nullptr;
            bw::RetailVisibilityNode* prev = &head;
            for (size_t i = 0u; i < ptrs.size(); ++i) {
                nodes[i].value = ptrs[i];
                nodes[i].prev = prev;
                nodes[i].next = &head;
                prev->next = &nodes[i];
                head.prev = &nodes[i];
                prev = &nodes[i];
            }
            bw::RetailVisibilityList list{};
            list.head = &head;
            list.size = static_cast<uint32_t>(ptrs.size());
            std::memcpy(lib.bytes + bw::kGrassObjLibInfantryListOffset, &list, sizeof(list));
        };

        // Flat heightmap world at groundZ = 10.0f (raw int16 = 2560).
        std::vector<int16_t> hmData(16u * 16u, static_cast<int16_t>(10 * 256));
        FakeWorld flatWorld{};
        const uint32_t hmDim = 16u;
        const int16_t* hmPtr = hmData.data();
        std::memcpy(flatWorld.bytes + bw::kPauseWorldHmWidthOffset, &hmDim, sizeof(hmDim));
        std::memcpy(flatWorld.bytes + bw::kPauseWorldHmHeightOffset, &hmDim, sizeof(hmDim));
        std::memcpy(flatWorld.bytes + bw::kPauseWorldHmDataOffset, &hmPtr, sizeof(hmPtr));

        const float nanVal = std::numeric_limits<float>::quiet_NaN();
        const float infVal = std::numeric_limits<float>::infinity();
        constexpr float kHalfPi = 1.57079632679f;
        constexpr uint32_t kRetailCharClassId = 0xBBCu;

        // Verify real retail typeId constants explicitly.
        EXPECT(bw::kGrassUnitTypeVehicle == 0u);
        EXPECT(bw::kGrassUnitTypeInfantry == 4u);
        EXPECT(bw::kGrassUnitTypeJet == 13u);

        FakeObj movingInfantry{};
        FakeObj stationaryInfantry{};
        FakeObj movingInfantry2{};
        FakeObj deadInfantry{};
        FakeObj nanInfantry{};
        FakeObj hummer{};
        FakeObj eagleJet{};
        FakeObj floggerJetType0{};
        FakeObj jetTypeNonJetClass{};
        FakeObj inactiveVehicle{};
        FakeObj infVehicle{};
        FakeObj groundItem{};

        initObj(movingInfantry,     kRetailCharClassId, bw::kGrassUnitTypeInfantry, 1u, 0u, 10.0f, 20.0f, 1.5f);
        setInfantryMoving(movingInfantry, 1);
        initObj(stationaryInfantry, kRetailCharClassId, bw::kGrassUnitTypeInfantry, 1u, 0u, 12.0f, 22.0f, 1.5f);
        setInfantryMoving(stationaryInfantry, 0);
        initObj(movingInfantry2,    kRetailCharClassId, bw::kGrassUnitTypeInfantry, 1u, 0u, 14.0f, 24.0f, 1.5f);
        setInfantryMoving(movingInfantry2, 2);
        initObj(deadInfantry,       kRetailCharClassId, bw::kGrassUnitTypeInfantry, 1u, 1u, 11.0f, 21.0f, 1.0f);
        setInfantryMoving(deadInfantry, 1);
        initObj(nanInfantry,        kRetailCharClassId, bw::kGrassUnitTypeInfantry, 1u, 0u, nanVal, 20.0f, 1.0f);
        setInfantryMoving(nanInfantry, 1);

        initObj(hummer,             bw::kGrassVehClassHummer,     bw::kGrassUnitTypeVehicle, 1u, 0u, 30.0f, 40.0f, 2.0f, kHalfPi, 1.0f);
        initObj(eagleJet,           bw::kGrassVehClassEagleJet,   bw::kGrassUnitTypeJet,     1u, 0u, 35.0f, 45.0f, 50.0f, 0.0f, 1.0f);
        initObj(floggerJetType0,    bw::kGrassVehClassFloggerJet, bw::kGrassUnitTypeVehicle, 1u, 0u, 36.0f, 46.0f, 50.0f, 0.0f, 1.0f);
        initObj(jetTypeNonJetClass, bw::kGrassVehClassHummer,     bw::kGrassUnitTypeJet,     1u, 0u, 37.0f, 47.0f, 50.0f, 0.0f, 1.0f);
        setInfantryMoving(jetTypeNonJetClass, 1); // ensure typeId == 13 is skipped even if encountered in infantry list
        initObj(inactiveVehicle,    bw::kGrassVehClassHummer,     bw::kGrassUnitTypeVehicle, 0u, 0u, 31.0f, 41.0f, 1.0f);
        initObj(infVehicle,         bw::kGrassVehClassHummer,     bw::kGrassUnitTypeVehicle, 1u, 0u, 10.0f, infVal, 1.0f);
        initObj(groundItem,         0u, bw::kLootObjTypeGroundItem, 1u, 0u, 15.0f, 25.0f, 1.0f);

        std::vector<const void*> vehPtrs = {
            nullptr,
            &inactiveVehicle,
            &eagleJet,
            &floggerJetType0,
            &jetTypeNonJetClass,
            &groundItem,
            &hummer,
            &infVehicle,
        };
        std::vector<const void*> infPtrs = {
            nullptr,
            &deadInfantry,
            &stationaryInfantry,
            &movingInfantry,
            &groundItem,
            &jetTypeNonJetClass,
            &nanInfantry,
            &movingInfantry2,
        };

        FakeObjLib lib{};
        attachVehicleVector(lib, vehPtrs);
        bw::RetailVisibilityNode infHead{};
        std::vector<bw::RetailVisibilityNode> infNodes;
        attachInfantryList(lib, infHead, infNodes, infPtrs);

        const uintptr_t beginAddr = reinterpret_cast<uintptr_t>(vehPtrs.data());
        const uintptr_t endAddr = reinterpret_cast<uintptr_t>(vehPtrs.data() + vehPtrs.size());

        BwDx7GrassBender out[16]{};
        const uint32_t count = bw::CollectGrassBenders(&lib, &playerLib, out, 16u, &flatWorld);
        // Expected: 2 Hummer hull Push points (from +0x88/+0x8C vector) + 2 moving infantry Rustle points
        // (from +0x30/+0x34 list) = 4. Stationary infantry, airstrike jets (typeId == 13 & classId 2/10/22),
        // dead/inactive/NaN/Inf/loot are all skipped.
        EXPECT(count == 4u);
        if (count == 4u) {
            // Hummer yaw = pi/2 -> fwd = (sin(pi/2), cos(pi/2)) = (1, 0),
            // centerOffset = -0.7697, endHalfOffset = 0.488, hullRadius = 0.876, strength = 2.25.
            EXPECT(std::fabs(out[0].pos[0] - (30.0f - 0.7697f - 0.488f)) < 1e-4f);
            EXPECT(std::fabs(out[0].pos[1] - 40.00f) < 1e-4f);
            EXPECT(std::fabs(out[0].pos[2] - 2.00f) < 1e-4f);
            EXPECT(std::fabs(out[0].radius - 0.876f) < 1e-4f);
            EXPECT(std::fabs(out[0].strength - 2.25f) < 1e-4f);
            EXPECT(out[0].flags == kGrassBenderFlagPush);

            EXPECT(std::fabs(out[1].pos[0] - (30.0f - 0.7697f + 0.488f)) < 1e-4f);
            EXPECT(std::fabs(out[1].pos[1] - 40.00f) < 1e-4f);
            EXPECT(std::fabs(out[1].pos[2] - 2.00f) < 1e-4f);
            EXPECT(std::fabs(out[1].radius - 0.876f) < 1e-4f);
            EXPECT(std::fabs(out[1].strength - 2.25f) < 1e-4f);
            EXPECT(out[1].flags == kGrassBenderFlagPush);

            // Moving infantry #1 (typeId 4, movingState == 1) -> Rustle only.
            EXPECT(std::fabs(out[2].pos[0] - 10.0f) < 1e-4f);
            EXPECT(std::fabs(out[2].pos[1] - 20.0f) < 1e-4f);
            EXPECT(std::fabs(out[2].radius - bw::kGrassBenderInfantryRadius) < 1e-4f);
            EXPECT(std::fabs(out[2].strength - bw::kGrassBenderInfantryStrength) < 1e-4f);
            EXPECT(out[2].flags == kGrassBenderFlagRustle);

            // Moving infantry #2 (typeId 4, movingState == 2) -> Rustle only.
            EXPECT(std::fabs(out[3].pos[0] - 14.0f) < 1e-4f);
            EXPECT(std::fabs(out[3].pos[1] - 24.0f) < 1e-4f);
            EXPECT(out[3].flags == kGrassBenderFlagRustle);
        }

        // Per-unit calibrated 1-point (Bull), 2-point (Hummer/Vulcan/Wolf/GAZ/Rager/MD-500),
        // 3-point (Ural/2S3/BTR-80/BM-21/BMP-1/T-80/T-55/Shilka/M1A1/Hind/Hip/OH-58), and default fallback.
        {
            struct ExpectedVehSpec {
                uint32_t classId;
                uint32_t pts;
                float r;
                float half;
                float center;
                float rotorPushR;
                float rotorRustleR;
                bool isHeli;
            };
            const ExpectedVehSpec specs[] = {
                {bw::kGrassVehClassHummer,    2u, 0.876f, 0.488f, -0.7697f, 0.0f,   0.0f,   false},
                {bw::kGrassVehClassUral,      3u, 0.891f, 1.024f, -0.9084f, 0.0f,   0.0f,   false},
                {bw::kGrassVehClass2S3,       3u, 1.104f, 0.858f, +0.0019f, 0.0f,   0.0f,   false},
                {bw::kGrassVehClassBtr80,     3u, 1.067f, 1.055f, -0.8777f, 0.0f,   0.0f,   false},
                {bw::kGrassVehClassBm21,      3u, 0.904f, 1.039f, -0.8865f, 0.0f,   0.0f,   false},
                {bw::kGrassVehClassBmp1,      3u, 1.163f, 0.728f, -0.1883f, 0.0f,   0.0f,   false},
                {bw::kGrassVehClassBull,      1u, 0.598f, 0.000f, +0.0716f, 0.0f,   0.0f,   false},
                {bw::kGrassVehClassHindHeli,  3u, 1.183f, 1.360f, -0.5739f, 4.263f, 6.589f, true},
                {bw::kGrassVehClassHipHeli,   3u, 1.469f, 1.363f, -0.4116f, 5.306f, 8.200f, true},
                {bw::kGrassVehClassMd500Heli, 2u, 0.711f, 0.408f, -0.0966f, 2.200f, 3.400f, true},
                {bw::kGrassVehClassOh58Heli,  3u, 0.786f, 0.903f, -0.3078f, 3.235f, 4.999f, true},
                {bw::kGrassVehClassT80,       3u, 1.037f, 0.931f, +0.1393f, 0.0f,   0.0f,   false},
                {bw::kGrassVehClassT55,       3u, 1.113f, 0.734f, +0.2187f, 0.0f,   0.0f,   false},
                {bw::kGrassVehClassShilka,    3u, 1.022f, 0.844f, +0.0026f, 0.0f,   0.0f,   false},
                {bw::kGrassVehClassM1A1,      3u, 1.164f, 1.129f, +0.0324f, 0.0f,   0.0f,   false},
                {bw::kGrassVehClassVulcan,    2u, 0.974f, 0.460f, -0.0112f, 0.0f,   0.0f,   false},
                {bw::kGrassVehClassWolf,      2u, 0.773f, 0.444f, -0.5715f, 0.0f,   0.0f,   false},
                {bw::kGrassVehClassGaz,       2u, 0.707f, 0.406f, -0.5732f, 0.0f,   0.0f,   false},
                {bw::kGrassVehClassGaz2,      2u, 0.698f, 0.401f, -0.5736f, 0.0f,   0.0f,   false},
                {bw::kGrassVehClassRager,     2u, 0.760f, 0.436f, -0.6342f, 0.0f,   0.0f,   false},
                {999u,                        2u, 0.900f, 0.500f,  0.0000f, 0.0f,   0.0f,   false},
            };

            FakeObj unit{};
            FakeRotor fullRotor{};
            initRotor(fullRotor, 100.0f, 125.0f);
            FakeObjLib unitLib{};
            std::vector<const void*> unitPtrs = {&unit};
            attachVehicleVector(unitLib, unitPtrs);

            for (const ExpectedVehSpec& s : specs) {
                initObj(unit, s.classId, bw::kGrassUnitTypeVehicle, 1u, 0u, 8.0f, 8.0f, 10.0f, 0.0f, 1.0f);
                if (s.isHeli) {
                    setHeliRotor(unit, &fullRotor);
                }
                const uint32_t cn = bw::CollectGrassBenders(&unitLib, &playerLib, out, 16u, &flatWorld);
                const uint32_t expectedCount = s.isHeli ? (s.pts + 2u) : s.pts;
                EXPECT(cn == expectedCount);
                if (cn == expectedCount) {
                    for (uint32_t i = 0u; i < s.pts; ++i) {
                        const float t = (s.pts == 1u)
                            ? 0.0f
                            : (2.0f * static_cast<float>(i) / static_cast<float>(s.pts - 1u) - 1.0f);
                        const float expectedY = 8.0f + s.center + t * s.half;
                        EXPECT(std::fabs(out[i].pos[0] - 8.0f) < 1e-4f);
                        EXPECT(std::fabs(out[i].pos[1] - expectedY) < 1e-4f);
                        EXPECT(std::fabs(out[i].pos[2] - 10.0f) < 1e-4f);
                        EXPECT(std::fabs(out[i].radius - s.r) < 1e-4f);
                        EXPECT(std::fabs(out[i].strength - bw::kGrassBenderVehicleStrength) < 1e-4f);
                        EXPECT(out[i].flags == kGrassBenderFlagPush);
                    }
                    if (s.isHeli) {
                        // Coaxial rotor Push & Rustle centered at (8, 8, 10) without fuselage centerOffset.
                        EXPECT(std::fabs(out[s.pts].pos[0] - 8.0f) < 1e-4f);
                        EXPECT(std::fabs(out[s.pts].pos[1] - 8.0f) < 1e-4f);
                        EXPECT(std::fabs(out[s.pts].radius - s.rotorPushR) < 1e-3f);
                        EXPECT(out[s.pts].flags == kGrassBenderFlagPush);
                        EXPECT(std::fabs(out[s.pts + 1u].pos[0] - 8.0f) < 1e-4f);
                        EXPECT(std::fabs(out[s.pts + 1u].pos[1] - 8.0f) < 1e-4f);
                        EXPECT(std::fabs(out[s.pts + 1u].radius - s.rotorRustleR) < 1e-3f);
                        EXPECT(out[s.pts + 1u].flags == kGrassBenderFlagRustle);
                    }
                }
            }

            // Explicit rotated 3-point check on T-80 (yaw = pi/2 -> fwd = (1, 0), center = +0.1393, half = 0.931).
            initObj(unit, bw::kGrassVehClassT80, bw::kGrassUnitTypeVehicle, 1u, 0u, 50.0f, 60.0f, 3.0f, kHalfPi, 1.0f);
            const uint32_t cT80 = bw::CollectGrassBenders(&unitLib, &playerLib, out, 16u, &flatWorld);
            EXPECT(cT80 == 3u);
            if (cT80 == 3u) {
                EXPECT(std::fabs(out[0].pos[0] - (50.0f + 0.1393f - 0.931f)) < 1e-4f);
                EXPECT(std::fabs(out[1].pos[0] - (50.0f + 0.1393f)) < 1e-4f);
                EXPECT(std::fabs(out[2].pos[0] - (50.0f + 0.1393f + 0.931f)) < 1e-4f);
                EXPECT(std::fabs(out[0].pos[1] - 60.0f) < 1e-4f);
                EXPECT(std::fabs(out[1].pos[1] - 60.0f) < 1e-4f);
                EXPECT(std::fabs(out[2].pos[1] - 60.0f) < 1e-4f);
                EXPECT(std::fabs(out[0].radius - 1.037f) < 1e-4f);
            }
        }

        // Helicopter 4-phase downwash & TakeOff smooth visual altitude verification
        // (Hind Mi-24 in +0x88/+0x8C vector over flatWorld groundZ = 10.0f; world units).
        {
            FakeObj hind{};
            FakeRotor rotor{};
            FakeObjLib heliLib{};
            std::vector<const void*> heliPtrs = {&hind};
            attachVehicleVector(heliLib, heliPtrs);

            // Phase 1: Engines off on ground (alt = 0, rpm = 0) -> 3 fuselage hull Push points only
            // (r=1.183, center=-0.5739, half=1.360, str=2.25).
            initObj(hind, bw::kGrassVehClassHindHeli, bw::kGrassUnitTypeVehicle, 1u, 0u, 8.0f, 8.0f, 10.0f, 0.0f, 1.0f);
            initRotor(rotor, 100.0f, 0.0f);
            setHeliRotor(hind, &rotor);
            setHeliFlight(hind, 0u, 1.5f, 1.5f);
            const uint32_t c1 = bw::CollectGrassBenders(&heliLib, &playerLib, out, 16u, &flatWorld);
            EXPECT(c1 == 3u);
            if (c1 == 3u) {
                EXPECT(out[0].flags == kGrassBenderFlagPush &&
                       out[1].flags == kGrassBenderFlagPush &&
                       out[2].flags == kGrassBenderFlagPush);
                EXPECT(std::fabs(out[0].pos[1] - (8.0f - 0.5739f - 1.360f)) < 1e-4f);
                EXPECT(std::fabs(out[1].pos[1] - (8.0f - 0.5739f)) < 1e-4f);
                EXPECT(std::fabs(out[2].pos[1] - (8.0f - 0.5739f + 1.360f)) < 1e-4f);
                EXPECT(std::fabs(out[0].pos[2] - 10.0f) < 1e-4f);
                EXPECT(std::fabs(out[0].radius - 1.183f) < 1e-4f);
                EXPECT(std::fabs(out[0].strength - bw::kGrassBenderVehicleStrength) < 1e-4f);
                EXPECT(std::fabs(out[1].strength - bw::kGrassBenderVehicleStrength) < 1e-4f);
                EXPECT(std::fabs(out[2].strength - bw::kGrassBenderVehicleStrength) < 1e-4f);
            }

            // Phase 2a: Intermediate RPM on ground (speed = 62.5 -> rpmNorm = 0.5)
            // -> 3 hull Push + 1 rotor Push (halfway hull->4.263) + 1 rotor Rustle (halfway hull->6.589).
            initRotor(rotor, 100.0f, 62.5f);
            const uint32_t c2a = bw::CollectGrassBenders(&heliLib, &playerLib, out, 16u, &flatWorld);
            EXPECT(c2a == 5u);
            if (c2a == 5u) {
                EXPECT(out[3].flags == kGrassBenderFlagPush);
                EXPECT(std::fabs(out[3].pos[0] - 8.0f) < 1e-4f && std::fabs(out[3].pos[1] - 8.0f) < 1e-4f);
                EXPECT(std::fabs(out[3].radius - (1.183f + (4.263f - 1.183f) * 0.5f)) < 1e-3f);
                EXPECT(std::fabs(out[3].strength - (0.5f * bw::kGrassHeliPushMaxStrength)) < 1e-3f);
                EXPECT(out[4].flags == kGrassBenderFlagRustle);
                EXPECT(std::fabs(out[4].pos[0] - 8.0f) < 1e-4f && std::fabs(out[4].pos[1] - 8.0f) < 1e-4f);
                EXPECT(std::fabs(out[4].radius - (1.183f + (6.589f - 1.183f) * 0.5f)) < 1e-3f);
                EXPECT(std::fabs(out[4].strength - (0.5f * bw::kGrassHeliRustleMaxStrength)) < 1e-3f);
            }

            // Phase 2b: Max RPM on ground (alt = 0, speed = 125 = maxRpm*1.25 -> rpmNorm = 1.0)
            // -> 3 hull Push + 1 rotor Push (r=4.263, str=0.60) + 1 rotor Rustle (r=6.589, str=1.15).
            initRotor(rotor, 100.0f, 125.0f);
            const uint32_t c2 = bw::CollectGrassBenders(&heliLib, &playerLib, out, 16u, &flatWorld);
            EXPECT(c2 == 5u);
            if (c2 == 5u) {
                EXPECT(out[3].flags == kGrassBenderFlagPush);
                EXPECT(std::fabs(out[3].radius - 4.263f) < 1e-3f);
                EXPECT(std::fabs(out[3].strength - bw::kGrassHeliPushMaxStrength) < 1e-3f);
                EXPECT(out[4].flags == kGrassBenderFlagRustle);
                EXPECT(std::fabs(out[4].radius - 6.589f) < 1e-3f);
                EXPECT(std::fabs(out[4].strength - bw::kGrassHeliRustleMaxStrength) < 1e-3f);
            }

            // Phase 2c (TakeOff smooth visual altitude): obj.z stays at groundZ (10.0) while
            // flightState == 1 and rotor hub lifts via STARTEN animation (+0x4BC - +0x4C0).
            // 0) animLift = 1.75 - 1.5 = 0.25 (midpoint of hull fade 0.0..0.50) -> 3 attenuated hull Push
            //    (strength = 0.5 * VehicleStrength) + slightly attenuated rotor Push + full rotor Rustle.
            initObj(hind, bw::kGrassVehClassHindHeli, bw::kGrassUnitTypeVehicle, 1u, 0u, 8.0f, 8.0f, 10.0f, 0.0f, 1.0f);
            setHeliRotor(hind, &rotor);
            setHeliFlight(hind, bw::kGrassHeliFlightStateTakeOff, 1.75f, 1.5f);
            const uint32_t cTakeOffEarly = bw::CollectGrassBenders(&heliLib, &playerLib, out, 16u, &flatWorld);
            EXPECT(cTakeOffEarly == 5u);
            if (cTakeOffEarly == 5u) {
                EXPECT(out[0].flags == kGrassBenderFlagPush &&
                       out[1].flags == kGrassBenderFlagPush &&
                       out[2].flags == kGrassBenderFlagPush);
                EXPECT(std::fabs(out[0].strength - (0.5f * bw::kGrassBenderVehicleStrength)) < 1e-3f);
                EXPECT(out[3].flags == kGrassBenderFlagPush);
                EXPECT(out[3].strength > 0.5f * bw::kGrassHeliPushMaxStrength &&
                       out[3].strength < bw::kGrassHeliPushMaxStrength);
                EXPECT(out[4].flags == kGrassBenderFlagRustle);
                EXPECT(std::fabs(out[4].strength - bw::kGrassHeliRustleMaxStrength) < 1e-3f);
            }

            // 1) animLift = 2.2 - 1.5 = 0.70 -> hull gone (>= 0.50), rotor Push attenuated at midpoint
            //    of 0.15..1.25 (strength = 0.5 * PushMax), rotor Rustle full.
            setHeliFlight(hind, bw::kGrassHeliFlightStateTakeOff, 2.2f, 1.5f);
            const uint32_t cTakeOffMid = bw::CollectGrassBenders(&heliLib, &playerLib, out, 16u, &flatWorld);
            EXPECT(cTakeOffMid == 2u);
            if (cTakeOffMid == 2u) {
                EXPECT(out[0].flags == kGrassBenderFlagPush);
                EXPECT(std::fabs(out[0].pos[0] - 8.0f) < 1e-4f && std::fabs(out[0].pos[1] - 8.0f) < 1e-4f);
                EXPECT(std::fabs(out[0].pos[2] - 10.0f) < 1e-4f);
                EXPECT(std::fabs(out[0].radius - 4.263f) < 1e-3f);
                EXPECT(std::fabs(out[0].strength - (0.5f * bw::kGrassHeliPushMaxStrength)) < 1e-3f);
                EXPECT(out[1].flags == kGrassBenderFlagRustle);
                EXPECT(std::fabs(out[1].pos[2] - 10.0f) < 1e-4f);
                EXPECT(std::fabs(out[1].radius - 6.589f) < 1e-3f);
                EXPECT(std::fabs(out[1].strength - bw::kGrassHeliRustleMaxStrength) < 1e-3f);
            }

            // 2) animLift = 3.0 - 1.5 = 1.50 -> rotor Push gone (>= 1.25) BEFORE z jumps, rotor Rustle full.
            setHeliFlight(hind, bw::kGrassHeliFlightStateTakeOff, 3.0f, 1.5f);
            const uint32_t cTakeOffHigh = bw::CollectGrassBenders(&heliLib, &playerLib, out, 16u, &flatWorld);
            EXPECT(cTakeOffHigh == 1u);
            if (cTakeOffHigh == 1u) {
                EXPECT(out[0].flags == kGrassBenderFlagRustle);
                EXPECT(std::fabs(out[0].pos[2] - 10.0f) < 1e-4f);
                EXPECT(std::fabs(out[0].radius - 6.589f) < 1e-3f);
                EXPECT(std::fabs(out[0].strength - bw::kGrassHeliRustleMaxStrength) < 1e-3f);
            }

            // 3) Seamless handoff to flightState == 2 (Move/Wait updates z = groundZ + 3.2):
            //    stale +0x4BC/+0x4C0 delta is NOT added once flightState != 1 (verified at alt=8.5 where
            //    erroneously adding +3.0 would exceed the 11.0 ceiling and yield 0 benders).
            initObj(hind, bw::kGrassVehClassHindHeli, bw::kGrassUnitTypeVehicle, 1u, 0u, 8.0f, 8.0f, 13.2f, 0.0f, 1.0f);
            setHeliRotor(hind, &rotor);
            setHeliFlight(hind, 2u, 4.5f, 1.5f);
            const uint32_t cHandoff = bw::CollectGrassBenders(&heliLib, &playerLib, out, 16u, &flatWorld);
            EXPECT(cHandoff == 1u);
            if (cHandoff == 1u) {
                EXPECT(out[0].flags == kGrassBenderFlagRustle);
                EXPECT(std::fabs(out[0].strength - bw::kGrassHeliRustleMaxStrength) < 1e-3f);
            }

            // 4) TakeOff animLift safety guards: NaN, negative, or >= kGrassHeliMaxAnimLift (20.0) are ignored.
            initObj(hind, bw::kGrassVehClassHindHeli, bw::kGrassUnitTypeVehicle, 1u, 0u, 8.0f, 8.0f, 10.0f, 0.0f, 1.0f);
            setHeliRotor(hind, &rotor);
            setHeliFlight(hind, bw::kGrassHeliFlightStateTakeOff, nanVal, 1.5f);
            EXPECT(bw::CollectGrassBenders(&heliLib, &playerLib, out, 16u, &flatWorld) == 5u);
            setHeliFlight(hind, bw::kGrassHeliFlightStateTakeOff, 2.5f, nanVal);
            EXPECT(bw::CollectGrassBenders(&heliLib, &playerLib, out, 16u, &flatWorld) == 5u);
            setHeliFlight(hind, bw::kGrassHeliFlightStateTakeOff, 1.0f, 1.5f); // negative animLift
            EXPECT(bw::CollectGrassBenders(&heliLib, &playerLib, out, 16u, &flatWorld) == 5u);
            setHeliFlight(hind, bw::kGrassHeliFlightStateTakeOff, 25.0f, 1.5f); // >= 20.0 max animLift
            EXPECT(bw::CollectGrassBenders(&heliLib, &playerLib, out, 16u, &flatWorld) == 5u);

            // Phase 3: Liftoff climb via z (z = 10.70 -> alt = 0.70) -> 0 hull (>= 0.50),
            // attenuated rotor Push (midpoint of 0.15..1.25) + full rotor Rustle at groundZ=10.
            initObj(hind, bw::kGrassVehClassHindHeli, bw::kGrassUnitTypeVehicle, 1u, 0u, 8.0f, 8.0f, 10.70f, 0.0f, 1.0f);
            setHeliRotor(hind, &rotor);
            setHeliFlight(hind, 2u, 1.5f, 1.5f);
            const uint32_t c3 = bw::CollectGrassBenders(&heliLib, &playerLib, out, 16u, &flatWorld);
            EXPECT(c3 == 2u);
            if (c3 == 2u) {
                EXPECT(out[0].flags == kGrassBenderFlagPush);
                EXPECT(std::fabs(out[0].pos[2] - 10.0f) < 1e-4f);
                EXPECT(std::fabs(out[0].strength - (0.5f * bw::kGrassHeliPushMaxStrength)) < 1e-3f);
                EXPECT(out[1].flags == kGrassBenderFlagRustle);
                EXPECT(std::fabs(out[1].pos[2] - 10.0f) < 1e-4f);
                EXPECT(std::fabs(out[1].strength - bw::kGrassHeliRustleMaxStrength) < 1e-3f);
            }

            // Phase 4: Cruise flight (z = 13.5 -> alt = 3.5, true cruise 3.0..3.6) -> ground-projected Rustle only.
            initObj(hind, bw::kGrassVehClassHindHeli, bw::kGrassUnitTypeVehicle, 1u, 0u, 8.0f, 8.0f, 13.5f, 0.0f, 1.0f);
            setHeliRotor(hind, &rotor);
            setHeliFlight(hind, 2u, 1.5f, 1.5f);
            const uint32_t c4 = bw::CollectGrassBenders(&heliLib, &playerLib, out, 16u, &flatWorld);
            EXPECT(c4 == 1u);
            if (c4 == 1u) {
                EXPECT(out[0].flags == kGrassBenderFlagRustle);
                EXPECT(std::fabs(out[0].pos[2] - 10.0f) < 1e-4f);
                EXPECT(std::fabs(out[0].strength - bw::kGrassHeliRustleMaxStrength) < 1e-3f);
            }

            // Phase 4a: Intermediate altitude midpoint (z = 18.5 -> alt = 8.5, midpoint of 6.0..11.0 fade)
            // -> 1 rotor Rustle with half max strength (also verifies stale TakeOff delta is ignored in flightState == 2).
            initObj(hind, bw::kGrassVehClassHindHeli, bw::kGrassUnitTypeVehicle, 1u, 0u, 8.0f, 8.0f, 18.5f, 0.0f, 1.0f);
            setHeliRotor(hind, &rotor);
            setHeliFlight(hind, 2u, 4.5f, 1.5f);
            const uint32_t c4mid = bw::CollectGrassBenders(&heliLib, &playerLib, out, 16u, &flatWorld);
            EXPECT(c4mid == 1u);
            if (c4mid == 1u) {
                EXPECT(out[0].flags == kGrassBenderFlagRustle);
                EXPECT(std::fabs(out[0].pos[2] - 10.0f) < 1e-4f);
                EXPECT(std::fabs(out[0].radius - 6.589f) < 1e-3f);
                EXPECT(std::fabs(out[0].strength - (0.5f * bw::kGrassHeliRustleMaxStrength)) < 1e-3f);
            }

            // Phase 4b: Above 11.0 ceiling (z = 21.5 -> alt = 11.5) -> 0 benders.
            initObj(hind, bw::kGrassVehClassHindHeli, bw::kGrassUnitTypeVehicle, 1u, 0u, 8.0f, 8.0f, 21.5f, 0.0f, 1.0f);
            setHeliRotor(hind, &rotor);
            setHeliFlight(hind, 2u, 1.5f, 1.5f);
            EXPECT(bw::CollectGrassBenders(&heliLib, &playerLib, out, 16u, &flatWorld) == 0u);

            // Edge case: null rotor pointer -> Phase 1 grounded 3-point hull Push only (0 rotor Push/Rustle).
            initObj(hind, bw::kGrassVehClassHindHeli, bw::kGrassUnitTypeVehicle, 1u, 0u, 8.0f, 8.0f, 10.0f, 0.0f, 1.0f);
            setHeliRotor(hind, nullptr);
            const uint32_t cNullRotor = bw::CollectGrassBenders(&heliLib, &playerLib, out, 16u, &flatWorld);
            EXPECT(cNullRotor == 3u);
            if (cNullRotor == 3u) {
                EXPECT(out[0].flags == kGrassBenderFlagPush &&
                       out[1].flags == kGrassBenderFlagPush &&
                       out[2].flags == kGrassBenderFlagPush);
                EXPECT(std::fabs(out[0].radius - 1.183f) < 1e-4f);
                EXPECT(std::fabs(out[0].strength - bw::kGrassBenderVehicleStrength) < 1e-4f);
            }

            // Edge case: rotor with maxRpm == 0 -> Phase 1 grounded 3-point hull Push only (0 rotor Push/Rustle).
            initRotor(rotor, 0.0f, 125.0f);
            setHeliRotor(hind, &rotor);
            const uint32_t cZeroMaxRpm = bw::CollectGrassBenders(&heliLib, &playerLib, out, 16u, &flatWorld);
            EXPECT(cZeroMaxRpm == 3u);
            if (cZeroMaxRpm == 3u) {
                EXPECT(out[0].flags == kGrassBenderFlagPush &&
                       out[1].flags == kGrassBenderFlagPush &&
                       out[2].flags == kGrassBenderFlagPush);
                EXPECT(std::fabs(out[0].radius - 1.183f) < 1e-4f);
                EXPECT(std::fabs(out[0].strength - bw::kGrassBenderVehicleStrength) < 1e-4f);
            }

            // Edge case: landscapeWorld == nullptr -> groundZ == z (altitude == 0), grounded behavior without crash.
            initObj(hind, bw::kGrassVehClassHindHeli, bw::kGrassUnitTypeVehicle, 1u, 0u, 8.0f, 8.0f, 25.0f, 0.0f, 1.0f);
            initRotor(rotor, 100.0f, 125.0f);
            setHeliRotor(hind, &rotor);
            const uint32_t cNullWorld = bw::CollectGrassBenders(&heliLib, &playerLib, out, 16u, nullptr);
            EXPECT(cNullWorld == 5u);
            if (cNullWorld == 5u) {
                EXPECT(out[0].flags == kGrassBenderFlagPush &&
                       out[1].flags == kGrassBenderFlagPush &&
                       out[2].flags == kGrassBenderFlagPush);
                EXPECT(std::fabs(out[0].pos[2] - 25.0f) < 1e-4f);
                EXPECT(std::fabs(out[0].strength - bw::kGrassBenderVehicleStrength) < 1e-4f);
                EXPECT(out[3].flags == kGrassBenderFlagPush);
                EXPECT(std::fabs(out[3].pos[2] - 25.0f) < 1e-4f);
                EXPECT(out[4].flags == kGrassBenderFlagRustle);
                EXPECT(std::fabs(out[4].pos[2] - 25.0f) < 1e-4f);
            }

            // Edge case: non-unit helicopter scale (scale == 1.5f) -> scaled hull points, centerOffset, and rotor radii.
            initObj(hind, bw::kGrassVehClassHindHeli, bw::kGrassUnitTypeVehicle, 1u, 0u, 8.0f, 8.0f, 10.0f, 0.0f, 1.5f);
            initRotor(rotor, 100.0f, 125.0f);
            setHeliRotor(hind, &rotor);
            const uint32_t cScaled = bw::CollectGrassBenders(&heliLib, &playerLib, out, 16u, &flatWorld);
            EXPECT(cScaled == 5u);
            if (cScaled == 5u) {
                EXPECT(out[0].flags == kGrassBenderFlagPush &&
                       out[1].flags == kGrassBenderFlagPush &&
                       out[2].flags == kGrassBenderFlagPush);
                EXPECT(std::fabs(out[0].pos[1] - (8.0f + (-0.5739f - 1.360f) * 1.5f)) < 1e-4f);
                EXPECT(std::fabs(out[1].pos[1] - (8.0f + (-0.5739f) * 1.5f)) < 1e-4f);
                EXPECT(std::fabs(out[2].pos[1] - (8.0f + (-0.5739f + 1.360f) * 1.5f)) < 1e-4f);
                EXPECT(std::fabs(out[0].radius - (1.183f * 1.5f)) < 1e-4f);
                EXPECT(std::fabs(out[1].radius - (1.183f * 1.5f)) < 1e-4f);
                EXPECT(std::fabs(out[2].radius - (1.183f * 1.5f)) < 1e-4f);
                EXPECT(out[3].flags == kGrassBenderFlagPush);
                EXPECT(std::fabs(out[3].pos[0] - 8.0f) < 1e-4f && std::fabs(out[3].pos[1] - 8.0f) < 1e-4f);
                EXPECT(std::fabs(out[3].radius - (4.263f * 1.5f)) < 1e-3f);
                EXPECT(out[4].flags == kGrassBenderFlagRustle);
                EXPECT(std::fabs(out[4].pos[0] - 8.0f) < 1e-4f && std::fabs(out[4].pos[1] - 8.0f) < 1e-4f);
                EXPECT(std::fabs(out[4].radius - (6.589f * 1.5f)) < 1e-3f);
            }
        }

        // Output cap respected (small maxBenders and kMaxSubmittedGrassBenders on both vehicle vector & infantry list).
        EXPECT(bw::CollectGrassBenders(&lib, &playerLib, out, 2u, &flatWorld) == 2u);
        std::vector<const void*> manyVehPtrs(300u, &hummer);
        FakeObjLib manyVehLib{};
        attachVehicleVector(manyVehLib, manyVehPtrs);
        std::vector<BwDx7GrassBender> manyOut(300u);
        EXPECT(bw::CollectGrassBenders(&manyVehLib, &playerLib, manyOut.data(), 300u) == kMaxSubmittedGrassBenders);

        std::vector<const void*> manyInfPtrs(300u, &movingInfantry);
        FakeObjLib manyInfLib{};
        bw::RetailVisibilityNode manyInfHead{};
        std::vector<bw::RetailVisibilityNode> manyInfNodes;
        attachInfantryList(manyInfLib, manyInfHead, manyInfNodes, manyInfPtrs);
        EXPECT(bw::CollectGrassBenders(&manyInfLib, &playerLib, manyOut.data(), 300u) == kMaxSubmittedGrassBenders);

        // Corrupt / malformed vector & list bounds rejected cleanly.
        EXPECT(bw::CollectGrassBenders(nullptr, &playerLib, out, 16u) == 0u);
        EXPECT(bw::CollectGrassBenders(&lib, nullptr, out, 16u) == 0u);
        EXPECT(bw::CollectGrassBenders(&lib, &playerLib, nullptr, 16u) == 0u);
        EXPECT(bw::CollectGrassBenders(&lib, &playerLib, out, 0u) == 0u);

        FakeObjLib badLib{};
        // Inverted begin > end.
        std::memcpy(badLib.bytes + bw::kGrassObjLibVehicleVecBeginOffset, &endAddr, sizeof(endAddr));
        std::memcpy(badLib.bytes + bw::kGrassObjLibVehicleVecEndOffset, &beginAddr, sizeof(beginAddr));
        EXPECT(bw::CollectGrassBenders(&badLib, &playerLib, out, 16u) == 0u);

        // Misaligned begin.
        const uintptr_t misalignedBegin = beginAddr + 1u;
        const uintptr_t misalignedEnd = endAddr + 1u;
        std::memcpy(badLib.bytes + bw::kGrassObjLibVehicleVecBeginOffset, &misalignedBegin, sizeof(misalignedBegin));
        std::memcpy(badLib.bytes + bw::kGrassObjLibVehicleVecEndOffset, &misalignedEnd, sizeof(misalignedEnd));
        EXPECT(bw::CollectGrassBenders(&badLib, &playerLib, out, 16u) == 0u);

        // Unaligned span.
        const uintptr_t badSpanEnd = beginAddr + 6u;
        std::memcpy(badLib.bytes + bw::kGrassObjLibVehicleVecBeginOffset, &beginAddr, sizeof(beginAddr));
        std::memcpy(badLib.bytes + bw::kGrassObjLibVehicleVecEndOffset, &badSpanEnd, sizeof(badSpanEnd));
        EXPECT(bw::CollectGrassBenders(&badLib, &playerLib, out, 16u) == 0u);

        // Oversized vector (> kGrassMaxObjectLibraryEntries).
        const uintptr_t hugeEnd = beginAddr + (bw::kGrassMaxObjectLibraryEntries + 1u) * sizeof(void*);
        std::memcpy(badLib.bytes + bw::kGrassObjLibVehicleVecBeginOffset, &beginAddr, sizeof(beginAddr));
        std::memcpy(badLib.bytes + bw::kGrassObjLibVehicleVecEndOffset, &hugeEnd, sizeof(hugeEnd));
        EXPECT(bw::CollectGrassBenders(&badLib, &playerLib, out, 16u) == 0u);

        // Broken infantry list tail backlink (valid node 0 followed by broken node 1) rolls back
        // ALL infantry benders from the corrupted list while leaving valid vehicles from +0x88/+0x8C intact.
        {
            FakeObjLib badListLib{};
            std::vector<const void*> oneVehPtr = {&hummer};
            attachVehicleVector(badListLib, oneVehPtr);

            bw::RetailVisibilityNode brokenHead{};
            bw::RetailVisibilityNode goodNode{};
            bw::RetailVisibilityNode brokenTail{};
            brokenHead.next = &goodNode;
            brokenHead.prev = &brokenTail;
            goodNode.prev = &brokenHead;
            goodNode.next = &brokenTail;
            goodNode.value = &movingInfantry;
            brokenTail.prev = nullptr; // corrupted backlink on node 1!
            brokenTail.next = &brokenHead;
            brokenTail.value = &movingInfantry2;
            bw::RetailVisibilityList badList{&brokenHead, 2u};
            std::memcpy(badListLib.bytes + bw::kGrassObjLibInfantryListOffset, &badList, sizeof(badList));

            // Should keep 2 Hummer Push benders and roll back the corrupted infantry list.
            EXPECT(bw::CollectGrassBenders(&badListLib, &playerLib, out, 16u) == 2u);
            EXPECT(out[0].flags == kGrassBenderFlagPush && out[1].flags == kGrassBenderFlagPush);

            // Even when cap == 3 is reached on goodNode, tail corruption on node 1 must still be detected and rolled back.
            EXPECT(bw::CollectGrassBenders(&badListLib, &playerLib, out, 3u) == 2u);
            EXPECT(out[0].flags == kGrassBenderFlagPush && out[1].flags == kGrassBenderFlagPush);

            // Also verify non-circular tail (cur != head at end of size) rolls back cleanly.
            brokenTail.prev = &goodNode;
            brokenTail.next = &goodNode; // cycle instead of returning to head!
            EXPECT(bw::CollectGrassBenders(&badListLib, &playerLib, out, 16u) == 2u);
            EXPECT(out[0].flags == kGrassBenderFlagPush && out[1].flags == kGrassBenderFlagPush);
        }

        // Non-finite yaw/scale on a valid ground vehicle gracefully fall back to yaw=0, scale=1.
        {
            FakeObj nanYawVeh{};
            initObj(nanYawVeh, bw::kGrassVehClassHummer, bw::kGrassUnitTypeVehicle, 1u, 0u, 20.0f, 30.0f, 1.0f, nanVal, infVal);
            FakeObjLib nanVehLib{};
            std::vector<const void*> nanVehPtrs = {&nanYawVeh};
            attachVehicleVector(nanVehLib, nanVehPtrs);
            const uint32_t cn = bw::CollectGrassBenders(&nanVehLib, &playerLib, out, 16u);
            EXPECT(cn == 2u);
            if (cn == 2u) {
                // yaw fallback 0 -> fwd = (0, 1), scale fallback 1 -> Hummer center=-0.7697, half=0.488, r=0.876.
                EXPECT(std::fabs(out[0].pos[0] - 20.0f) < 1e-4f);
                EXPECT(std::fabs(out[0].pos[1] - (30.0f - 0.7697f - 0.488f)) < 1e-4f);
                EXPECT(std::fabs(out[1].pos[1] - (30.0f - 0.7697f + 0.488f)) < 1e-4f);
                EXPECT(std::fabs(out[0].radius - 0.876f) < 1e-4f);
                EXPECT(std::fabs(out[0].strength - 2.25f) < 1e-4f);
            }
        }

        // SEH safety: unreadable objectLibrary, unreadable vector buffer, unreadable object entry,
        // and unreadable infantry list head.
        const void* const badLibPtr = reinterpret_cast<const void*>(static_cast<uintptr_t>(0x100u));
        EXPECT(bw::CollectGrassBenders(badLibPtr, &playerLib, out, 16u) == 0u);
        EXPECT(bw::CollectGrassBenders(&lib, badLibPtr, out, 16u) == 0u);

        std::memset(badLib.bytes, 0, sizeof(badLib.bytes));
        const uintptr_t unmappedBegin = 0x1000u;
        const uintptr_t unmappedEnd = unmappedBegin + 4u * sizeof(void*);
        std::memcpy(badLib.bytes + bw::kGrassObjLibVehicleVecBeginOffset, &unmappedBegin, sizeof(unmappedBegin));
        std::memcpy(badLib.bytes + bw::kGrassObjLibVehicleVecEndOffset, &unmappedEnd, sizeof(unmappedEnd));
        EXPECT(bw::CollectGrassBenders(&badLib, &playerLib, out, 16u) == 0u);

        const void* corruptEntryPtrs[2] = { &hummer, reinterpret_cast<const void*>(static_cast<uintptr_t>(0x200u)) };
        const uintptr_t corruptBegin = reinterpret_cast<uintptr_t>(corruptEntryPtrs);
        const uintptr_t corruptEnd = reinterpret_cast<uintptr_t>(corruptEntryPtrs + 2);
        std::memcpy(badLib.bytes + bw::kGrassObjLibVehicleVecBeginOffset, &corruptBegin, sizeof(corruptBegin));
        std::memcpy(badLib.bytes + bw::kGrassObjLibVehicleVecEndOffset, &corruptEnd, sizeof(corruptEnd));
        EXPECT(bw::CollectGrassBenders(&badLib, &playerLib, out, 16u) == 0u);

        std::memset(badLib.bytes, 0, sizeof(badLib.bytes));
        const bw::RetailVisibilityList unmappedList{
            reinterpret_cast<const bw::RetailVisibilityNode*>(static_cast<uintptr_t>(0x1000u)),
            1u
        };
        std::memcpy(badLib.bytes + bw::kGrassObjLibInfantryListOffset, &unmappedList, sizeof(unmappedList));
        EXPECT(bw::CollectGrassBenders(&badLib, &playerLib, out, 16u) == 0u);

        // Container SEH isolation: unmapped infantry list pointer preserves valid vehicle benders,
        // and a corrupt vehicle vector AV rolls back partial vehicle benders while preserving valid infantry.
        {
            FakeObjLib isoLib{};
            std::vector<const void*> oneVehPtr = {&hummer};
            attachVehicleVector(isoLib, oneVehPtr);
            std::memcpy(isoLib.bytes + bw::kGrassObjLibInfantryListOffset, &unmappedList, sizeof(unmappedList));
            const uint32_t cIsoVeh = bw::CollectGrassBenders(&isoLib, &playerLib, out, 16u);
            EXPECT(cIsoVeh == 2u);
            if (cIsoVeh == 2u) {
                EXPECT(out[0].flags == kGrassBenderFlagPush && out[1].flags == kGrassBenderFlagPush);
                EXPECT(std::fabs(out[0].radius - 0.876f) < 1e-4f);
                EXPECT(std::fabs(out[0].strength - 2.25f) < 1e-4f);
            }

            FakeObjLib isoLib2{};
            std::memcpy(isoLib2.bytes + bw::kGrassObjLibVehicleVecBeginOffset, &corruptBegin, sizeof(corruptBegin));
            std::memcpy(isoLib2.bytes + bw::kGrassObjLibVehicleVecEndOffset, &corruptEnd, sizeof(corruptEnd));
            bw::RetailVisibilityNode isoInfHead{};
            std::vector<bw::RetailVisibilityNode> isoInfNodes;
            std::vector<const void*> oneInfPtr = {&movingInfantry};
            attachInfantryList(isoLib2, isoInfHead, isoInfNodes, oneInfPtr);
            const uint32_t cIsoInf = bw::CollectGrassBenders(&isoLib2, &playerLib, out, 16u);
            EXPECT(cIsoInf == 1u);
            if (cIsoInf == 1u) {
                EXPECT(out[0].flags == kGrassBenderFlagRustle);
                EXPECT(std::fabs(out[0].pos[0] - 10.0f) < 1e-4f);
                EXPECT(std::fabs(out[0].pos[1] - 20.0f) < 1e-4f);
            }
        }
    }

    // 4. OnMissionStartFinal reset handler works cleanly even when ActivePause=0 (not installed)
    //    and clears global simTimeSec + lastLandscape without touching ActivePause.
    {
        bw::ResetMissionSimTime();
        EXPECT(bw::GetMissionSimTimeSec() == 0.0f);
        EXPECT(bw::GetObservedLandscapeWorld() == nullptr);
        EXPECT(!bw::IsActivePauseEngaged());
        void* const fakeMission = reinterpret_cast<void*>(0x12340000u);
        bw::NotifyActivePauseMissionStartFinal(fakeMission); // safe no-op when ActivePause=0
        bw::HandleGrassBridgeMissionStartFinal(fakeMission);
        EXPECT(bw::GetMissionSimTimeSec() == 0.0f);
        EXPECT(bw::GetObservedLandscapeWorld() == nullptr);
    }

    // 5. Disabled global config prevents installation cleanly.
    bw::Config disabledCfg{};
    disabledCfg.enabled = false;
    EXPECT(!bw::InstallGrassBridgePatch(disabledCfg));
}

void TestStage6PbrBridgeAndConfig() {
    // 1. [Graphics] HdContent default=true and explicit toggle parsing.
    {
        const bw::Config defCfg = bw::ParseConfigText("");
        EXPECT(defCfg.graphics.hdContent);

        const bw::Config offCfg = bw::ParseConfigText("[Graphics]\nHdContent=0\n");
        EXPECT(!offCfg.graphics.hdContent);

        const bw::Config onCfg = bw::ParseConfigText("[Graphics]\nHdContent=true\n");
        EXPECT(onCfg.graphics.hdContent);
    }

    // 2. .diff3D model stem normalization (strips _h/_m/_l, keeps _ex wrecks).
    {
        EXPECT(bw::NormalizeDiff3dModelStem("Objects\\Units\\Ural\\ural_h.diff3d") == "ural");
        EXPECT(bw::NormalizeDiff3dModelStem("objects/units/btr80/btr80_m.diff3D") == "btr80");
        EXPECT(bw::NormalizeDiff3dModelStem("hummer_l.diff3d") == "hummer");
        EXPECT(bw::NormalizeDiff3dModelStem("Objects\\Units\\Ural\\ural_ex.diff3d") == "ural_ex");
        EXPECT(bw::NormalizeDiff3dModelStem("") == "");
        EXPECT(bw::ComputeDiff3dModelTagHash("Objects\\Units\\Ural\\ural_h.diff3d") ==
               bw::dx7_bridge::HashModelTagAscii("ural", 4u));
        EXPECT(bw::ComputeDiff3dModelTagHash("Objects\\Units\\Ural\\ural_ex.diff3d") !=
               bw::ComputeDiff3dModelTagHash("Objects\\Units\\Ural\\ural_h.diff3d"));
    }

    // 3. Bridge ABI v10 compatibility predicates, ResolveDx7BridgeExports v4..v10 gating,
    //    RenderPassBridgeClient Stage 5.6 + cache-clear + Stage 8 + Stage 9 forwarding, and mission-exit trigger predicate.
    {
        using namespace bw::dx7_bridge;
        EXPECT(kBwDx7BridgeAbiVersion == 11u);
        EXPECT(!IsStage6BridgeAbiCompatible(3u));
        EXPECT(IsStage6BridgeAbiCompatible(4u));
        EXPECT(IsStage6BridgeAbiCompatible(5u));
        EXPECT(IsStage6BridgeAbiCompatible(6u));
        EXPECT(IsStage6BridgeAbiCompatible(7u));
        EXPECT(IsStage6BridgeAbiCompatible(8u));
        EXPECT(IsStage6BridgeAbiCompatible(9u));
        EXPECT(IsStage6BridgeAbiCompatible(10u));
        EXPECT(IsStage5BridgeAbiCompatible(10u));
        EXPECT(IsStage4BridgeAbiCompatible(10u));
        EXPECT(!IsStage56BridgeAbiCompatible(4u));
        EXPECT(IsStage56BridgeAbiCompatible(5u));
        EXPECT(IsStage56BridgeAbiCompatible(6u));
        EXPECT(IsStage56BridgeAbiCompatible(7u));
        EXPECT(IsStage56BridgeAbiCompatible(8u));
        EXPECT(IsStage56BridgeAbiCompatible(9u));
        EXPECT(IsStage56BridgeAbiCompatible(10u));
        EXPECT(!IsCacheClearBridgeAbiCompatible(5u));
        EXPECT(IsCacheClearBridgeAbiCompatible(6u));
        EXPECT(IsCacheClearBridgeAbiCompatible(7u));
        EXPECT(IsCacheClearBridgeAbiCompatible(8u));
        EXPECT(IsCacheClearBridgeAbiCompatible(9u));
        EXPECT(IsCacheClearBridgeAbiCompatible(10u));
        EXPECT(!IsStage8BridgeAbiCompatible(5u));
        EXPECT(!IsStage8BridgeAbiCompatible(6u));
        EXPECT(IsStage8BridgeAbiCompatible(7u));
        EXPECT(IsStage8BridgeAbiCompatible(8u));
        EXPECT(IsStage8BridgeAbiCompatible(9u));
        EXPECT(IsStage8BridgeAbiCompatible(10u));
        EXPECT(!IsStage8CharTagBridgeAbiCompatible(6u));
        EXPECT(!IsStage8CharTagBridgeAbiCompatible(7u));
        EXPECT(IsStage8CharTagBridgeAbiCompatible(8u));
        EXPECT(IsStage8CharTagBridgeAbiCompatible(9u));
        EXPECT(IsStage8CharTagBridgeAbiCompatible(10u));
        EXPECT(!IsStage9VfxBridgeAbiCompatible(8u));
        EXPECT(IsStage9VfxBridgeAbiCompatible(9u));
        EXPECT(IsStage9VfxBridgeAbiCompatible(10u));
        EXPECT(!IsStage9WeatherBridgeAbiCompatible(9u));
        EXPECT(IsStage9WeatherBridgeAbiCompatible(10u));

        // Exercise ResolveDx7BridgeExportsWithLookup gating for ABI v4 vs v5 vs v6 vs v7 vs v8.
        struct AbiGateMock {
            uint32_t reportedAbi = 0u;
            float lastW = 0.0f;
            float lastH = 0.0f;
            uint32_t stampCalls = 0u;
            uint32_t lastStampCount = 0u;
            uint32_t clearCalls = 0u;
            uint32_t clearCacheCalls = 0u;
            uint32_t submitCharCalls = 0u;
            uint64_t lastCharEntityKey = 0u;
            uint32_t evalSocketCalls = 0u;
            uint32_t lastSocketId = 0u;
            uint32_t setCharTagCalls = 0u;
            uint32_t lastCharTag = 0u;
            uint32_t dualPassRecRet = 0u;
            uint32_t submitVfxEventCalls = 0u;
            uint64_t lastVfxEventKey = 0u;
            uint32_t submitVfxEmitterCalls = 0u;
            uint64_t lastVfxEmitterKey = 0u;
            uint32_t setVfxTagCalls = 0u;
            uint32_t lastVfxTag = 0u;
            uint32_t vfxActiveRet = 0u;
            uint32_t submitVfxEventRet = 1u;
            uint32_t submitVfxEmitterRet = 1u;
            uint32_t submitWeatherCalls = 0u;
            uint32_t lastWeatherType = 0u;
            uint32_t submitWeatherRet = 1u;
            int submitCharRet = 1;
            int evalSocketRet = 1;
            std::wstring lastSavePath;
            std::wstring lastLoadPath;
            uint32_t saveRet = 1u;
            uint32_t loadRet = 1u;
        };
        static AbiGateMock s_abi;
        s_abi = AbiGateMock{};

        struct AbiGateFns {
            static uint32_t WINAPI GetAbi() { return s_abi.reportedAbi; }
            static void WINAPI DummyScene(uint32_t) {}
            static void WINAPI DummyPass(uint32_t) {}
            static uint32_t WINAPI DummySkip() { return 0u; }
            static void WINAPI DummyVoid() {}
            static void WINAPI DummyLight(const BwDx7DynamicLight*) {}
            static void WINAPI DummyLoot(const BwDx7LootMarker*, uint32_t) {}
            static void WINAPI DummyBanner(const BwDx7PauseBannerState*) {}
            static void WINAPI DummyOverlay(const BwDx7PauseSegment*, uint32_t, const BwDx7PauseMarker*, uint32_t) {}
            static void WINAPI DummySimTime(float) {}
            static void WINAPI DummyBenders(const BwDx7GrassBender*, uint32_t) {}
            static void WINAPI DummyModelTag(uint32_t) {}
            static void WINAPI DummyTexTag(void*, const char*) {}
            static void WINAPI OnSetBounds(float w, float h) { s_abi.lastW = w; s_abi.lastH = h; }
            static void WINAPI OnSubmitStamps(const BwDx7BlastStamp* st, uint32_t c) {
                ++s_abi.stampCalls;
                s_abi.lastStampCount = st ? c : 0u;
            }
            static void WINAPI OnClearMask() { ++s_abi.clearCalls; }
            static uint32_t WINAPI OnSaveMask(const wchar_t* p) {
                s_abi.lastSavePath = p ? p : L"";
                return s_abi.saveRet;
            }
            static uint32_t WINAPI OnLoadMask(const wchar_t* p) {
                s_abi.lastLoadPath = p ? p : L"";
                return s_abi.loadRet;
            }
            static void WINAPI OnClearAssetCaches() { ++s_abi.clearCacheCalls; }
            static int WINAPI OnSubmitSkinnedChar(const BwSkinnedCharDrawDesc* d) {
                ++s_abi.submitCharCalls;
                s_abi.lastCharEntityKey = d ? d->entityKey : 0u;
                return s_abi.submitCharRet;
            }
            static int WINAPI OnEvalCharSocket(
                uint64_t entityKey,
                uint32_t,
                uint32_t,
                float,
                uint32_t socketId,
                float outMatrix16[16]
            ) {
                ++s_abi.evalSocketCalls;
                s_abi.lastCharEntityKey = entityKey;
                s_abi.lastSocketId = socketId;
                if (outMatrix16) {
                    for (int i = 0; i < 16; ++i) outMatrix16[i] = (i % 5 == 0) ? 1.0f : 0.0f;
                    outMatrix16[12] = 0.75f;
                }
                return s_abi.evalSocketRet;
            }

            static void WINAPI OnSetCharVanillaTag(uint32_t enabled) {
                ++s_abi.setCharTagCalls;
                s_abi.lastCharTag = enabled;
            }
            static uint32_t WINAPI OnIsDualPassRecording() {
                return s_abi.dualPassRecRet;
            }
            static uint32_t WINAPI OnSubmitVfxEvent(const BwDx7VfxEvent* evt) {
                ++s_abi.submitVfxEventCalls;
                s_abi.lastVfxEventKey = evt ? evt->eventKey : 0u;
                return s_abi.submitVfxEventRet;
            }
            static uint32_t WINAPI OnSubmitVfxEmitter(const BwDx7VfxEmitter* em) {
                ++s_abi.submitVfxEmitterCalls;
                s_abi.lastVfxEmitterKey = em ? em->emitterKey : 0u;
                return s_abi.submitVfxEmitterRet;
            }
            static void WINAPI OnSetVfxVanillaTag(uint32_t enabled) {
                ++s_abi.setVfxTagCalls;
                s_abi.lastVfxTag = enabled;
            }
            static uint32_t WINAPI OnIsVfxActive() {
                return s_abi.vfxActiveRet;
            }
            static uint32_t WINAPI OnSubmitWeather(const BwDx7WeatherState* st) {
                ++s_abi.submitWeatherCalls;
                s_abi.lastWeatherType = st ? st->weatherType : 0u;
                return s_abi.submitWeatherRet;
            }

            static FARPROC Lookup(HMODULE, const char* name) noexcept {
                if (std::strcmp(name, kExportGetAbiVersion) == 0) return reinterpret_cast<FARPROC>(&GetAbi);
                if (std::strcmp(name, kExportSetSceneMode) == 0) return reinterpret_cast<FARPROC>(&DummyScene);
                if (std::strcmp(name, kExportSetPassTag) == 0) return reinterpret_cast<FARPROC>(&DummyPass);
                if (std::strcmp(name, kExportShouldSkipStockShadowRtt) == 0) return reinterpret_cast<FARPROC>(&DummySkip);
                if (std::strcmp(name, kExportMarkWorldGeometryEnd) == 0) return reinterpret_cast<FARPROC>(&DummyVoid);
                if (std::strcmp(name, kExportMarkWorldEnd) == 0) return reinterpret_cast<FARPROC>(&DummyVoid);
                if (std::strcmp(name, kExportSubmitLight) == 0) return reinterpret_cast<FARPROC>(&DummyLight);
                if (std::strcmp(name, kExportSubmitLootMarkers) == 0) return reinterpret_cast<FARPROC>(&DummyLoot);
                if (std::strcmp(name, kExportSetPauseBanner) == 0) return reinterpret_cast<FARPROC>(&DummyBanner);
                if (std::strcmp(name, kExportSubmitPauseOverlay) == 0) return reinterpret_cast<FARPROC>(&DummyOverlay);
                if (std::strcmp(name, kExportSetSimTime) == 0) return reinterpret_cast<FARPROC>(&DummySimTime);
                if (std::strcmp(name, kExportSubmitGrassBenders) == 0) return reinterpret_cast<FARPROC>(&DummyBenders);
                if (std::strcmp(name, kExportSetModelTag) == 0) return reinterpret_cast<FARPROC>(&DummyModelTag);
                if (std::strcmp(name, kExportTagTextureSurface) == 0) return reinterpret_cast<FARPROC>(&DummyTexTag);
                if (std::strcmp(name, kExportSetMapBounds) == 0) return reinterpret_cast<FARPROC>(&OnSetBounds);
                if (std::strcmp(name, kExportSubmitBlastStamps) == 0) return reinterpret_cast<FARPROC>(&OnSubmitStamps);
                if (std::strcmp(name, kExportClearBlastMask) == 0) return reinterpret_cast<FARPROC>(&OnClearMask);
                if (std::strcmp(name, kExportSaveBlastMask) == 0) return reinterpret_cast<FARPROC>(&OnSaveMask);
                if (std::strcmp(name, kExportLoadBlastMask) == 0) return reinterpret_cast<FARPROC>(&OnLoadMask);
                if (std::strcmp(name, kExportClearAssetCaches) == 0) return reinterpret_cast<FARPROC>(&OnClearAssetCaches);
                if (std::strcmp(name, kExportSubmitSkinnedChar) == 0) return reinterpret_cast<FARPROC>(&OnSubmitSkinnedChar);
                if (std::strcmp(name, kExportEvalCharSocket) == 0) return reinterpret_cast<FARPROC>(&OnEvalCharSocket);
                if (std::strcmp(name, kExportSetCharVanillaTag) == 0) return reinterpret_cast<FARPROC>(&OnSetCharVanillaTag);
                if (std::strcmp(name, kExportIsDualPassRecording) == 0) return reinterpret_cast<FARPROC>(&OnIsDualPassRecording);
                if (std::strcmp(name, kExportSubmitVfxEvent) == 0) return reinterpret_cast<FARPROC>(&OnSubmitVfxEvent);
                if (std::strcmp(name, kExportSubmitVfxEmitter) == 0) return reinterpret_cast<FARPROC>(&OnSubmitVfxEmitter);
                if (std::strcmp(name, kExportSetVfxVanillaTag) == 0) return reinterpret_cast<FARPROC>(&OnSetVfxVanillaTag);
                if (std::strcmp(name, kExportIsVfxActive) == 0) return reinterpret_cast<FARPROC>(&OnIsVfxActive);
                if (std::strcmp(name, kExportSubmitWeather) == 0) return reinterpret_cast<FARPROC>(&OnSubmitWeather);
                return nullptr;
            }
            static HMODULE QueryV4() noexcept { return reinterpret_cast<HMODULE>(static_cast<uintptr_t>(0x5604u)); }
            static HMODULE QueryV5() noexcept { return reinterpret_cast<HMODULE>(static_cast<uintptr_t>(0x5605u)); }
            static HMODULE QueryV6() noexcept { return reinterpret_cast<HMODULE>(static_cast<uintptr_t>(0x5606u)); }
            static HMODULE QueryV7() noexcept { return reinterpret_cast<HMODULE>(static_cast<uintptr_t>(0x5607u)); }
            static HMODULE QueryV8() noexcept { return reinterpret_cast<HMODULE>(static_cast<uintptr_t>(0x5608u)); }
            static HMODULE QueryV9() noexcept { return reinterpret_cast<HMODULE>(static_cast<uintptr_t>(0x5609u)); }
            static HMODULE QueryV10() noexcept { return reinterpret_cast<HMODULE>(static_cast<uintptr_t>(0x560Au)); }
            static bw::Dx7BridgeDispatch ResolveViaLookup(HMODULE m) noexcept {
                return bw::ResolveDx7BridgeExportsWithLookup(m, &Lookup);
            }
        };

        const auto fakeMod = reinterpret_cast<HMODULE>(static_cast<uintptr_t>(0x5600u));

        // ABI v4: Stage 4/5/6 exports resolve, Stage 5.6 and cache-clear exports stay gated off (nullptr).
        s_abi.reportedAbi = 4u;
        const bw::Dx7BridgeDispatch d4 = bw::ResolveDx7BridgeExportsWithLookup(fakeMod, &AbiGateFns::Lookup);
        EXPECT(d4.setSceneMode != nullptr);
        EXPECT(d4.markWorldEnd != nullptr);
        EXPECT(d4.submitGrassBenders != nullptr);
        EXPECT(d4.setModelTag != nullptr);
        EXPECT(d4.tagTextureSurface != nullptr);
        EXPECT(d4.setMapBounds == nullptr);
        EXPECT(d4.submitBlastStamps == nullptr);
        EXPECT(d4.clearBlastMask == nullptr);
        EXPECT(d4.saveBlastMask == nullptr);
        EXPECT(d4.loadBlastMask == nullptr);
        EXPECT(d4.clearAssetCaches == nullptr);

        // RenderPassBridgeClient on ABI v4 safely no-ops and returns false for Save/Load.
        bw::RenderPassBridgeClient v4Client(&AbiGateFns::QueryV4, &AbiGateFns::ResolveViaLookup);
        BwDx7BlastStamp stamp{{12.0f, 34.0f}, 3.5f, 0.9f, 42u, kBlastStampFlagFire};
        v4Client.SetMapBounds(256.0f, 256.0f);
        v4Client.SubmitBlastStamps(&stamp, 1u);
        v4Client.ClearBlastMask();
        v4Client.ClearAssetCaches();
        EXPECT(!v4Client.SaveBlastMask(L"test.sav.bwscorch"));
        EXPECT(!v4Client.LoadBlastMask(L"test.sav.bwscorch"));
        EXPECT(s_abi.lastW == 0.0f && s_abi.stampCalls == 0u && s_abi.clearCalls == 0u && s_abi.clearCacheCalls == 0u);

        // ABI v5: Stage 5.6 exports resolve, while ABI v6 clearAssetCaches stays gated off (nullptr).
        s_abi.reportedAbi = 5u;
        const bw::Dx7BridgeDispatch d5 = bw::ResolveDx7BridgeExportsWithLookup(fakeMod, &AbiGateFns::Lookup);
        EXPECT(d5.setModelTag != nullptr);
        EXPECT(d5.tagTextureSurface != nullptr);
        EXPECT(d5.setMapBounds != nullptr);
        EXPECT(d5.submitBlastStamps != nullptr);
        EXPECT(d5.clearBlastMask != nullptr);
        EXPECT(d5.saveBlastMask != nullptr);
        EXPECT(d5.loadBlastMask != nullptr);
        EXPECT(d5.clearAssetCaches == nullptr);

        bw::RenderPassBridgeClient v5Client(&AbiGateFns::QueryV5, &AbiGateFns::ResolveViaLookup);
        v5Client.SetMapBounds(512.0f, 384.0f);
        EXPECT(std::fabs(s_abi.lastW - 512.0f) < 1e-5f);
        EXPECT(std::fabs(s_abi.lastH - 384.0f) < 1e-5f);

        v5Client.SubmitBlastStamps(nullptr, 1u);
        v5Client.SubmitBlastStamps(&stamp, 0u);
        EXPECT(s_abi.stampCalls == 0u);
        v5Client.SubmitBlastStamps(&stamp, 1u);
        EXPECT(s_abi.stampCalls == 1u && s_abi.lastStampCount == 1u);

        v5Client.ClearBlastMask();
        EXPECT(s_abi.clearCalls == 1u);

        v5Client.ClearAssetCaches();
        EXPECT(s_abi.clearCacheCalls == 0u);

        EXPECT(!v5Client.SaveBlastMask(nullptr));
        EXPECT(!v5Client.SaveBlastMask(L""));
        EXPECT(!v5Client.LoadBlastMask(nullptr));
        EXPECT(!v5Client.LoadBlastMask(L""));
        EXPECT(s_abi.lastSavePath.empty() && s_abi.lastLoadPath.empty());

        s_abi.saveRet = 1u;
        s_abi.loadRet = 1u;
        EXPECT(v5Client.SaveBlastMask(L"SaveGames\\q.sav.bwscorch"));
        EXPECT(s_abi.lastSavePath == L"SaveGames\\q.sav.bwscorch");
        EXPECT(v5Client.LoadBlastMask(L"SaveGames\\q.sav.bwscorch"));
        EXPECT(s_abi.lastLoadPath == L"SaveGames\\q.sav.bwscorch");

        s_abi.saveRet = 0u;
        s_abi.loadRet = 0u;
        EXPECT(!v5Client.SaveBlastMask(L"SaveGames\\fail.sav.bwscorch"));
        EXPECT(!v5Client.LoadBlastMask(L"SaveGames\\fail.sav.bwscorch"));

        // ABI v6: bw_dx7_clear_asset_caches resolves, while Stage 8 exports stay gated off (nullptr).
        s_abi.reportedAbi = 6u;
        const bw::Dx7BridgeDispatch d6 = bw::ResolveDx7BridgeExportsWithLookup(fakeMod, &AbiGateFns::Lookup);
        EXPECT(d6.clearAssetCaches != nullptr);
        EXPECT(d6.submitSkinnedChar == nullptr);
        EXPECT(d6.evalCharSocket == nullptr);

        bw::RenderPassBridgeClient v6Client(&AbiGateFns::QueryV6, &AbiGateFns::ResolveViaLookup);
        const bw::RenderPassBridgeClient& constV6Client = v6Client;
        constV6Client.ClearAssetCaches();
        EXPECT(s_abi.clearCacheCalls == 1u);
        constV6Client.ClearAssetCaches();
        EXPECT(s_abi.clearCacheCalls == 2u);

        BwSkinnedCharDrawDesc charDesc{};
        charDesc.structSize = sizeof(BwSkinnedCharDrawDesc);
        charDesc.entityKey = 0xCAFEBABEull;
        float sockMat[16]{};
        EXPECT(!constV6Client.SubmitSkinnedChar(&charDesc));
        EXPECT(!constV6Client.EvalCharSocket(0xCAFEBABEull, 0u, 123u, 0.5f, 0u, sockMat));
        EXPECT(s_abi.submitCharCalls == 0u && s_abi.evalSocketCalls == 0u);

        // ABI v7: Stage 8 exports resolve and dispatch with structSize / null validation,
        // while ABI v8 dual-pass vanilla char tag exports stay gated off (nullptr).
        s_abi.reportedAbi = 7u;
        const bw::Dx7BridgeDispatch d7 = bw::ResolveDx7BridgeExportsWithLookup(fakeMod, &AbiGateFns::Lookup);
        EXPECT(d7.clearAssetCaches != nullptr);
        EXPECT(d7.submitSkinnedChar != nullptr);
        EXPECT(d7.evalCharSocket != nullptr);
        EXPECT(d7.setCharVanillaTag == nullptr);
        EXPECT(d7.isDualPassRecording == nullptr);

        bw::RenderPassBridgeClient v7Client(&AbiGateFns::QueryV7, &AbiGateFns::ResolveViaLookup);
        EXPECT(!v7Client.IsDualPassRecording());
        EXPECT(!v7Client.PushCharVanillaTag(true));
        v7Client.RestoreCharVanillaTag(false);
        EXPECT(s_abi.setCharTagCalls == 0u);
        EXPECT(!v7Client.SubmitSkinnedChar(nullptr));
        BwSkinnedCharDrawDesc badDesc = charDesc;
        badDesc.structSize = 16u;
        EXPECT(!v7Client.SubmitSkinnedChar(&badDesc));
        EXPECT(!v7Client.EvalCharSocket(0xCAFEBABEull, 0u, 123u, 0.5f, 0u, nullptr));
        EXPECT(s_abi.submitCharCalls == 0u && s_abi.evalSocketCalls == 0u);

        s_abi.submitCharRet = 1;
        s_abi.evalSocketRet = 1;
        EXPECT(v7Client.SubmitSkinnedChar(&charDesc));
        EXPECT(s_abi.submitCharCalls == 1u && s_abi.lastCharEntityKey == 0xCAFEBABEull);
        EXPECT(v7Client.EvalCharSocket(0xCAFEBABEull, 0u, 123u, 0.5f, 1u, sockMat));
        EXPECT(s_abi.evalSocketCalls == 1u && s_abi.lastSocketId == 1u);
        EXPECT(std::fabs(sockMat[12] - 0.75f) < 1e-5f);

        s_abi.submitCharRet = 0;
        s_abi.evalSocketRet = 0;
        EXPECT(!v7Client.SubmitSkinnedChar(&charDesc));
        EXPECT(!v7Client.EvalCharSocket(0xCAFEBABEull, 0u, 123u, 0.5f, 0u, sockMat));

        // ABI v8: bw_dx7_set_char_vanilla_tag & bw_dx7_is_dual_pass_recording resolve and dispatch,
        // while ABI v9 Stage 9 VFX exports stay gated off (nullptr).
        s_abi.reportedAbi = 8u;
        const bw::Dx7BridgeDispatch d8 = bw::ResolveDx7BridgeExportsWithLookup(fakeMod, &AbiGateFns::Lookup);
        EXPECT(d8.setCharVanillaTag != nullptr);
        EXPECT(d8.isDualPassRecording != nullptr);
        EXPECT(d8.submitVfxEvent == nullptr);
        EXPECT(d8.submitVfxEmitter == nullptr);
        EXPECT(d8.setVfxVanillaTag == nullptr);
        EXPECT(d8.isVfxActive == nullptr);

        bw::RenderPassBridgeClient v8Client(&AbiGateFns::QueryV8, &AbiGateFns::ResolveViaLookup);
        s_abi.dualPassRecRet = 0u;
        EXPECT(!v8Client.IsDualPassRecording());
        s_abi.dualPassRecRet = 1u;
        EXPECT(v8Client.IsDualPassRecording());
        const bool prevTag = v8Client.PushCharVanillaTag(true);
        EXPECT(!prevTag);
        EXPECT(s_abi.setCharTagCalls == 1u && s_abi.lastCharTag == 1u);
        const bool prevNested = v8Client.PushCharVanillaTag(true);
        EXPECT(prevNested);
        v8Client.RestoreCharVanillaTag(prevNested);
        EXPECT(s_abi.lastCharTag == 1u);
        v8Client.RestoreCharVanillaTag(prevTag);
        EXPECT(s_abi.lastCharTag == 0u);

        // ABI v8 degrades gracefully to safe no-ops for Stage 9 VFX helpers.
        BwDx7VfxEvent vfxEvt{};
        vfxEvt.structSize = sizeof(BwDx7VfxEvent);
        vfxEvt.eventKey = 0x1122334455667788ull;
        BwDx7VfxEmitter vfxEm{};
        vfxEm.structSize = sizeof(BwDx7VfxEmitter);
        vfxEm.emitterKey = 0x99AABBCCull;
        EXPECT(!v8Client.IsVfxActive());
        EXPECT(!v8Client.SubmitVfxEvent(vfxEvt));
        EXPECT(!v8Client.SubmitVfxEmitter(vfxEm));
        v8Client.SetVfxVanillaTag(true);
        EXPECT(s_abi.submitVfxEventCalls == 0u && s_abi.submitVfxEmitterCalls == 0u && s_abi.setVfxTagCalls == 0u);

        // ABI v9: all 4 Stage 9 VFX exports resolve, validate structSize, and dispatch cleanly,
        // while ABI v10 bw_dx7_submit_weather stays gated off (nullptr).
        s_abi.reportedAbi = 9u;
        const bw::Dx7BridgeDispatch d9 = bw::ResolveDx7BridgeExportsWithLookup(fakeMod, &AbiGateFns::Lookup);
        EXPECT(d9.submitVfxEvent != nullptr);
        EXPECT(d9.submitVfxEmitter != nullptr);
        EXPECT(d9.setVfxVanillaTag != nullptr);
        EXPECT(d9.isVfxActive != nullptr);
        EXPECT(d9.submitWeather == nullptr);

        bw::RenderPassBridgeClient v9Client(&AbiGateFns::QueryV9, &AbiGateFns::ResolveViaLookup);
        BwDx7WeatherState weatherSt{};
        weatherSt.structSize = sizeof(BwDx7WeatherState);
        weatherSt.weatherType = kWeatherTypeRain;
        weatherSt.intensity = 1.0f;
        EXPECT(!v9Client.SubmitWeather(weatherSt));
        EXPECT(s_abi.submitWeatherCalls == 0u);
        s_abi.vfxActiveRet = 0u;
        EXPECT(!v9Client.IsVfxActive());
        s_abi.vfxActiveRet = 1u;
        EXPECT(v9Client.IsVfxActive());

        BwDx7VfxEvent badVfxEvt = vfxEvt;
        badVfxEvt.structSize = 16u;
        BwDx7VfxEmitter badVfxEm = vfxEm;
        badVfxEm.structSize = 16u;
        EXPECT(!v9Client.SubmitVfxEvent(badVfxEvt));
        EXPECT(!v9Client.SubmitVfxEmitter(badVfxEm));
        EXPECT(s_abi.submitVfxEventCalls == 0u && s_abi.submitVfxEmitterCalls == 0u);

        s_abi.submitVfxEventRet = 1u;
        s_abi.submitVfxEmitterRet = 1u;
        EXPECT(v9Client.SubmitVfxEvent(vfxEvt));
        EXPECT(s_abi.submitVfxEventCalls == 1u && s_abi.lastVfxEventKey == 0x1122334455667788ull);
        EXPECT(v9Client.SubmitVfxEmitter(vfxEm));
        EXPECT(s_abi.submitVfxEmitterCalls == 1u && s_abi.lastVfxEmitterKey == 0x99AABBCCull);

        s_abi.submitVfxEventRet = 0u;
        s_abi.submitVfxEmitterRet = 0u;
        EXPECT(!v9Client.SubmitVfxEvent(vfxEvt));
        EXPECT(!v9Client.SubmitVfxEmitter(vfxEm));

        // Direct SetVfxVanillaTag and nested RAII ScopedVfxVanillaTag scoping.
        v9Client.SetVfxVanillaTag(false);
        EXPECT(s_abi.lastVfxTag == 0u);
        {
            bw::ScopedVfxVanillaTag outerTag(v9Client, true);
            EXPECT(s_abi.lastVfxTag == 1u);
            {
                bw::ScopedVfxVanillaTag innerTag(v9Client, true);
                EXPECT(s_abi.lastVfxTag == 1u);
                {
                    bw::ScopedVfxVanillaTag tempOff(v9Client, false);
                    EXPECT(s_abi.lastVfxTag == 0u);
                }
                EXPECT(s_abi.lastVfxTag == 1u);
            }
            EXPECT(s_abi.lastVfxTag == 1u);
        }
        EXPECT(s_abi.lastVfxTag == 0u);

        // ABI v10: bw_dx7_submit_weather resolves, validates structSize, and dispatches cleanly.
        s_abi.reportedAbi = 10u;
        const bw::Dx7BridgeDispatch d10 = bw::ResolveDx7BridgeExportsWithLookup(fakeMod, &AbiGateFns::Lookup);
        EXPECT(d10.submitWeather != nullptr);
        bw::RenderPassBridgeClient v10Client(&AbiGateFns::QueryV10, &AbiGateFns::ResolveViaLookup);
        BwDx7WeatherState badWeatherSt = weatherSt;
        badWeatherSt.structSize = 32u;
        EXPECT(!v10Client.SubmitWeather(badWeatherSt));
        EXPECT(s_abi.submitWeatherCalls == 0u);
        s_abi.submitWeatherRet = 1u;
        EXPECT(v10Client.SubmitWeather(weatherSt));
        EXPECT(s_abi.submitWeatherCalls == 1u && s_abi.lastWeatherType == kWeatherTypeRain);
        s_abi.submitWeatherRet = 0u;
        EXPECT(!v10Client.SubmitWeather(weatherSt));
        EXPECT(s_abi.submitWeatherCalls == 2u);

        // 4. Mission-exit trigger predicate for per-level D3D11 asset cache clearing.
        void* const m1 = reinterpret_cast<void*>(static_cast<uintptr_t>(0x10010u));
        void* const m2 = reinterpret_cast<void*>(static_cast<uintptr_t>(0x20020u));
        EXPECT(!bw::ShouldClearAssetCachesOnMissionLifecycle(nullptr, nullptr));
        EXPECT(!bw::ShouldClearAssetCachesOnMissionLifecycle(nullptr, m1));
        EXPECT(!bw::ShouldClearAssetCachesOnMissionLifecycle(m1, m1));
        EXPECT(bw::ShouldClearAssetCachesOnMissionLifecycle(m1, nullptr));
        EXPECT(bw::ShouldClearAssetCachesOnMissionLifecycle(m1, m2));

        // Verify MissionTracker callback sequence: Tick 1 (nullptr->m1) does NOT clear,
        // mission exit (m1->nullptr) clears once, mission swap (m2->m1) clears once.
        static uint32_t s_missionCacheClearCount = 0u;
        s_missionCacheClearCount = 0u;
        auto onMissionLifecycle = [](void* prev, void* cur) {
            if (bw::ShouldClearAssetCachesOnMissionLifecycle(prev, cur)) {
                ++s_missionCacheClearCount;
            }
        };
        bw::ResetTrackedMission();
        EXPECT(bw::RegisterMissionLifecycleCallback(onMissionLifecycle));
        bw::TrackMissionTick(m1);
        EXPECT(s_missionCacheClearCount == 0u);
        bw::TrackMissionTick(m1);
        EXPECT(s_missionCacheClearCount == 0u);
        bw::TrackMissionEnded(m1);
        EXPECT(s_missionCacheClearCount == 1u);
        bw::TrackMissionEnded(m1);
        EXPECT(s_missionCacheClearCount == 1u);
        bw::TrackMissionTick(m2);
        EXPECT(s_missionCacheClearCount == 1u);
        bw::TrackMissionTick(m1);
        EXPECT(s_missionCacheClearCount == 2u);
        bw::UnregisterMissionLifecycleCallback(onMissionLifecycle);
        bw::ResetTrackedMission();
    }
}

void TestStage56BlastCutoutLogic() {
    // 1. Msvc6StringByVal ABI & SEH-safe extraction.
    {
        static_assert(sizeof(bw::Msvc6StringByVal) == 16, "Msvc6StringByVal size");
        static_assert(std::is_trivially_copyable_v<bw::Msvc6StringByVal>, "POD");
        static_assert(std::is_standard_layout_v<bw::Msvc6StringByVal>, "standard layout");

        const char* validStr = "SaveGames\\QuickSave.sav";
        bw::Msvc6StringByVal good{0u, validStr, static_cast<uint32_t>(std::strlen(validStr)), 32u};
        std::string extracted = "stale";
        EXPECT(bw::ExtractMsvc6StringSafe(good, extracted));
        EXPECT(extracted == "SaveGames\\QuickSave.sav");

        // Null pointer rejected and clears output.
        bw::Msvc6StringByVal nullStr{0u, nullptr, 10u, 16u};
        EXPECT(!bw::ExtractMsvc6StringSafe(nullStr, extracted));
        EXPECT(extracted.empty());

        // Empty length rejected.
        bw::Msvc6StringByVal emptyStr{0u, validStr, 0u, 16u};
        extracted = "stale";
        EXPECT(!bw::ExtractMsvc6StringSafe(emptyStr, extracted));
        EXPECT(extracted.empty());

        // Exact max boundary (4096) succeeds; 4097 rejected.
        std::string maxBuf(bw::kMsvc6StringMaxLen, 'a');
        bw::Msvc6StringByVal maxStr{0u, maxBuf.c_str(), bw::kMsvc6StringMaxLen, bw::kMsvc6StringMaxLen};
        EXPECT(bw::ExtractMsvc6StringSafe(maxStr, extracted));
        EXPECT(extracted.size() == bw::kMsvc6StringMaxLen);

        bw::Msvc6StringByVal overStr{0u, maxBuf.c_str(), bw::kMsvc6StringMaxLen + 1u, bw::kMsvc6StringMaxLen + 1u};
        EXPECT(!bw::ExtractMsvc6StringSafe(overStr, extracted));
        EXPECT(extracted.empty());

        // Unreadable pointer safely caught by SEH without crashing.
        bw::Msvc6StringByVal badPtr{0u, reinterpret_cast<const char*>(static_cast<uintptr_t>(0x100u)), 16u, 32u};
        EXPECT(!bw::ExtractMsvc6StringSafe(badPtr, extracted));
        EXPECT(extracted.empty());
    }

    // 2. ResolveSidecarPathW: relative, absolute, normalization, and traversal rejection.
    {
        const std::wstring baseDir = L"C:\\Games\\SoA";
        const std::wstring baseDirSlash = L"C:\\Games\\SoA\\";

        EXPECT(bw::ResolveSidecarPathW("SaveGames\\QuickSave.sav", baseDir) ==
               L"C:\\Games\\SoA\\SaveGames\\QuickSave.sav.bwscorch");
        EXPECT(bw::ResolveSidecarPathW("SaveGames\\QuickSave.sav", baseDirSlash) ==
               L"C:\\Games\\SoA\\SaveGames\\QuickSave.sav.bwscorch");
        EXPECT(bw::ResolveSidecarPathW("./SaveGames/Slot 1.sav", baseDir) ==
               L"C:\\Games\\SoA\\SaveGames\\Slot 1.sav.bwscorch");
        EXPECT(bw::ResolveSidecarPathW("SaveGames\\QuickSave.sav", L"") ==
               L"SaveGames\\QuickSave.sav.bwscorch");

        // Absolute paths stay intact regardless of baseDir.
        EXPECT(bw::ResolveSidecarPathW("D:\\MySaves\\mission03.sav", baseDir) ==
               L"D:\\MySaves\\mission03.sav.bwscorch");
        EXPECT(bw::ResolveSidecarPathW("D:/MySaves/mission03.sav", baseDir) ==
               L"D:\\MySaves\\mission03.sav.bwscorch");
        EXPECT(bw::ResolveSidecarPathW("\\\\server\\share\\s1.sav", baseDir) ==
               L"\\\\server\\share\\s1.sav.bwscorch");

        // Empty, whitespace, directory-only, embedded NUL, and ".." traversal paths rejected.
        EXPECT(bw::ResolveSidecarPathW("", baseDir).empty());
        EXPECT(bw::ResolveSidecarPathW("   \t ", baseDir).empty());
        EXPECT(bw::ResolveSidecarPathW("SaveGames\\", baseDir).empty());
        EXPECT(bw::ResolveSidecarPathW("..", baseDir).empty());
        EXPECT(bw::ResolveSidecarPathW("..\\evil.sav", baseDir).empty());
        EXPECT(bw::ResolveSidecarPathW("SaveGames\\..\\..\\evil.sav", baseDir).empty());
        EXPECT(bw::ResolveSidecarPathW("SaveGames/../evil.sav", baseDir).empty());
        EXPECT(bw::ResolveSidecarPathW("SaveGames\\sub\\..", baseDir).empty());
        EXPECT(bw::ResolveSidecarPathW("C:relative_drive.sav", baseDir).empty());
        EXPECT(bw::ResolveSidecarPathW("SaveGames\\evil.sav:stream", baseDir).empty());
        EXPECT(bw::ResolveSidecarPathW("\\root_relative.sav", baseDir).empty());
        EXPECT(bw::ResolveSidecarPathW(std::string_view("a.sav\0b.sav", 11u), baseDir).empty());
    }

    // 3. BlastFxTracker: explosion dedup per (fxPtr, startTime), fire movement+interval throttle,
    //    wraparound handling, bounded eviction, and Reset().
    {
        bw::BlastFxTracker tracker;
        const void* const ex1 = reinterpret_cast<const void*>(static_cast<uintptr_t>(0x10001000u));
        const void* const fire1 = reinterpret_cast<const void*>(static_cast<uintptr_t>(0x20002000u));

        // Invalid inputs rejected.
        EXPECT(!tracker.ShouldStamp(bw::BlastFxKind::Ex01, nullptr, 100u, 150u, 10.0f, 20.0f));
        EXPECT(!tracker.ShouldStamp(
            bw::BlastFxKind::Ex01, ex1, 100u, 150u, std::numeric_limits<float>::quiet_NaN(), 20.0f));

        // Explosion stamps once per (fxPtr, startTime), skips duplicates, re-allows on new startTime.
        EXPECT(tracker.ShouldStamp(bw::BlastFxKind::Ex01, ex1, 1000u, 1016u, 50.0f, 60.0f));
        EXPECT(!tracker.ShouldStamp(bw::BlastFxKind::Ex01, ex1, 1000u, 1032u, 50.0f, 60.0f));
        EXPECT(!tracker.ShouldStamp(bw::BlastFxKind::Ex01, ex1, 1000u, 1500u, 55.0f, 65.0f));
        EXPECT(tracker.ShouldStamp(bw::BlastFxKind::Ex01, ex1, 2000u, 2016u, 55.0f, 65.0f));
        EXPECT(!tracker.ShouldStamp(bw::BlastFxKind::Ex01, ex1, 2000u, 2032u, 55.0f, 65.0f));

        // Fire stamps on first active tick (monotonic curTime within a single active lifetime).
        EXPECT(tracker.ShouldStamp(bw::BlastFxKind::Fire01, fire1, 500u, 516u, 100.0f, 100.0f));
        // Movement >= 0.75m but < 250ms elapsed skipped.
        EXPECT(!tracker.ShouldStamp(bw::BlastFxKind::Fire01, fire1, 500u, 700u, 101.0f, 100.0f));
        // Stationary fire skipped even after >= 250ms.
        EXPECT(!tracker.ShouldStamp(bw::BlastFxKind::Fire01, fire1, 500u, 900u, 100.0f, 100.0f));
        // Movement < 0.75m skipped even after >= 250ms.
        EXPECT(!tracker.ShouldStamp(bw::BlastFxKind::Fire01, fire1, 500u, 1000u, 100.70f, 100.0f));
        // Movement >= 0.75m AND >= 250ms elapsed re-stamps!
        EXPECT(tracker.ShouldStamp(bw::BlastFxKind::Fire01, fire1, 500u, 1050u, 100.80f, 100.0f));
        // Immediately after re-stamp, same spot is throttled again.
        EXPECT(!tracker.ShouldStamp(bw::BlastFxKind::Fire01, fire1, 500u, 1400u, 100.80f, 100.0f));

        // Wraparound timer handling on FireShape01:
        const void* const fireWrap = reinterpret_cast<const void*>(static_cast<uintptr_t>(0x20003000u));
        EXPECT(tracker.ShouldStamp(bw::BlastFxKind::FireShape01, fireWrap, 1u, 0xFFFFFFF0u, 10.0f, 10.0f));
        // 32ms across wrap (0xFFFFFFF0 -> 0x00000010): throttled despite >= 0.75m move.
        EXPECT(!tracker.ShouldStamp(bw::BlastFxKind::FireShape01, fireWrap, 1u, 0x00000010u, 12.0f, 10.0f));
        // 512ms across wrap (0xFFFFFFF0 -> 0x000001F0): allowed when moved >= 0.75m.
        EXPECT(tracker.ShouldStamp(bw::BlastFxKind::FireShape01, fireWrap, 1u, 0x000001F0u, 12.0f, 10.0f));

        // Recycled fire with new startTime re-stamps immediately.
        EXPECT(tracker.ShouldStamp(bw::BlastFxKind::FireShape01, fireWrap, 2u, 0x000001F5u, 12.0f, 10.0f));

        // Retail LIFO heap recycling with identical static startTime == 0:
        // (a) Explicit Remove(fxPtr) on expiry allows immediate re-stamp for both explosions & fires.
        const void* const recycledEx = reinterpret_cast<const void*>(static_cast<uintptr_t>(0x20004000u));
        const void* const recycledFire = reinterpret_cast<const void*>(static_cast<uintptr_t>(0x20005000u));
        EXPECT(tracker.ShouldStamp(bw::BlastFxKind::Ex01, recycledEx, 0u, 16u, 30.0f, 40.0f));
        EXPECT(!tracker.ShouldStamp(bw::BlastFxKind::Ex01, recycledEx, 0u, 32u, 30.0f, 40.0f));
        const size_t sizeBeforeRemove = tracker.Size();
        tracker.Remove(recycledEx);
        EXPECT(tracker.Size() + 1u == sizeBeforeRemove);
        // Safe no-ops for null / absent pointers.
        tracker.Remove(nullptr);
        tracker.Remove(recycledEx);
        EXPECT(tracker.ShouldStamp(bw::BlastFxKind::Ex01, recycledEx, 0u, 16u, 30.0f, 40.0f));
        EXPECT(!tracker.ShouldStamp(bw::BlastFxKind::Ex01, recycledEx, 0u, 32u, 30.0f, 40.0f));
        EXPECT(!tracker.ShouldStamp(bw::BlastFxKind::Ex01, recycledEx, 0u, 48u, 30.0f, 40.0f));

        // (b) Non-wraparound curTime rewind (48 -> 16) with identical startTime == 0 detects
        //     recycled/restarted explosion even without explicit Remove.
        EXPECT(tracker.ShouldStamp(bw::BlastFxKind::Ex01, recycledEx, 0u, 16u, 35.0f, 45.0f));
        EXPECT(!tracker.ShouldStamp(bw::BlastFxKind::Ex01, recycledEx, 0u, 32u, 35.0f, 45.0f));

        // (c) Recycled Fire01 with identical startTime == 0 via Remove and via curTime rewind
        //     stamps immediately even within < 0.75m and < 250ms of the previous instance.
        EXPECT(tracker.ShouldStamp(bw::BlastFxKind::Fire01, recycledFire, 0u, 16u, 70.0f, 80.0f));
        EXPECT(!tracker.ShouldStamp(bw::BlastFxKind::Fire01, recycledFire, 0u, 400u, 70.1f, 80.0f));
        tracker.Remove(recycledFire);
        EXPECT(tracker.ShouldStamp(bw::BlastFxKind::Fire01, recycledFire, 0u, 16u, 70.1f, 80.0f));
        EXPECT(!tracker.ShouldStamp(bw::BlastFxKind::Fire01, recycledFire, 0u, 200u, 70.2f, 80.0f));
        // curTime rewind (200 -> 16) without explicit Remove resets fire entry & stamps immediately.
        EXPECT(tracker.ShouldStamp(bw::BlastFxKind::Fire01, recycledFire, 0u, 16u, 70.2f, 80.0f));
        EXPECT(!tracker.ShouldStamp(bw::BlastFxKind::Fire01, recycledFire, 0u, 32u, 70.2f, 80.0f));

        // Reset clears all entries and allows previous explosion to stamp again.
        tracker.Reset();
        EXPECT(tracker.Size() == 0u);
        EXPECT(tracker.ShouldStamp(bw::BlastFxKind::Ex01, ex1, 1000u, 1016u, 50.0f, 60.0f));

        // Bounded eviction caps size at kBlastFxTrackerMaxEntries (4096) even with interleaved Remove calls.
        tracker.Reset();
        for (size_t i = 0u; i < bw::kBlastFxTrackerMaxEntries + 64u; ++i) {
            const void* ptr = reinterpret_cast<const void*>(static_cast<uintptr_t>(0x30000000u + i * 16u));
            EXPECT(tracker.ShouldStamp(bw::BlastFxKind::ShellHit, ptr, 10u, 20u, 1.0f, 2.0f));
            if ((i % 256u) == 128u) {
                const void* prevPtr = reinterpret_cast<const void*>(static_cast<uintptr_t>(0x30000000u + (i - 1u) * 16u));
                tracker.Remove(prevPtr);
            }
        }
        EXPECT(tracker.Size() == bw::kBlastFxTrackerMaxEntries);
    }

    // 4. ComputeBlastStamp: per-class radii/flags, fallbacks, radiusScale, and aerial attenuation.
    {
        BwDx7BlastStamp st{};

        // Ex01 with fallback effectSize (0 -> 1.5): baseRadius = 1.35 + 1.5*1.15 = 3.075.
        EXPECT(bw::ComputeBlastStamp(
            bw::BlastFxKind::Ex01, 40.0f, 80.0f, 10.0f, 10.0f, 0.0f, 1.0f, 777u, st));
        EXPECT(std::fabs(st.pos[0] - 40.0f) < 1e-5f);
        EXPECT(std::fabs(st.pos[1] - 80.0f) < 1e-5f);
        EXPECT(std::fabs(st.radius - 3.075f) < 1e-4f);
        EXPECT(std::fabs(st.strength - 1.00f) < 1e-5f);
        EXPECT(st.seed == 777u);
        EXPECT(st.flags == 0u);

        // ExpPart01 with size=2.0 -> 1.20 + 1.90 = 3.10, strength 0.95, flags 0.
        EXPECT(bw::ComputeBlastStamp(
            bw::BlastFxKind::ExpPart01, 1.0f, 2.0f, 5.0f, 5.0f, 2.0f, 1.0f, 11u, st));
        EXPECT(std::fabs(st.radius - 3.10f) < 1e-4f);
        EXPECT(std::fabs(st.strength - 0.95f) < 1e-5f);
        EXPECT(st.flags == 0u);

        // ShellHit with fallback NaN -> size=1.0 -> 0.95 + 0.85 = 1.80, strength 0.90.
        EXPECT(bw::ComputeBlastStamp(
            bw::BlastFxKind::ShellHit, 1.0f, 2.0f, 5.0f, 5.0f,
            std::numeric_limits<float>::quiet_NaN(), 1.0f, 12u, st));
        EXPECT(std::fabs(st.radius - 1.80f) < 1e-4f);
        EXPECT(std::fabs(st.strength - 0.90f) < 1e-5f);
        EXPECT(st.flags == 0u);

        // FireShape01 with size=1.0 -> 1.80, strength 0.85, fire flag set.
        EXPECT(bw::ComputeBlastStamp(
            bw::BlastFxKind::FireShape01, 1.0f, 2.0f, 5.0f, 5.0f, 1.0f, 1.0f, 13u, st));
        EXPECT(std::fabs(st.radius - 1.80f) < 1e-4f);
        EXPECT(std::fabs(st.strength - 0.85f) < 1e-5f);
        EXPECT(st.flags == bw::dx7_bridge::kBlastStampFlagFire);

        // Fire01 with size=1.0 -> 1.60, strength 0.80, fire flag set.
        EXPECT(bw::ComputeBlastStamp(
            bw::BlastFxKind::Fire01, 1.0f, 2.0f, 5.0f, 5.0f, 1.0f, 1.0f, 14u, st));
        EXPECT(std::fabs(st.radius - 1.60f) < 1e-4f);
        EXPECT(std::fabs(st.strength - 0.80f) < 1e-5f);
        EXPECT(st.flags == bw::dx7_bridge::kBlastStampFlagFire);

        // radiusScale scaling (2.0x) and upper clamp (10.0 -> 3.0x).
        EXPECT(bw::ComputeBlastStamp(
            bw::BlastFxKind::ShellHit, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 2.0f, 15u, st));
        EXPECT(std::fabs(st.radius - 3.60f) < 1e-4f);

        EXPECT(bw::ComputeBlastStamp(
            bw::BlastFxKind::ShellHit, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 10.0f, 16u, st));
        EXPECT(std::fabs(st.radius - 5.40f) < 1e-4f);

        // Below-ground z < groundZ clamps heightAbove to 0 (no amplification).
        EXPECT(bw::ComputeBlastStamp(
            bw::BlastFxKind::ShellHit, 0.0f, 0.0f, 3.0f, 10.0f, 1.0f, 1.0f, 17u, st));
        EXPECT(std::fabs(st.radius - 1.80f) < 1e-4f);
        EXPECT(std::fabs(st.strength - 0.90f) < 1e-5f);

        // Aerial attenuation: mid-air (heightAbove = baseRadius * 0.7 -> atten = 0.5).
        // Ex01 size=2.0 -> baseRadius = 1.35 + 2.30 = 3.65, heightAbove = 3.65 * 0.7 = 2.555.
        EXPECT(bw::ComputeBlastStamp(
            bw::BlastFxKind::Ex01, 0.0f, 0.0f, 12.555f, 10.0f, 2.0f, 1.0f, 18u, st));
        EXPECT(std::fabs(st.radius - 1.825f) < 1e-3f);
        EXPECT(std::fabs(st.strength - 0.50f) < 1e-3f);

        // High airburst (heightAbove >= baseRadius * 1.4) cleanly culled.
        EXPECT(!bw::ComputeBlastStamp(
            bw::BlastFxKind::Ex01, 0.0f, 0.0f, 25.0f, 10.0f, 2.0f, 1.0f, 19u, st));

        // Near-cutoff airburst failing finalRadius < 0.35 or strength*atten < 0.10 culled.
        EXPECT(!bw::ComputeBlastStamp(
            bw::BlastFxKind::Fire01, 0.0f, 0.0f, 12.1f, 10.0f, 1.0f, 1.0f, 20u, st));

        // Non-finite position rejected.
        EXPECT(!bw::ComputeBlastStamp(
            bw::BlastFxKind::Ex01, std::numeric_limits<float>::infinity(), 0.0f, 0.0f, 0.0f, 1.5f, 1.0f, 21u, st));
    }

    // 5. BlastLifecycleCoordinator: LoadMission(isSavegame) vs OnMissionStartFinal & MissionLifecycle handshake.
    {
        bw::BlastLifecycleCoordinator coord;
        void* const m1 = reinterpret_cast<void*>(static_cast<uintptr_t>(0x41000000u));
        void* const m2 = reinterpret_cast<void*>(static_cast<uintptr_t>(0x42000000u));

        // Savegame load with valid sidecar preserves across trailing OnMissionStartFinal AND initial mission enter.
        coord.BeginLoad(true);
        EXPECT(!coord.IsSkipNextMissionStartClearArmed());
        coord.EndLoad(m1, true, true);
        EXPECT(coord.IsSkipNextMissionStartClearArmed());

        // Trailing OnMissionStartFinal consumes skipNextMissionStartClear and preserves sidecar.
        EXPECT(!coord.ShouldClearOnMissionStartFinal(m1));
        EXPECT(!coord.IsSkipNextMissionStartClearArmed());

        // First Mission::Tick transition (nullptr -> m1) also preserves the loaded sidecar once.
        EXPECT(!coord.ShouldClearOnMissionLifecycle(nullptr, m1));

        // Subsequent in-place OnMissionStartFinal (no savegame load) clears normally.
        EXPECT(coord.ShouldClearOnMissionStartFinal(m1));

        // Mission exit (m1 -> nullptr) always clears.
        EXPECT(coord.ShouldClearOnMissionLifecycle(m1, nullptr));
        // No-op same-mission call does not clear.
        EXPECT(!coord.ShouldClearOnMissionLifecycle(m1, m1));

        // Fresh mission load (isSavegame == 0) never skips clear even if sidecarLoaded flag were passed.
        coord.BeginLoad(false);
        coord.EndLoad(m1, true, true);
        EXPECT(!coord.IsSkipNextMissionStartClearArmed());
        EXPECT(coord.ShouldClearOnMissionStartFinal(m1));
        EXPECT(coord.ShouldClearOnMissionLifecycle(nullptr, m1));

        // Savegame load where sidecar was missing (sidecarLoaded == false) clears cleanly.
        coord.BeginLoad(true);
        coord.EndLoad(m1, true, false);
        EXPECT(!coord.IsSkipNextMissionStartClearArmed());
        EXPECT(coord.ShouldClearOnMissionStartFinal(m1));

        // Failed savegame load never skips clear.
        coord.BeginLoad(true);
        coord.EndLoad(m1, false, true);
        EXPECT(!coord.IsSkipNextMissionStartClearArmed());
        EXPECT(coord.ShouldClearOnMissionStartFinal(m1));

        // Mission exit while armed always clears and disarms skipNextMissionStartClear.
        coord.BeginLoad(true);
        coord.EndLoad(m1, true, true);
        EXPECT(coord.IsSkipNextMissionStartClearArmed());
        EXPECT(coord.ShouldClearOnMissionLifecycle(m1, nullptr));
        EXPECT(!coord.IsSkipNextMissionStartClearArmed());
        EXPECT(coord.ShouldClearOnMissionStartFinal(m1));

        // Switching directly to a DIFFERENT mission (m2 != m1) while armed clears and disarms.
        coord.BeginLoad(true);
        coord.EndLoad(m1, true, true);
        EXPECT(coord.ShouldClearOnMissionLifecycle(m1, m2));
        EXPECT(!coord.IsSkipNextMissionStartClearArmed());

        // Reset disarms everything.
        coord.BeginLoad(true);
        coord.EndLoad(m1, true, true);
        coord.Reset();
        EXPECT(!coord.IsSkipNextMissionStartClearArmed());
        EXPECT(coord.ShouldClearOnMissionStartFinal(m1));
    }

    // 6. Disabled global config prevents installation cleanly.
    {
        bw::Config disabledCfg{};
        disabledCfg.enabled = false;
        EXPECT(!bw::InstallBlastCutoutPatch(disabledCfg));
    }
}

#ifdef BW_ENABLE_CAPTURE_AB
void TestCaptureDevLogic() {
    // 1. [Capture] config parsing, defaults, clamping 1..254, and NeedsMissionTracker gating.
    {
        const bw::Config defaults = bw::ParseConfigText("");
        EXPECT(defaults.captureEnabled == false);
        EXPECT(defaults.captureSpawnVehicleKey == VK_F8);

        const bw::Config enabledCustom = bw::ParseConfigText(
            "[Capture]\n"
            "Enabled = 1\n"
            "SpawnVehicleKey = 117\n"
        );
        EXPECT(enabledCustom.captureEnabled == true);
        EXPECT(enabledCustom.captureSpawnVehicleKey == VK_F6);

        const bw::Config clampLow = bw::ParseConfigText("[Capture]\nSpawnVehicleKey = 0\n");
        EXPECT(clampLow.captureSpawnVehicleKey == 1);

        const bw::Config clampNeg = bw::ParseConfigText("[Capture]\nSpawnVehicleKey = -50\n");
        EXPECT(clampNeg.captureSpawnVehicleKey == 1);

        const bw::Config clampHigh = bw::ParseConfigText("[Capture]\nSpawnVehicleKey = 999\n");
        EXPECT(clampHigh.captureSpawnVehicleKey == 254);

        const bw::Config exactMin = bw::ParseConfigText("[Capture]\nSpawnVehicleKey = 1\n");
        EXPECT(exactMin.captureSpawnVehicleKey == 1);

        const bw::Config exactMax = bw::ParseConfigText("[Capture]\nSpawnVehicleKey = 254\n");
        EXPECT(exactMax.captureSpawnVehicleKey == 254);

        const bw::Config malformed = bw::ParseConfigText(
            "[Capture]\n"
            "Enabled = maybe\n"
            "SpawnVehicleKey = F8\n"
        );
        EXPECT(malformed.captureEnabled == false);
        EXPECT(malformed.captureSpawnVehicleKey == VK_F8);

        // NeedsMissionTracker must return true solely because captureEnabled=true.
        bw::Config minimal{};
        minimal.cameraExpandLimits = false;
        minimal.cameraFixZoomDrift = false;
        minimal.cameraFastMultiplier = 1.0f;
        minimal.activePause = false;
        minimal.pathfinding.enabled = false;
        minimal.graphics.dynamicLights = false;
        minimal.controls.lootHighlight = false;
        minimal.captureEnabled = false;
        EXPECT(!bw::NeedsMissionTracker(minimal));
        minimal.captureEnabled = true;
        EXPECT(bw::NeedsMissionTracker(minimal));
    }

    // 2. ShouldSuppressCaptureFKey: layout-independent VK_F1..VK_F12 suppression + Alt+F4 exemption.
    {
        const LPARAM noAlt = 0;
        const LPARAM altDown = static_cast<LPARAM>(1u << 29);
        const UINT keyMsgs[4] = {WM_KEYDOWN, WM_KEYUP, WM_SYSKEYDOWN, WM_SYSKEYUP};

        // Disabled mode suppresses nothing.
        for (UINT msg : keyMsgs) {
            for (WPARAM vk = VK_F1; vk <= VK_F12; ++vk) {
                EXPECT(!bw::ShouldSuppressCaptureFKey(false, msg, vk, noAlt));
                EXPECT(!bw::ShouldSuppressCaptureFKey(false, msg, vk, altDown));
            }
        }

        // Enabled mode suppresses all VK_F1..VK_F12 across all 4 key message types EXCEPT Alt+F4.
        for (UINT msg : keyMsgs) {
            for (WPARAM vk = VK_F1; vk <= VK_F12; ++vk) {
                EXPECT(bw::ShouldSuppressCaptureFKey(true, msg, vk, noAlt));
                const bool isAltF4 =
                    (msg == WM_SYSKEYDOWN || msg == WM_SYSKEYUP) && vk == VK_F4;
                EXPECT(bw::ShouldSuppressCaptureFKey(true, msg, vk, altDown) == !isAltF4);
            }
        }

        // Explicit Alt+F4 checks: WM_SYSKEYDOWN/WM_SYSKEYUP + bit 29 exempt; plain F4 suppressed.
        EXPECT(!bw::ShouldSuppressCaptureFKey(true, WM_SYSKEYDOWN, VK_F4, altDown));
        EXPECT(!bw::ShouldSuppressCaptureFKey(true, WM_SYSKEYUP, VK_F4, altDown));
        EXPECT(bw::ShouldSuppressCaptureFKey(true, WM_KEYDOWN, VK_F4, noAlt));
        EXPECT(bw::ShouldSuppressCaptureFKey(true, WM_KEYUP, VK_F4, noAlt));
        EXPECT(bw::ShouldSuppressCaptureFKey(true, WM_KEYDOWN, VK_F4, altDown));
        EXPECT(bw::ShouldSuppressCaptureFKey(true, WM_SYSKEYDOWN, VK_F4, noAlt));

        // F10 (arrives as WM_SYSKEYDOWN/WM_SYSKEYUP without Alt) is suppressed cleanly.
        EXPECT(bw::ShouldSuppressCaptureFKey(true, WM_SYSKEYDOWN, VK_F10, noAlt));
        EXPECT(bw::ShouldSuppressCaptureFKey(true, WM_SYSKEYUP, VK_F10, noAlt));

        // Non-F-keys and non-key messages are never suppressed.
        EXPECT(!bw::ShouldSuppressCaptureFKey(true, WM_KEYDOWN, VK_ESCAPE, noAlt));
        EXPECT(!bw::ShouldSuppressCaptureFKey(true, WM_KEYDOWN, 'W', noAlt));
        EXPECT(!bw::ShouldSuppressCaptureFKey(true, WM_KEYDOWN, VK_F1 - 1, noAlt));
        EXPECT(!bw::ShouldSuppressCaptureFKey(true, WM_KEYDOWN, VK_F12 + 1, noAlt));
        EXPECT(!bw::ShouldSuppressCaptureFKey(true, WM_CHAR, VK_F8, noAlt));
        EXPECT(!bw::ShouldSuppressCaptureFKey(true, WM_MOUSEMOVE, VK_F8, noAlt));
    }

    // 3. ShouldTriggerCaptureSpawnKey: non-autorepeat edge trigger, Alt+F4 exclusion, custom keys.
    {
        const LPARAM fresh = 0;
        const LPARAM repeat = static_cast<LPARAM>(1u << 30);
        const LPARAM altDown = static_cast<LPARAM>(1u << 29);

        EXPECT(bw::ShouldTriggerCaptureSpawnKey(true, VK_F8, WM_KEYDOWN, VK_F8, fresh));
        EXPECT(bw::ShouldTriggerCaptureSpawnKey(true, VK_F8, WM_SYSKEYDOWN, VK_F8, fresh));
        EXPECT(!bw::ShouldTriggerCaptureSpawnKey(true, VK_F8, WM_KEYDOWN, VK_F8, repeat));
        EXPECT(!bw::ShouldTriggerCaptureSpawnKey(true, VK_F8, WM_KEYUP, VK_F8, fresh));
        EXPECT(!bw::ShouldTriggerCaptureSpawnKey(true, VK_F8, WM_SYSKEYUP, VK_F8, fresh));
        EXPECT(!bw::ShouldTriggerCaptureSpawnKey(true, VK_F8, WM_KEYDOWN, VK_F9, fresh));
        EXPECT(!bw::ShouldTriggerCaptureSpawnKey(false, VK_F8, WM_KEYDOWN, VK_F8, fresh));
        EXPECT(!bw::ShouldTriggerCaptureSpawnKey(true, VK_F4, WM_SYSKEYDOWN, VK_F4, altDown));
        EXPECT(bw::ShouldTriggerCaptureSpawnKey(true, 'K', WM_KEYDOWN, 'K', fresh));
    }

    // 4. 19-vehicle table, strict exclusions (2, 7, 10, 22), cycle wrap, no-advance on fail, reset.
    {
        EXPECT(bw::kCaptureVehicleCount == 19u);
        EXPECT(bw::kCaptureVehicles.size() == 19u);

        const uint32_t expectedIds[19] = {
            0u, 1u, 3u, 4u, 5u, 6u, 8u, 9u, 11u, 12u, 13u, 14u, 15u, 16u, 17u, 18u, 19u, 20u, 21u
        };
        std::set<uint32_t> seenIds;
        for (size_t i = 0u; i < bw::kCaptureVehicleCount; ++i) {
            EXPECT(bw::kCaptureVehicles[i].templateId == expectedIds[i]);
            EXPECT(bw::kCaptureVehicles[i].name != nullptr && bw::kCaptureVehicles[i].name[0] != '\0');
            EXPECT(std::string(bw::kCaptureVehicles[i].name).find("\xE2\x80\x94") == std::string::npos);
            EXPECT(seenIds.insert(bw::kCaptureVehicles[i].templateId).second);
        }
        // Strictly exclude aircraft (2, 10, 22) and motorcycle (7).
        EXPECT(seenIds.find(2u) == seenIds.end());
        EXPECT(seenIds.find(7u) == seenIds.end());
        EXPECT(seenIds.find(10u) == seenIds.end());
        EXPECT(seenIds.find(22u) == seenIds.end());

        bw::CaptureVehicleCycle cycle{};
        EXPECT(cycle.CurrentIndex() == 0u);
        EXPECT(cycle.Current().templateId == 0u);

        // Failed spawn must NOT advance index.
        cycle.RecordSpawnResult(false);
        EXPECT(cycle.CurrentIndex() == 0u);
        EXPECT(cycle.Current().templateId == 0u);

        // Full 19-vehicle traversal wraps cleanly back to 0.
        for (size_t i = 0u; i < bw::kCaptureVehicleCount; ++i) {
            EXPECT(cycle.CurrentIndex() == i);
            EXPECT(cycle.Current().templateId == expectedIds[i]);
            cycle.RecordSpawnResult(false);
            EXPECT(cycle.CurrentIndex() == i);
            cycle.RecordSpawnResult(true);
        }
        EXPECT(cycle.CurrentIndex() == 0u);
        EXPECT(cycle.Current().templateId == 0u);

        // Advance partway then reset (mission lifecycle change).
        cycle.RecordSpawnResult(true);
        cycle.RecordSpawnResult(true);
        cycle.RecordSpawnResult(true);
        EXPECT(cycle.CurrentIndex() == 3u);
        EXPECT(cycle.Current().templateId == 4u); // BTR-80
        cycle.Reset();
        EXPECT(cycle.CurrentIndex() == 0u);
        EXPECT(cycle.Current().templateId == 0u); // Hummer
    }

    // 5. ExtractGroundPickPoint: first hitObj == nullptr wins, ignores objects & invalid inputs.
    {
        int fakeUnit = 1;
        int fakeBuilding = 2;
        const bw::PickEntry mixed[4] = {
            {10.0f, 20.0f, 1.0f, &fakeUnit},
            {15.0f, 25.0f, 2.0f, &fakeBuilding},
            {123.5f, 456.25f, 3.0f, nullptr},
            {999.0f, 888.0f, 4.0f, nullptr},
        };
        float gx = -1.0f, gy = -1.0f;
        EXPECT(bw::ExtractGroundPickPoint(mixed, mixed + 4, gx, gy));
        EXPECT(std::fabs(gx - 123.5f) < 1e-5f);
        EXPECT(std::fabs(gy - 456.25f) < 1e-5f);

        // Only objects hit -> returns false.
        const bw::PickEntry objectsOnly[2] = {
            {10.0f, 20.0f, 1.0f, &fakeUnit},
            {15.0f, 25.0f, 2.0f, &fakeBuilding},
        };
        EXPECT(!bw::ExtractGroundPickPoint(objectsOnly, objectsOnly + 2, gx, gy));

        // Non-finite ground hit skipped in favor of next finite ground hit.
        const bw::PickEntry nanThenGood[2] = {
            {std::numeric_limits<float>::quiet_NaN(), 20.0f, 0.0f, nullptr},
            {77.0f, 88.0f, 1.0f, nullptr},
        };
        EXPECT(bw::ExtractGroundPickPoint(nanThenGood, nanThenGood + 2, gx, gy));
        EXPECT(std::fabs(gx - 77.0f) < 1e-5f && std::fabs(gy - 88.0f) < 1e-5f);

        // Null / empty / inverted / misaligned pointers rejected cleanly.
        EXPECT(!bw::ExtractGroundPickPoint(nullptr, mixed + 1, gx, gy));
        EXPECT(!bw::ExtractGroundPickPoint(mixed, nullptr, gx, gy));
        EXPECT(!bw::ExtractGroundPickPoint(mixed, mixed, gx, gy));
        EXPECT(!bw::ExtractGroundPickPoint(mixed + 2, mixed + 1, gx, gy));
        const auto* misalignedEnd = reinterpret_cast<const bw::PickEntry*>(
            reinterpret_cast<const uint8_t*>(mixed) + 5u);
        EXPECT(!bw::ExtractGroundPickPoint(mixed, misalignedEnd, gx, gy));
    }

    // 6. ClientCursorToDesignSpace conversion (stock 800x600 and widescreen).
    {
        float dx = 0.0f, dy = 0.0f;
        EXPECT(bw::ClientCursorToDesignSpace(960, 540, 1920, 1080, 1066.6667f, 600.0f, dx, dy));
        EXPECT(std::fabs(dx - 533.33335f) < 1e-3f);
        EXPECT(std::fabs(dy - 300.0f) < 1e-3f);

        EXPECT(bw::ClientCursorToDesignSpace(400, 300, 800, 600, 800.0f, 600.0f, dx, dy));
        EXPECT(std::fabs(dx - 400.0f) < 1e-5f);
        EXPECT(std::fabs(dy - 300.0f) < 1e-5f);

        // Out-of-bounds and invalid dimensions rejected cleanly.
        EXPECT(!bw::ClientCursorToDesignSpace(-1, 100, 1920, 1080, 800.0f, 600.0f, dx, dy));
        EXPECT(!bw::ClientCursorToDesignSpace(1920, 100, 1920, 1080, 800.0f, 600.0f, dx, dy));
        EXPECT(!bw::ClientCursorToDesignSpace(100, -1, 1920, 1080, 800.0f, 600.0f, dx, dy));
        EXPECT(!bw::ClientCursorToDesignSpace(100, 1080, 1920, 1080, 800.0f, 600.0f, dx, dy));
        EXPECT(!bw::ClientCursorToDesignSpace(0, 0, 0, 600, 800.0f, 600.0f, dx, dy));
        EXPECT(!bw::ClientCursorToDesignSpace(0, 0, 800, 600, 0.0f, 600.0f, dx, dy));
    }

    // 7. Disabled config prevents installation cleanly.
    {
        bw::Config disabledCapture{};
        disabledCapture.enabled = true;
        disabledCapture.captureEnabled = false;
        EXPECT(!bw::InstallCaptureDevPatch(disabledCapture));

        bw::Config disabledAll{};
        disabledAll.enabled = false;
        disabledAll.captureEnabled = true;
        EXPECT(!bw::InstallCaptureDevPatch(disabledAll));
    }
}
#endif // BW_ENABLE_CAPTURE_AB

void TestStage8CharKeyHashAndBinaryLoaders() {
    // 1. Canonical CharKeyHash & NormalizeCharKey tests.
    {
        const uint32_t hHead = bw::CharKeyHash("head13");
        EXPECT(hHead != 0u);
        EXPECT(bw::CharKeyHash("characters\\human\\head13.png") == hHead);
        EXPECT(bw::CharKeyHash("characters/human/HEAD13.DDS") == hHead);
        EXPECT(bw::CharKeyHash("HEAD13.diff3D") == hHead);
        EXPECT(bw::CharKeyHash("Head13") == hHead);
        EXPECT(bw::NormalizeCharKey("characters\\human\\Head13.PNG") == "head13");

        const uint32_t hWalk = bw::CharKeyHash("GEHEN_JOGGEN");
        EXPECT(hWalk != 0u);
        EXPECT(bw::CharKeyHash("objects\\Characters\\Con_Mann\\GEHEN_JOGGEN.diff3D") == hWalk);
        EXPECT(bw::CharKeyHash("gehen_joggen.bwanim") == hWalk);
        EXPECT(hWalk != hHead);

        // Multi-dot filenames strip only the final extension.
        EXPECT(bw::NormalizeCharKey("dir/hero.v2.png") == "hero.v2");
        EXPECT(bw::CharKeyHash("dir\\HERO.V2.dds") == bw::CharKeyHash("hero.v2.png"));

        // Empty or degenerate keys return 0.
        EXPECT(bw::CharKeyHash("") == 0u);
        EXPECT(bw::CharKeyHash("foo/") == 0u);
        EXPECT(bw::CharKeyHash("foo\\bar\\") == 0u);
        EXPECT(bw::CharKeyHash(".png") == 0u);
        EXPECT(bw::CharKeyHash("characters/human/.dds") == 0u);
        EXPECT(bw::NormalizeCharKey(".dds").empty());
    }

    auto makeIdentityBone = [](int32_t parent, float tx, float ty, float tz, uint32_t nameHash) {
        bw::BwSkeletonBone b{};
        b.parentIndex = parent;
        const bw::BwMat4 id = bw::BwMat4Identity();
        std::memcpy(b.invBindMatrix, id.m, sizeof(b.invBindMatrix));
        b.bindPos[0] = tx;
        b.bindPos[1] = ty;
        b.bindPos[2] = tz;
        b.bindRot[3] = 1.0f;
        b.bindScale[0] = 1.0f;
        b.bindScale[1] = 1.0f;
        b.bindScale[2] = 1.0f;
        b.nameHash = nameHash;
        return b;
    };

    auto serializeMesh = [](
        const bw::BwSkinnedMeshHeader& hdr,
        const std::vector<bw::BwSkinnedVertex>& verts,
        const std::vector<uint32_t>& indices,
        const std::vector<bw::BwSkinnedSubmesh>& subs,
        const std::vector<bw::BwSkeletonBone>& bones,
        const std::vector<bw::BwMeshSocket>& socks
    ) {
        std::vector<uint8_t> buf;
        auto append = [&](const void* src, size_t n) {
            if (n == 0u) return;
            const size_t oldSize = buf.size();
            buf.resize(oldSize + n);
            std::memcpy(buf.data() + oldSize, src, n);
        };
        append(&hdr, sizeof(hdr));
        append(verts.data(), verts.size() * sizeof(bw::BwSkinnedVertex));
        append(indices.data(), indices.size() * sizeof(uint32_t));
        append(subs.data(), subs.size() * sizeof(bw::BwSkinnedSubmesh));
        append(bones.data(), bones.size() * sizeof(bw::BwSkeletonBone));
        append(socks.data(), socks.size() * sizeof(bw::BwMeshSocket));
        return buf;
    };

    // Build a valid 3-bone, 2-submesh, 3-socket mesh.
    std::vector<bw::BwSkinnedVertex> verts(4);
    for (size_t i = 0u; i < verts.size(); ++i) {
        verts[i].pos[0] = static_cast<float>(i);
        verts[i].normal[2] = 1.0f;
        verts[i].tangent[0] = 1.0f;
        verts[i].tangent[3] = 1.0f;
        verts[i].joints[0] = static_cast<uint8_t>(i % 3u);
        verts[i].weights[0] = 255u;
    }
    const std::vector<uint32_t> indices = {0u, 1u, 2u, 1u, 2u, 3u};
    const std::vector<bw::BwSkinnedSubmesh> subs = {
        {0u, 3u, static_cast<uint32_t>(bw::BwCharMaterialSlot::Body)},
        {3u, 3u, static_cast<uint32_t>(bw::BwCharMaterialSlot::Head)},
    };
    std::vector<bw::BwSkeletonBone> bones = {
        makeIdentityBone(-1, 0.0f, 0.0f, 0.0f, bw::CharKeyHash("pelvis")),
        makeIdentityBone(0, 0.0f, 0.0f, 1.0f, bw::CharKeyHash("spine")),
        makeIdentityBone(1, 0.5f, 0.0f, 0.5f, bw::CharKeyHash("hand_r")),
    };
    // Set inverse bind matrices matching bind translations so bind pose produces identity skin matrices.
    bones[1].invBindMatrix[14] = -1.0f;
    bones[2].invBindMatrix[12] = -0.5f;
    bones[2].invBindMatrix[14] = -1.5f;

    std::vector<bw::BwMeshSocket> socks(3);
    const bw::BwMat4 idMat = bw::BwMat4Identity();
    socks[0].socketId = static_cast<uint32_t>(bw::BwCharSocketId::WeaponRight);
    socks[0].boneIndex = 2;
    std::memcpy(socks[0].localOffsetMatrix, idMat.m, sizeof(idMat.m));
    socks[0].localOffsetMatrix[12] = 0.1f;

    socks[1].socketId = static_cast<uint32_t>(bw::BwCharSocketId::WeaponLeft);
    socks[1].boneIndex = 1;
    std::memcpy(socks[1].localOffsetMatrix, idMat.m, sizeof(idMat.m));
    socks[1].localOffsetMatrix[13] = -0.2f;

    socks[2].socketId = static_cast<uint32_t>(bw::BwCharSocketId::Middle);
    socks[2].boneIndex = 0;
    std::memcpy(socks[2].localOffsetMatrix, idMat.m, sizeof(idMat.m));
    socks[2].localOffsetMatrix[14] = 0.9f;

    bw::BwSkinnedMeshHeader validHdr{};
    validHdr.magic = bw::kBwSkinnedMeshMagic;
    validHdr.version = bw::kBwSkinnedMeshVersion;
    validHdr.vertexCount = static_cast<uint32_t>(verts.size());
    validHdr.indexCount = static_cast<uint32_t>(indices.size());
    validHdr.submeshCount = static_cast<uint32_t>(subs.size());
    validHdr.boneCount = static_cast<uint32_t>(bones.size());
    validHdr.socketCount = static_cast<uint32_t>(socks.size());
    validHdr.flags = 0u;

    const std::vector<uint8_t> validMeshBytes =
        serializeMesh(validHdr, verts, indices, subs, bones, socks);

    // 2. Valid .bwmesh memory + file round-trip.
    {
        bw::BwSkinnedMesh mesh{};
        std::string err;
        EXPECT(bw::LoadBwSkinnedMesh(validMeshBytes.data(), validMeshBytes.size(), mesh, &err));
        EXPECT(mesh.vertices.size() == 4u);
        EXPECT(mesh.indices.size() == 6u);
        EXPECT(mesh.submeshes.size() == 2u);
        EXPECT(mesh.bones.size() == 3u);
        EXPECT(mesh.sockets.size() == 3u);
        EXPECT(mesh.FindSocket(static_cast<uint32_t>(bw::BwCharSocketId::WeaponRight)) != nullptr);
        EXPECT(mesh.FindSocket(static_cast<uint32_t>(bw::BwCharSocketId::WeaponLeft)) != nullptr);
        EXPECT(mesh.FindSocket(static_cast<uint32_t>(bw::BwCharSocketId::Middle)) != nullptr);
        EXPECT(mesh.FindSocket(99u) == nullptr);

        const auto tempDir = MakeUniqueTempDir(L"bwmesh");
        const auto meshPath = tempDir / L"con_mann.bwmesh";
        {
            std::ofstream ofs(meshPath, std::ios::binary);
            ofs.write(reinterpret_cast<const char*>(validMeshBytes.data()),
                      static_cast<std::streamsize>(validMeshBytes.size()));
        }
        bw::BwSkinnedMesh fromFile{};
        EXPECT(bw::LoadBwSkinnedMeshFromFile(meshPath.wstring(), fromFile, &err));
        EXPECT(fromFile.vertices.size() == 4u && fromFile.bones.size() == 3u && fromFile.sockets.size() == 3u);
        EXPECT(!bw::LoadBwSkinnedMeshFromFile((tempDir / L"missing.bwmesh").wstring(), fromFile, &err));
        EXPECT(fromFile.vertices.empty());

        std::error_code ec;
        std::filesystem::remove_all(tempDir, ec);
    }

    // 3. Malformed .bwmesh rejection tests.
    {
        bw::BwSkinnedMesh out{};
        std::string err;

        // Null / truncated header / truncated payload.
        EXPECT(!bw::LoadBwSkinnedMesh(nullptr, 0u, out, &err));
        EXPECT(!bw::LoadBwSkinnedMesh(validMeshBytes.data(), sizeof(bw::BwSkinnedMeshHeader) - 1u, out, &err));
        EXPECT(!bw::LoadBwSkinnedMesh(validMeshBytes.data(), validMeshBytes.size() - 1u, out, &err));

        // Bad magic & unsupported version.
        {
            auto bad = validMeshBytes;
            bw::BwSkinnedMeshHeader h = validHdr;
            h.magic = 0xDEADBEEFu;
            std::memcpy(bad.data(), &h, sizeof(h));
            EXPECT(!bw::LoadBwSkinnedMesh(bad.data(), bad.size(), out, &err));

            h = validHdr;
            h.version = 2u;
            std::memcpy(bad.data(), &h, sizeof(h));
            EXPECT(!bw::LoadBwSkinnedMesh(bad.data(), bad.size(), out, &err));
        }

        // boneCount == 0, boneCount == 65 (> 64), overflow vertexCount.
        {
            auto bad = validMeshBytes;
            bw::BwSkinnedMeshHeader h = validHdr;
            h.boneCount = 0u;
            std::memcpy(bad.data(), &h, sizeof(h));
            EXPECT(!bw::LoadBwSkinnedMesh(bad.data(), bad.size(), out, &err));

            h = validHdr;
            h.boneCount = 65u;
            std::memcpy(bad.data(), &h, sizeof(h));
            EXPECT(!bw::LoadBwSkinnedMesh(bad.data(), bad.size(), out, &err));

            h = validHdr;
            h.vertexCount = 0xFFFFFFFFu;
            std::memcpy(bad.data(), &h, sizeof(h));
            EXPECT(!bw::LoadBwSkinnedMesh(bad.data(), bad.size(), out, &err));
        }

        // Non-triangle indexCount (4).
        {
            bw::BwSkinnedMeshHeader h = validHdr;
            h.indexCount = 4u;
            const std::vector<uint32_t> badIdx = {0u, 1u, 2u, 3u};
            const auto bad = serializeMesh(h, verts, badIdx, subs, bones, socks);
            EXPECT(!bw::LoadBwSkinnedMesh(bad.data(), bad.size(), out, &err));
        }

        // Cyclic / non-topological / out-of-range bone parent.
        {
            auto badBones = bones;
            badBones[1].parentIndex = 1; // self-cycle
            auto bad = serializeMesh(validHdr, verts, indices, subs, badBones, socks);
            EXPECT(!bw::LoadBwSkinnedMesh(bad.data(), bad.size(), out, &err));

            badBones = bones;
            badBones[0].parentIndex = 2; // forward reference / cycle
            bad = serializeMesh(validHdr, verts, indices, subs, badBones, socks);
            EXPECT(!bw::LoadBwSkinnedMesh(bad.data(), bad.size(), out, &err));

            badBones = bones;
            badBones[0].parentIndex = -2;
            bad = serializeMesh(validHdr, verts, indices, subs, badBones, socks);
            EXPECT(!bw::LoadBwSkinnedMesh(bad.data(), bad.size(), out, &err));
        }

        // Vertex joint out of bone range (even with 0 weight) & zero total weights.
        {
            auto badVerts = verts;
            badVerts[0].joints[3] = 3u; // boneCount == 3, max valid is 2
            badVerts[0].weights[3] = 0u;
            auto bad = serializeMesh(validHdr, badVerts, indices, subs, bones, socks);
            EXPECT(!bw::LoadBwSkinnedMesh(bad.data(), bad.size(), out, &err));

            badVerts = verts;
            badVerts[0].weights[0] = 0u;
            bad = serializeMesh(validHdr, badVerts, indices, subs, bones, socks);
            EXPECT(!bw::LoadBwSkinnedMesh(bad.data(), bad.size(), out, &err));
        }

        // Out-of-range triangle index.
        {
            auto badIdx = indices;
            badIdx[5] = 4u; // vertexCount == 4
            const auto bad = serializeMesh(validHdr, verts, badIdx, subs, bones, socks);
            EXPECT(!bw::LoadBwSkinnedMesh(bad.data(), bad.size(), out, &err));
        }

        // Bad submesh range & invalid materialSlot.
        {
            auto badSubs = subs;
            badSubs[1].indexOffset = 3u;
            badSubs[1].indexCount = 6u; // exceeds indexCount (6)
            auto bad = serializeMesh(validHdr, verts, indices, badSubs, bones, socks);
            EXPECT(!bw::LoadBwSkinnedMesh(bad.data(), bad.size(), out, &err));

            badSubs = subs;
            badSubs[0].materialSlot = bw::kBwCharMaxMaterialSlots;
            bad = serializeMesh(validHdr, verts, indices, badSubs, bones, socks);
            EXPECT(!bw::LoadBwSkinnedMesh(bad.data(), bad.size(), out, &err));
        }

        // Out-of-range socket boneIndex & NaN matrix.
        {
            auto badSocks = socks;
            badSocks[0].boneIndex = 3; // >= boneCount
            auto bad = serializeMesh(validHdr, verts, indices, subs, bones, badSocks);
            EXPECT(!bw::LoadBwSkinnedMesh(bad.data(), bad.size(), out, &err));

            badSocks = socks;
            badSocks[0].boneIndex = -1;
            bad = serializeMesh(validHdr, verts, indices, subs, bones, badSocks);
            EXPECT(!bw::LoadBwSkinnedMesh(bad.data(), bad.size(), out, &err));

            badSocks = socks;
            badSocks[0].localOffsetMatrix[0] = std::numeric_limits<float>::quiet_NaN();
            bad = serializeMesh(validHdr, verts, indices, subs, bones, badSocks);
            EXPECT(!bw::LoadBwSkinnedMesh(bad.data(), bad.size(), out, &err));
        }
    }

    // 4. Valid & malformed .bwanim binary parsing (memory + file).
    auto serializeAnim = [](
        const bw::BwAnimBankHeader& hdr,
        const std::vector<bw::BwAnimClipDesc>& clips,
        const std::vector<bw::BwBoneTransform>& keys
    ) {
        std::vector<uint8_t> buf;
        auto append = [&](const void* src, size_t n) {
            if (n == 0u) return;
            const size_t oldSize = buf.size();
            buf.resize(oldSize + n);
            std::memcpy(buf.data() + oldSize, src, n);
        };
        append(&hdr, sizeof(hdr));
        append(clips.data(), clips.size() * sizeof(bw::BwAnimClipDesc));
        append(keys.data(), keys.size() * sizeof(bw::BwBoneTransform));
        return buf;
    };

    bw::BwBoneTransform idTr{};
    idTr.rot[3] = 1.0f;
    idTr.scale[0] = 1.0f;
    idTr.scale[1] = 1.0f;
    idTr.scale[2] = 1.0f;

    const std::vector<bw::BwAnimClipDesc> validClips = {
        {bw::CharKeyHash("idle"), 2u, 0.0f, 0u},        // fps=0 -> normalized to 10.0f
        {bw::CharKeyHash("gehen_joggen"), 3u, 10.0f, 6u},
    };
    const std::vector<bw::BwBoneTransform> validKeys(15u, idTr); // (2 + 3) * 3 bones = 15 keys
    const bw::BwAnimBankHeader validAnimHdr{
        bw::kBwAnimBankMagic,
        bw::kBwAnimBankVersion,
        3u,
        static_cast<uint32_t>(validClips.size()),
    };
    const auto validAnimBytes = serializeAnim(validAnimHdr, validClips, validKeys);

    {
        bw::BwAnimBank bank{};
        std::string err;
        EXPECT(bw::LoadBwAnimBank(validAnimBytes.data(), validAnimBytes.size(), bank, &err));
        EXPECT(bank.boneCount == 3u);
        EXPECT(bank.clips.size() == 2u);
        EXPECT(bank.keys.size() == 15u);
        const auto* idle = bank.FindClipByName("characters\\human\\IDLE.diff3D");
        EXPECT(idle != nullptr && idle->frameCount == 2u && std::fabs(idle->fps - 10.0f) < 1e-6f);
        const auto* walk = bank.FindClip(bw::CharKeyHash("GEHEN_JOGGEN"));
        EXPECT(walk != nullptr && walk->frameCount == 3u && walk->firstKeyOffset == 6u);
        EXPECT(bank.FindClip(0u) == nullptr);
        EXPECT(bank.FindClipByName("nonexistent") == nullptr);

        // File round-trip.
        const auto tempDir = MakeUniqueTempDir(L"bwanim");
        const auto animPath = tempDir / L"human.bwanim";
        {
            std::ofstream ofs(animPath, std::ios::binary);
            ofs.write(reinterpret_cast<const char*>(validAnimBytes.data()),
                      static_cast<std::streamsize>(validAnimBytes.size()));
        }
        bw::BwAnimBank fromFile{};
        EXPECT(bw::LoadBwAnimBankFromFile(animPath.wstring(), fromFile, &err));
        EXPECT(fromFile.FindClipByName("idle") != nullptr);
        EXPECT(!bw::LoadBwAnimBankFromFile((tempDir / L"missing.bwanim").wstring(), fromFile, &err));

        std::error_code ec;
        std::filesystem::remove_all(tempDir, ec);
    }

    // Malformed .bwanim cases.
    {
        bw::BwAnimBank bank{};
        std::string err;

        EXPECT(!bw::LoadBwAnimBank(nullptr, 0u, bank, &err));
        EXPECT(!bw::LoadBwAnimBank(validAnimBytes.data(), sizeof(bw::BwAnimBankHeader) - 1u, bank, &err));
        EXPECT(!bw::LoadBwAnimBank(validAnimBytes.data(), validAnimBytes.size() - 1u, bank, &err));

        auto badMagic = validAnimBytes;
        bw::BwAnimBankHeader h = validAnimHdr;
        h.magic = 0x12345678u;
        std::memcpy(badMagic.data(), &h, sizeof(h));
        EXPECT(!bw::LoadBwAnimBank(badMagic.data(), badMagic.size(), bank, &err));

        h = validAnimHdr;
        h.version = 9u;
        std::memcpy(badMagic.data(), &h, sizeof(h));
        EXPECT(!bw::LoadBwAnimBank(badMagic.data(), badMagic.size(), bank, &err));

        h = validAnimHdr;
        h.boneCount = 65u;
        std::memcpy(badMagic.data(), &h, sizeof(h));
        EXPECT(!bw::LoadBwAnimBank(badMagic.data(), badMagic.size(), bank, &err));

        h = validAnimHdr;
        h.clipCount = 0u;
        std::memcpy(badMagic.data(), &h, sizeof(h));
        EXPECT(!bw::LoadBwAnimBank(badMagic.data(), badMagic.size(), bank, &err));

        // Clip key range overflow / out-of-bounds.
        {
            auto badClips = validClips;
            badClips[1].firstKeyOffset = 10u; // 10 + 9 = 19 > 15
            auto bad = serializeAnim(validAnimHdr, badClips, validKeys);
            EXPECT(!bw::LoadBwAnimBank(bad.data(), bad.size(), bank, &err));

            badClips = validClips;
            badClips[1].frameCount = 0xFFFFFFFFu;
            bad = serializeAnim(validAnimHdr, badClips, validKeys);
            EXPECT(!bw::LoadBwAnimBank(bad.data(), bad.size(), bank, &err));

            badClips = validClips;
            badClips[0].frameCount = 0u;
            bad = serializeAnim(validAnimHdr, badClips, validKeys);
            EXPECT(!bw::LoadBwAnimBank(bad.data(), bad.size(), bank, &err));

            badClips = validClips;
            badClips[0].stemHash = 0u;
            bad = serializeAnim(validAnimHdr, badClips, validKeys);
            EXPECT(!bw::LoadBwAnimBank(bad.data(), bad.size(), bank, &err));

            badClips = validClips;
            badClips[1].stemHash = badClips[0].stemHash; // duplicate stemHash
            bad = serializeAnim(validAnimHdr, badClips, validKeys);
            EXPECT(!bw::LoadBwAnimBank(bad.data(), bad.size(), bank, &err));

            badClips = validClips;
            badClips[0].fps = -1.0f;
            bad = serializeAnim(validAnimHdr, badClips, validKeys);
            EXPECT(!bw::LoadBwAnimBank(bad.data(), bad.size(), bank, &err));
        }

        // NaN keyframe value.
        {
            auto badKeys = validKeys;
            badKeys[2].pos[1] = std::numeric_limits<float>::quiet_NaN();
            auto bad = serializeAnim(validAnimHdr, validClips, badKeys);
            EXPECT(!bw::LoadBwAnimBank(bad.data(), bad.size(), bank, &err));
        }
    }
}

void TestStage8CharPoseEvaluatorAndSockets() {
    constexpr float kPi = 3.14159265358979323846f;
    auto quatZ = [](float radians, float out[4]) {
        const float half = radians * 0.5f;
        out[0] = 0.0f;
        out[1] = 0.0f;
        out[2] = std::sin(half);
        out[3] = std::cos(half);
    };
    auto makeTr = [](float tx, float ty, float tz, const float q[4], float s) {
        bw::BwBoneTransform tr{};
        tr.pos[0] = tx;
        tr.pos[1] = ty;
        tr.pos[2] = tz;
        std::memcpy(tr.rot, q, sizeof(tr.rot));
        tr.scale[0] = s;
        tr.scale[1] = s;
        tr.scale[2] = s;
        return tr;
    };

    // Build a 2-bone mesh: bone 0 (root at origin), bone 1 (hand at bind offset (0, 2, 0)).
    bw::BwSkinnedMesh mesh{};
    const bw::BwMat4 id = bw::BwMat4Identity();

    bw::BwSkeletonBone rootBone{};
    rootBone.parentIndex = -1;
    std::memcpy(rootBone.invBindMatrix, id.m, sizeof(id.m));
    rootBone.bindRot[3] = 1.0f;
    rootBone.bindScale[0] = rootBone.bindScale[1] = rootBone.bindScale[2] = 1.0f;
    rootBone.nameHash = bw::CharKeyHash("root");

    bw::BwSkeletonBone handBone{};
    handBone.parentIndex = 0;
    std::memcpy(handBone.invBindMatrix, id.m, sizeof(id.m));
    handBone.invBindMatrix[13] = -2.0f; // inverse of bind translation (0, 2, 0)
    handBone.bindPos[1] = 2.0f;
    handBone.bindRot[3] = 1.0f;
    handBone.bindScale[0] = handBone.bindScale[1] = handBone.bindScale[2] = 1.0f;
    handBone.nameHash = bw::CharKeyHash("hand_r");

    mesh.bones = {rootBone, handBone};

    bw::BwMeshSocket sockR{};
    sockR.socketId = static_cast<uint32_t>(bw::BwCharSocketId::WeaponRight);
    sockR.boneIndex = 1;
    std::memcpy(sockR.localOffsetMatrix, id.m, sizeof(id.m));
    sockR.localOffsetMatrix[12] = 1.0f; // local +X offset of +1.0 in hand space

    bw::BwMeshSocket sockL{};
    sockL.socketId = static_cast<uint32_t>(bw::BwCharSocketId::WeaponLeft);
    sockL.boneIndex = 0;
    std::memcpy(sockL.localOffsetMatrix, id.m, sizeof(id.m));
    sockL.localOffsetMatrix[14] = 0.5f;

    bw::BwMeshSocket sockMid{};
    sockMid.socketId = static_cast<uint32_t>(bw::BwCharSocketId::Middle);
    sockMid.boneIndex = 0;
    std::memcpy(sockMid.localOffsetMatrix, id.m, sizeof(id.m));
    sockMid.localOffsetMatrix[14] = 1.0f;

    mesh.sockets = {sockR, sockL, sockMid};

    // Build an animation bank with 3 clips:
    // - "walk": 4 frames (0..3), root translates X from 0->3->6->9, hand rotates 0 -> +90deg Z (with antipodal sign on frame 1!).
    // - "shoot": 1 single frame, root at (10, 0, 0), hand rotated +180deg Z.
    // - "pose_b": 2 frames, root at (20, 4, 0), scale 2.0.
    float q0[4], q90[4], q90Neg[4], q180[4];
    quatZ(0.0f, q0);
    quatZ(kPi * 0.5f, q90);
    for (int i = 0; i < 4; ++i) q90Neg[i] = -q90[i]; // same rotation as q90, opposite hemisphere (dot < 0)
    quatZ(kPi, q180);

    bw::BwAnimBank bank{};
    bank.boneCount = 2u;

    const uint32_t hWalk = bw::CharKeyHash("walk");
    const uint32_t hShoot = bw::CharKeyHash("shoot");
    const uint32_t hPoseB = bw::CharKeyHash("pose_b");

    bank.clips = {
        {hWalk, 4u, 10.0f, 0u},
        {hShoot, 1u, 10.0f, 8u},
        {hPoseB, 2u, 10.0f, 10u},
    };
    for (uint32_t i = 0u; i < bank.clips.size(); ++i) {
        bank.clipIndexByStem[bank.clips[i].stemHash] = i;
    }

    bank.keys = {
        // walk frame 0: root (0,0,0), hand (0,2,0) rot 0
        makeTr(0.0f, 0.0f, 0.0f, q0, 1.0f),
        makeTr(0.0f, 2.0f, 0.0f, q0, 1.0f),
        // walk frame 1: root (3,0,0), hand (0,2,0) rot +90deg stored in opposite hemisphere (-q90)
        makeTr(3.0f, 0.0f, 0.0f, q0, 1.0f),
        makeTr(0.0f, 2.0f, 0.0f, q90Neg, 1.0f),
        // walk frame 2: root (6,0,0), hand (0,2,0) rot +90deg
        makeTr(6.0f, 0.0f, 0.0f, q0, 1.0f),
        makeTr(0.0f, 2.0f, 0.0f, q90, 1.0f),
        // walk frame 3: root (9,0,0), hand (0,2,0) rot 0
        makeTr(9.0f, 0.0f, 0.0f, q0, 1.0f),
        makeTr(0.0f, 2.0f, 0.0f, q0, 1.0f),

        // shoot frame 0 (single-frame clip): root (10,0,0), hand (0,2,0) rot +180deg
        makeTr(10.0f, 0.0f, 0.0f, q0, 1.0f),
        makeTr(0.0f, 2.0f, 0.0f, q180, 1.0f),

        // pose_b frame 0 & 1: root (20,4,0) scale 2.0, hand (0,2,0) rot +90deg
        makeTr(20.0f, 4.0f, 0.0f, q0, 2.0f),
        makeTr(0.0f, 2.0f, 0.0f, q90, 1.0f),
        makeTr(20.0f, 4.0f, 0.0f, q0, 2.0f),
        makeTr(0.0f, 2.0f, 0.0f, q90, 1.0f),
    };

    bw::BwCharPoseEvaluator eval;

    // 1. Bind-pose fallback when animBank is null -> skin matrices are identity, sockets match bind pose.
    {
        bw::BwCharPoseRequest req{};
        req.entityKey = 0u;
        req.animStemHash = hWalk;
        bw::BwCharPoseResult res{};
        EXPECT(eval.EvaluatePose(mesh, nullptr, req, res));
        EXPECT(res.boneCount == 2u);
        for (uint32_t b = 0u; b < 2u; ++b) {
            for (int i = 0; i < 16; ++i) {
                EXPECT(std::fabs(res.skinMatrices[b].m[i] - id.m[i]) < 1e-5f);
            }
        }
        EXPECT(res.hasWeaponRightSocket && res.hasWeaponLeftSocket && res.hasMiddleSocket);
        // WeaponRight = localOffset(+1,0,0) * bindHand(0,2,0) -> (1, 2, 0).
        EXPECT(std::fabs(res.weaponRightSocket.m[12] - 1.0f) < 1e-5f);
        EXPECT(std::fabs(res.weaponRightSocket.m[13] - 2.0f) < 1e-5f);
        EXPECT(std::fabs(res.weaponRightSocket.m[14] - 0.0f) < 1e-5f);
    }

    // 2. Forward interpolation + shortest-arc SLERP (dot < 0 hemisphere flip) + socket extraction.
    {
        bw::BwCharPoseRequest req{};
        req.entityKey = 0u;
        req.animStemHash = hWalk;
        req.floatFrame = 0.5f; // midpoint between frame 0 (0 deg) and frame 1 (-q90 => +90 deg)
        req.loop = true;

        bw::BwCharPoseResult res{};
        EXPECT(eval.EvaluatePose(mesh, &bank, req, res));
        // Root at (1.5, 0, 0).
        EXPECT(std::fabs(res.modelBoneMatrices[0].m[12] - 1.5f) < 1e-5f);
        // Shortest-arc midpoint of 0 deg and +90 deg is +45 deg around Z -> local +X (1,0,0) maps to (cos45, sin45, 0).
        const float c45 = std::cos(kPi * 0.25f);
        const float s45 = std::sin(kPi * 0.25f);
        // Socket localOffset is translation (1, 0, 0) in hand space -> rotated +45 deg around Z + hand pos (1.5, 2, 0).
        EXPECT(std::fabs(res.weaponRightSocket.m[12] - (1.5f + c45)) < 1e-4f);
        EXPECT(std::fabs(res.weaponRightSocket.m[13] - (2.0f + s45)) < 1e-4f);
        EXPECT(std::fabs(res.weaponRightSocket.m[14] - 0.0f) < 1e-4f);

        // Verify EvaluateSocket matches EvaluatePose exactly for all sockets.
        bw::BwMat4 sockMat{};
        EXPECT(eval.EvaluateSocket(mesh, &bank, req, static_cast<uint32_t>(bw::BwCharSocketId::WeaponRight), sockMat));
        for (int i = 0; i < 16; ++i) {
            EXPECT(std::fabs(sockMat.m[i] - res.weaponRightSocket.m[i]) < 1e-5f);
        }
        EXPECT(!eval.EvaluateSocket(mesh, &bank, req, 77u, sockMat));

        // Verify skinning matrix on a bind-space point at hand origin (0, 2, 0) moves to (1.5, 2, 0),
        // and point (1, 2, 0) moves to (1.5 + c45, 2 + s45, 0).
        const float pHandTip[3] = {1.0f, 2.0f, 0.0f};
        float pOut[3]{};
        bw::BwTransformPointRowVector(pHandTip, res.skinMatrices[1], pOut);
        EXPECT(std::fabs(pOut[0] - (1.5f + c45)) < 1e-4f);
        EXPECT(std::fabs(pOut[1] - (2.0f + s45)) < 1e-4f);
        EXPECT(std::fabs(pOut[2] - 0.0f) < 1e-4f);
    }

    // 3. Looping wrap-around (frame 3.5 wraps smoothly between frame 3 and frame 0) vs clamping.
    {
        bw::BwCharPoseRequest req{};
        req.entityKey = 0u;
        req.animStemHash = hWalk;
        req.floatFrame = 3.5f;
        req.loop = true;

        bw::BwCharPoseResult res{};
        EXPECT(eval.EvaluatePose(mesh, &bank, req, res));
        // Frame 3 root X = 9, Frame 0 root X = 0 -> midpoint 4.5.
        EXPECT(std::fabs(res.modelBoneMatrices[0].m[12] - 4.5f) < 1e-5f);

        // Negative floatFrame loops cleanly: -0.5 -> 3.5 -> 4.5.
        req.floatFrame = -0.5f;
        EXPECT(eval.EvaluatePose(mesh, &bank, req, res));
        EXPECT(std::fabs(res.modelBoneMatrices[0].m[12] - 4.5f) < 1e-5f);

        // Clamping when loop == false.
        req.loop = false;
        req.floatFrame = 99.0f;
        EXPECT(eval.EvaluatePose(mesh, &bank, req, res));
        EXPECT(std::fabs(res.modelBoneMatrices[0].m[12] - 9.0f) < 1e-5f);

        req.floatFrame = -5.0f;
        EXPECT(eval.EvaluatePose(mesh, &bank, req, res));
        EXPECT(std::fabs(res.modelBoneMatrices[0].m[12] - 0.0f) < 1e-5f);
    }

    // 4. Reverse playback (endFrame < startFrame) & single-frame clip.
    {
        EXPECT(std::fabs(bw::ResolveClipRangeFrame(3.0f, 0.0f, 0.0f, 10.0f, false) - 3.0f) < 1e-5f);
        EXPECT(std::fabs(bw::ResolveClipRangeFrame(3.0f, 0.0f, 0.15f, 10.0f, false) - 1.5f) < 1e-5f);
        EXPECT(std::fabs(bw::ResolveClipRangeFrame(3.0f, 0.0f, 0.50f, 10.0f, false) - 0.0f) < 1e-5f);
        EXPECT(std::fabs(bw::ResolveClipRangeFrame(3.0f, 0.0f, 0.35f, 10.0f, true) - 2.5f) < 1e-5f);
        EXPECT(std::fabs(bw::ResolveClipRangeFrame(2.0f, 2.0f, 0.75f, 10.0f, true) - 2.0f) < 1e-5f);

        bw::BwCharPoseRequest req{};
        req.entityKey = 0u;
        req.animStemHash = hWalk;
        req.useFrameRange = true;
        req.startFrame = 3.0f;
        req.endFrame = 0.0f;
        req.clipTimeSec = 0.15f; // at 10 fps -> frame 1.5 -> root X = 4.5
        req.loop = false;

        bw::BwCharPoseResult res{};
        EXPECT(eval.EvaluatePose(mesh, &bank, req, res));
        EXPECT(std::fabs(res.modelBoneMatrices[0].m[12] - 4.5f) < 1e-5f);

        // Single-frame clip ("shoot") at arbitrary frame time.
        bw::BwCharPoseRequest singleReq{};
        singleReq.animStemHash = hShoot;
        singleReq.floatFrame = 42.5f;
        singleReq.loop = true;
        EXPECT(eval.EvaluatePose(mesh, &bank, singleReq, res));
        EXPECT(std::fabs(res.modelBoneMatrices[0].m[12] - 10.0f) < 1e-5f);
        // Hand rotated +180 deg Z -> local +X (+1) maps to (-1, 0, 0) + (10, 2, 0) = (9, 2, 0).
        EXPECT(std::fabs(res.weaponRightSocket.m[12] - 9.0f) < 1e-4f);
        EXPECT(std::fabs(res.weaponRightSocket.m[13] - 2.0f) < 1e-4f);
    }

    // 5. Per-entity 80-120 ms crossfade convergence, isolation, stale-entry sweep, and Reset().
    {
        eval.SetCrossfadeDurationSec(0.01f);
        EXPECT(std::fabs(eval.GetCrossfadeDurationSec() - 0.08f) < 1e-6f);
        eval.SetCrossfadeDurationSec(0.50f);
        EXPECT(std::fabs(eval.GetCrossfadeDurationSec() - 0.12f) < 1e-6f);
        eval.SetCrossfadeDurationSec(0.10f);
        EXPECT(std::fabs(eval.GetCrossfadeDurationSec() - 0.10f) < 1e-6f);
        eval.SetStaleEntryTimeoutSec(2.0);

        constexpr uint64_t kEntA = 0x1001u;
        constexpr uint64_t kEntB = 0x2002u;

        // Prime Entity A on "walk" frame 0 (root X = 0, scale = 1).
        bw::BwCharPoseRequest reqA{};
        reqA.entityKey = kEntA;
        reqA.animStemHash = hWalk;
        reqA.floatFrame = 0.0f;
        reqA.evalTimeSec = 1.00;
        bw::BwCharPoseResult resA{};
        EXPECT(eval.EvaluatePose(mesh, &bank, reqA, resA));
        EXPECT(!resA.crossfading && std::fabs(resA.crossfadeAlpha - 1.0f) < 1e-5f);
        EXPECT(std::fabs(resA.modelBoneMatrices[0].m[12] - 0.0f) < 1e-5f);

        // Prime Entity B on "shoot" (root X = 10).
        bw::BwCharPoseRequest reqB{};
        reqB.entityKey = kEntB;
        reqB.animStemHash = hShoot;
        reqB.evalTimeSec = 1.00;
        bw::BwCharPoseResult resB{};
        EXPECT(eval.EvaluatePose(mesh, &bank, reqB, resB));
        EXPECT(std::fabs(resB.modelBoneMatrices[0].m[12] - 10.0f) < 1e-5f);
        EXPECT(eval.GetCachedEntityCount() == 2u);

        // Switch Entity A to "pose_b" (root = (20, 4, 0), scale = 2.0) at t = 1.02.
        // Root bone (parentIndex < 0) translation must snap immediately to targetPose
        // to match soa.exe's atomic worldMatrix stitch on clip switches (zero 2-6 m teleport),
        // while root scale/rotation and child bones crossfade smoothly over 100 ms.
        reqA.animStemHash = hPoseB;
        reqA.evalTimeSec = 1.02;
        EXPECT(eval.EvaluatePose(mesh, &bank, reqA, resA));
        EXPECT(resA.crossfading && std::fabs(resA.crossfadeAlpha - 0.0f) < 1e-5f);
        EXPECT(std::fabs(resA.modelBoneMatrices[0].m[12] - 20.0f) < 1e-4f);
        EXPECT(std::fabs(resA.modelBoneMatrices[0].m[13] - 4.0f) < 1e-4f);
        EXPECT(std::fabs(resA.modelBoneMatrices[0].m[0] - 1.0f) < 1e-4f);

        // Halfway through 100 ms crossfade (t = 1.07, dt = 0.05 -> alpha = 0.5).
        reqA.evalTimeSec = 1.07;
        EXPECT(eval.EvaluatePose(mesh, &bank, reqA, resA));
        EXPECT(resA.crossfading && std::fabs(resA.crossfadeAlpha - 0.5f) < 1e-4f);
        EXPECT(std::fabs(resA.modelBoneMatrices[0].m[12] - 20.0f) < 1e-4f);
        EXPECT(std::fabs(resA.modelBoneMatrices[0].m[13] - 4.0f) < 1e-4f);
        EXPECT(std::fabs(resA.modelBoneMatrices[0].m[0] - 1.5f) < 1e-4f); // scale blended 1.0 -> 2.0

        // Entity B remains completely unaffected.
        reqB.evalTimeSec = 1.07;
        EXPECT(eval.EvaluatePose(mesh, &bank, reqB, resB));
        EXPECT(!resB.crossfading && std::fabs(resB.modelBoneMatrices[0].m[12] - 10.0f) < 1e-5f);

        // End of 100 ms crossfade (t = 1.12, dt = 0.10 -> converged to 100% pose_b).
        reqA.evalTimeSec = 1.12;
        EXPECT(eval.EvaluatePose(mesh, &bank, reqA, resA));
        EXPECT(!resA.crossfading && std::fabs(resA.crossfadeAlpha - 1.0f) < 1e-5f);
        EXPECT(std::fabs(resA.modelBoneMatrices[0].m[12] - 20.0f) < 1e-4f);
        EXPECT(std::fabs(resA.modelBoneMatrices[0].m[13] - 4.0f) < 1e-4f);
        EXPECT(std::fabs(resA.modelBoneMatrices[0].m[0] - 2.0f) < 1e-4f);

        // Stale-entry sweep: advance Entity A to t = 5.0 while Entity B was last seen at t = 1.07 (> 2.0s stale).
        reqA.evalTimeSec = 5.00;
        EXPECT(eval.EvaluatePose(mesh, &bank, reqA, resA));
        EXPECT(eval.GetCachedEntityCount() == 1u);

        EXPECT(eval.SweepStaleEntries(10.0) == 1u);
        EXPECT(eval.GetCachedEntityCount() == 0u);

        // Reset clears all state.
        reqB.evalTimeSec = 10.0;
        EXPECT(eval.EvaluatePose(mesh, &bank, reqB, resB));
        EXPECT(eval.GetCachedEntityCount() == 1u);
        eval.Reset();
        EXPECT(eval.GetCachedEntityCount() == 0u);
    }
}

void TestStage8SkinnedCharHooksAndHelpers() {
    // 1. Rig typeId mapping (5 combat rigs mapped 0..4; boy/girl/mutant/unknown -> nullopt).
    {
        const auto rMann = bw::MapCharTypeIdToRigId(bw::kCharTypeIdConMann);
        const auto rFrau = bw::MapCharTypeIdToRigId(bw::kCharTypeIdConFrau);
        const auto rNitro = bw::MapCharTypeIdToRigId(bw::kCharTypeIdNitroMan);
        const auto rMonk = bw::MapCharTypeIdToRigId(bw::kCharTypeIdMonk);
        const auto rKnight = bw::MapCharTypeIdToRigId(bw::kCharTypeIdUnbornKnight);

        EXPECT(rMann.has_value() && *rMann == 0u);
        EXPECT(rFrau.has_value() && *rFrau == 1u);
        EXPECT(rNitro.has_value() && *rNitro == 2u);
        EXPECT(rMonk.has_value() && *rMonk == 3u);
        EXPECT(rKnight.has_value() && *rKnight == 4u);

        EXPECT(!bw::MapCharTypeIdToRigId(bw::kCharTypeIdBoy).has_value());
        EXPECT(!bw::MapCharTypeIdToRigId(bw::kCharTypeIdGirl).has_value());
        EXPECT(!bw::MapCharTypeIdToRigId(bw::kCharTypeIdMutant).has_value());
        EXPECT(!bw::MapCharTypeIdToRigId(0u).has_value());
        EXPECT(!bw::MapCharTypeIdToRigId(0xFFFFFFFFu).has_value());
    }

    // 2. floatFrame conversion from continuous millisecond animTimeMs and clip FPS.
    {
        EXPECT(std::fabs(bw::ComputeCharFloatFrame(0u, 10u) - 0.0f) < 1e-6f);
        EXPECT(std::fabs(bw::ComputeCharFloatFrame(100u, 10u) - 1.0f) < 1e-6f);
        EXPECT(std::fabs(bw::ComputeCharFloatFrame(1250u, 10u) - 12.5f) < 1e-5f);
        EXPECT(std::fabs(bw::ComputeCharFloatFrame(500u, 0u) - 5.0f) < 1e-6f); // fps==0 -> 10 FPS default
        EXPECT(std::fabs(bw::ComputeCharFloatFrame(500u, 20u) - 10.0f) < 1e-5f);
    }

    // 3. ResolveCharacterHeadHash: deterministic objectId grunt-pool routing strictly for the 13 bare
    //    generic heads; strict 1:1 for COTUC balaclavas (head_man_3a, head12) and all head01..57 portraits.
    {
        std::set<uint32_t> malePoolSet;
        for (uint32_t i = 0u; i < bw::kCharGruntMalePoolSize; ++i) {
            char buf[32]{};
            std::snprintf(buf, sizeof(buf), "grunt_m_%02u", static_cast<unsigned>(i));
            const uint32_t h = bw::CharKeyHash(buf);
            EXPECT(h != 0u);
            EXPECT(malePoolSet.insert(h).second);
        }
        EXPECT(malePoolSet.size() == 24u);

        std::set<uint32_t> femalePoolSet;
        for (uint32_t i = 0u; i < bw::kCharGruntFemalePoolSize; ++i) {
            char buf[32]{};
            std::snprintf(buf, sizeof(buf), "grunt_f_%02u", static_cast<unsigned>(i));
            const uint32_t h = bw::CharKeyHash(buf);
            EXPECT(h != 0u);
            EXPECT(femalePoolSet.insert(h).second);
        }
        EXPECT(femalePoolSet.size() == 8u);

        // All 8 bare generic male heads route deterministically into grunt_m_00..23.
        const char* maleGenericHeads[8] = {
            "characters\\human\\head_man_1a.png",
            "characters/human/HEAD_MAN_1B.PNG",
            "head_man_1c.png",
            "head_man_1d",
            "characters\\human\\head_man_2a.png",
            "characters\\human\\head_man_2b.png",
            "characters\\human\\head_man_2c.png",
            "characters\\human\\head_man_2d.png",
        };
        for (const char* path : maleGenericHeads) {
            const uint32_t h1 = bw::ResolveCharacterHeadHash(path, 4057u);
            const uint32_t h2 = bw::ResolveCharacterHeadHash(path, 4057u);
            EXPECT(h1 == h2);
            EXPECT(malePoolSet.find(h1) != malePoolSet.end());
            // Same objectId routes consistently across any bare generic male head slot.
            EXPECT(h1 == bw::ResolveCharacterHeadHash("head_man_1a", 4057u));
        }

        // Verify broad deterministic coverage across all 24 male grunt faces.
        std::set<uint32_t> observedMaleFaces;
        for (uint32_t oid = 1000u; oid < 1300u; ++oid) {
            const uint32_t h = bw::ResolveCharacterHeadHash("characters\\human\\head_man_2b.png", oid);
            EXPECT(malePoolSet.find(h) != malePoolSet.end());
            observedMaleFaces.insert(h);
        }
        EXPECT(observedMaleFaces.size() == 24u);

        // All 5 bare generic female heads route deterministically into grunt_f_00..07.
        const char* femaleGenericHeads[5] = {
            "characters\\human\\head_woman_1a.png",
            "characters/human/HEAD_WOMAN_1B.PNG",
            "head_woman_1c.png",
            "head_woman_1e",
            "characters\\human\\head_woman_1f.png",
        };
        for (const char* path : femaleGenericHeads) {
            const uint32_t h1 = bw::ResolveCharacterHeadHash(path, 9123u);
            const uint32_t h2 = bw::ResolveCharacterHeadHash(path, 9123u);
            EXPECT(h1 == h2);
            EXPECT(femalePoolSet.find(h1) != femalePoolSet.end());
            EXPECT(h1 == bw::ResolveCharacterHeadHash("head_woman_1a", 9123u));
        }

        // Verify broad deterministic coverage across all 8 female grunt faces.
        std::set<uint32_t> observedFemaleFaces;
        for (uint32_t oid = 2000u; oid < 2150u; ++oid) {
            const uint32_t h = bw::ResolveCharacterHeadHash("characters\\human\\head_woman_1f.png", oid);
            EXPECT(femalePoolSet.find(h) != femalePoolSet.end());
            observedFemaleFaces.insert(h);
        }
        EXPECT(observedFemaleFaces.size() == 8u);

        // Non-existent head_woman_1d is NOT in the 5-head female generic list -> stays 1:1.
        EXPECT(bw::ResolveCharacterHeadHash("characters\\human\\head_woman_1d.png", 1234u) ==
               bw::CharKeyHash("head_woman_1d"));

        // COTUC black balaclava masks (head_man_3a, head12) are NEVER randomized.
        for (uint32_t oid : {0u, 1u, 1666u, 4748u, 8586u, 99999u}) {
            EXPECT(bw::ResolveCharacterHeadHash("characters\\human\\head_man_3a.png", oid) ==
                   bw::CharKeyHash("head_man_3a"));
            EXPECT(bw::ResolveCharacterHeadHash("characters\\human\\HEAD_MAN_3A.PNG", oid) ==
                   bw::CharKeyHash("head_man_3a"));
            EXPECT(bw::ResolveCharacterHeadHash("characters\\human\\head12.png", oid) ==
                   bw::CharKeyHash("head12"));
        }

        // All portrait-matched head01..head57 slots stay strictly 1:1 regardless of objectId.
        for (uint32_t n = 1u; n <= 57u; ++n) {
            char pathBuf[64]{};
            std::snprintf(pathBuf, sizeof(pathBuf), "characters\\human\\head%02u.png", static_cast<unsigned>(n));
            const uint32_t expectedHash = bw::CharKeyHash(pathBuf);
            EXPECT(bw::ResolveCharacterHeadHash(pathBuf, 4748u) == expectedHash);
            EXPECT(bw::ResolveCharacterHeadHash(pathBuf, 9999u) == expectedHash);
            EXPECT(malePoolSet.find(expectedHash) == malePoolSet.end());
            EXPECT(femalePoolSet.find(expectedHash) == femalePoolSet.end());
        }

        // UnbornKnight armor head stays 1:1; empty/degenerate returns 0.
        EXPECT(bw::ResolveCharacterHeadHash("characters\\unborn\\knight_l_black.png", 6671u) ==
               bw::CharKeyHash("knight_l_black"));
        EXPECT(bw::ResolveCharacterHeadHash("", 123u) == 0u);
        EXPECT(bw::ResolveCharacterHeadHash("characters/human/.png", 123u) == 0u);
    }

    // 4. tintRgb alpha preservation (0xFF000000 OR when flag 0x20 is active).
    {
        EXPECT(bw::ResolveCharTintRgb(0x00u, 0x00000000u) == 0xFFFFFFFFu);
        EXPECT(bw::ResolveCharTintRgb(0x1Fu, 0x00112233u) == 0xFFFFFFFFu);
        // Intentional pitch-black tint (0x000000) becomes 0xFF000000 (non-zero, RGB stays 0,0,0).
        const uint32_t pitchBlack = bw::ResolveCharTintRgb(bw::kY2kItemFlagApplyTint, 0x00000000u);
        EXPECT(pitchBlack == 0xFF000000u);
        EXPECT(pitchBlack != 0u);
        EXPECT((pitchBlack & 0x00FFFFFFu) == 0x000000u);
        // Colored tint preserves RGB and forces 0xFF alpha.
        EXPECT(bw::ResolveCharTintRgb(0x25u, 0x00804020u) == 0xFF804020u);
        EXPECT(bw::ResolveCharTintRgb(0x20u, 0x12ABCDEFu) == 0xFFABCDEFu);
    }

    // 5. Appearance flag extraction per rig (BuildCharAttachFlags).
    {
        // con_mann: BERET, BEARD, NVG, DEAD; ignores showLonghair.
        bw::CharAppearanceInputs in{};
        in.rigId = static_cast<uint32_t>(bw::BwCharRigId::ConMann);
        in.showBerret = true;
        in.showLonghair = true;
        in.showBeard = true;
        in.hasNvg = true;
        in.hitPoints = 100;
        in.deadFlag = 0u;
        EXPECT(bw::BuildCharAttachFlags(in) ==
               (BW_CHAR_ATTACH_BERET | BW_CHAR_ATTACH_BEARD | BW_CHAR_ATTACH_NVG));

        in.hitPoints = 0;
        EXPECT((bw::BuildCharAttachFlags(in) & BW_CHAR_ATTACH_DEAD) != 0u);
        in.hitPoints = 50;
        in.deadFlag = 1u;
        EXPECT((bw::BuildCharAttachFlags(in) & BW_CHAR_ATTACH_DEAD) != 0u);

        // con_frau: BERET, LONGHAIR, NVG, DEAD; ignores showBeard.
        in = bw::CharAppearanceInputs{};
        in.rigId = static_cast<uint32_t>(bw::BwCharRigId::ConFrau);
        in.showBerret = true;
        in.showLonghair = true;
        in.showBeard = true;
        in.hasNvg = true;
        EXPECT(bw::BuildCharAttachFlags(in) ==
               (BW_CHAR_ATTACH_BERET | BW_CHAR_ATTACH_LONGHAIR | BW_CHAR_ATTACH_NVG));

        // nitro_man: COAT + GLASSES always on, optional BERET/BEARD, ignores LONGHAIR/NVG.
        in = bw::CharAppearanceInputs{};
        in.rigId = static_cast<uint32_t>(bw::BwCharRigId::NitroMan);
        EXPECT(bw::BuildCharAttachFlags(in) == (BW_CHAR_ATTACH_COAT | BW_CHAR_ATTACH_GLASSES));
        in.showBerret = true;
        in.showBeard = true;
        in.showLonghair = true;
        in.hasNvg = true;
        EXPECT(bw::BuildCharAttachFlags(in) ==
               (BW_CHAR_ATTACH_COAT | BW_CHAR_ATTACH_GLASSES | BW_CHAR_ATTACH_BERET | BW_CHAR_ATTACH_BEARD));

        // monk: COWL always on, ignores human beret/hair/beard/nvg.
        in = bw::CharAppearanceInputs{};
        in.rigId = static_cast<uint32_t>(bw::BwCharRigId::Monk);
        in.showBerret = true;
        in.showLonghair = true;
        in.showBeard = true;
        in.hasNvg = true;
        EXPECT(bw::BuildCharAttachFlags(in) == BW_CHAR_ATTACH_COWL);
        in.hitPoints = -5;
        EXPECT(bw::BuildCharAttachFlags(in) == (BW_CHAR_ATTACH_COWL | BW_CHAR_ATTACH_DEAD));

        // unbornknight: ignores all human accessories, only DEAD.
        in = bw::CharAppearanceInputs{};
        in.rigId = static_cast<uint32_t>(bw::BwCharRigId::UnbornKnight);
        in.showBerret = true;
        in.showLonghair = true;
        in.showBeard = true;
        in.hasNvg = true;
        EXPECT(bw::BuildCharAttachFlags(in) == 0u);
        in.deadFlag = 1u;
        EXPECT(bw::BuildCharAttachFlags(in) == BW_CHAR_ATTACH_DEAD);
    }

    // 6. Monotonic per-frame delta timer (SkinnedCharFrameClock).
    {
        bw::SkinnedCharFrameClock clock{};
        constexpr int64_t kFreq = 1000000; // 1 MHz (1 tick = 1 us)

        // Frame 1: first sample initializes baseline -> 0.0f; subsequent chars in same frame get same 0.0f.
        EXPECT(std::fabs(clock.GetFrameDeltaSec(1000000, kFreq) - 0.0f) < 1e-6f);
        EXPECT(std::fabs(clock.GetFrameDeltaSec(1005000, kFreq) - 0.0f) < 1e-6f);

        // Frame 2: 20 ms later -> returns 0.02f for char #1 and char #2..N.
        clock.MarkNewFrame();
        EXPECT(std::fabs(clock.GetFrameDeltaSec(1020000, kFreq) - 0.02f) < 1e-6f);
        EXPECT(std::fabs(clock.GetFrameDeltaSec(1025000, kFreq) - 0.02f) < 1e-6f);

        // Frame 3: huge 5-second pause spike clamps to 0.25f.
        clock.MarkNewFrame();
        EXPECT(std::fabs(clock.GetFrameDeltaSec(6020000, kFreq) - 0.25f) < 1e-6f);

        // Frame 4: negative / rewind tick returns 0.0f safely.
        clock.MarkNewFrame();
        EXPECT(std::fabs(clock.GetFrameDeltaSec(5000000, kFreq) - 0.0f) < 1e-6f);

        // Reset clears baseline cleanly.
        clock.Reset();
        EXPECT(std::fabs(clock.GetFrameDeltaSec(9000000, kFreq) - 0.0f) < 1e-6f);
        clock.MarkNewFrame();
        EXPECT(std::fabs(clock.GetFrameDeltaSec(9016000, kFreq) - 0.016f) < 1e-6f);
    }

    // 7. RAII TLS suppression scope & weapon socket exemptions.
    {
        int fakeSock1 = 1;
        int fakeSock2 = 2;
        int fakeOther = 3;
        int fakeOuterSock = 4;

        EXPECT(!bw::IsCharVanillaMeshSuppressed());
        EXPECT(!bw::IsCurrentCharWeaponSocketNode(&fakeSock1));
        EXPECT(!bw::IsCurrentCharWeaponSocketNode(nullptr));

        {
            bw::ScopedCharVanillaMeshSuppress outer(&fakeOuterSock, nullptr);
            EXPECT(bw::IsCharVanillaMeshSuppressed());
            EXPECT(bw::IsCurrentCharWeaponSocketNode(&fakeOuterSock));
            EXPECT(!bw::IsCurrentCharWeaponSocketNode(&fakeSock1));
            EXPECT(!bw::IsCurrentCharWeaponSocketNode(nullptr));

            {
                bw::ScopedCharVanillaMeshSuppress inner(&fakeSock1, &fakeSock2);
                EXPECT(bw::IsCharVanillaMeshSuppressed());
                EXPECT(bw::IsCurrentCharWeaponSocketNode(&fakeSock1));
                EXPECT(bw::IsCurrentCharWeaponSocketNode(&fakeSock2));
                EXPECT(!bw::IsCurrentCharWeaponSocketNode(&fakeOther));
                EXPECT(!bw::IsCurrentCharWeaponSocketNode(&fakeOuterSock));

                {
                    bw::ScopedCharVanillaMeshUnsuppress unsuppress;
                    EXPECT(!bw::IsCharVanillaMeshSuppressed());
                }
                EXPECT(bw::IsCharVanillaMeshSuppressed());
                EXPECT(bw::IsCurrentCharWeaponSocketNode(&fakeSock1));
                EXPECT(bw::IsCurrentCharWeaponSocketNode(&fakeSock2));
            }

            // Outer scope restored intact.
            EXPECT(bw::IsCharVanillaMeshSuppressed());
            EXPECT(bw::IsCurrentCharWeaponSocketNode(&fakeOuterSock));
            EXPECT(!bw::IsCurrentCharWeaponSocketNode(&fakeSock1));
        }

        // Fully restored after exit.
        EXPECT(!bw::IsCharVanillaMeshSuppressed());
        EXPECT(!bw::IsCharVanillaMeshTagging());
        EXPECT(!bw::IsCurrentCharWeaponSocketNode(&fakeOuterSock));
        EXPECT(!bw::IsCurrentCharWeaponSocketNode(&fakeSock1));

        // Dual-pass tagging mode: IsCharVanillaMeshTagging() is true while IsCharVanillaMeshSuppressed()
        // stays false, and ScopedCharVanillaMeshUnsuppress lifts tagging for weapon sockets.
        {
            bw::ScopedCharVanillaMeshSuppress tagScope(&fakeSock1, &fakeSock2, /*tagInsteadOfSuppress=*/true);
            EXPECT(!bw::IsCharVanillaMeshSuppressed());
            EXPECT(bw::IsCharVanillaMeshTagging());
            EXPECT(bw::IsCurrentCharWeaponSocketNode(&fakeSock1));
            EXPECT(bw::IsCurrentCharWeaponSocketNode(&fakeSock2));
            EXPECT(!bw::IsCurrentCharWeaponSocketNode(&fakeOther));
            {
                bw::ScopedCharVanillaMeshUnsuppress weaponExempt;
                EXPECT(!bw::IsCharVanillaMeshSuppressed());
                EXPECT(!bw::IsCharVanillaMeshTagging());
            }
            EXPECT(!bw::IsCharVanillaMeshSuppressed());
            EXPECT(bw::IsCharVanillaMeshTagging());
        }
        EXPECT(!bw::IsCharVanillaMeshSuppressed());
        EXPECT(!bw::IsCharVanillaMeshTagging());
    }

    // 8. Pure DecodeCharTexTableVa decoder validation & disabled config guard.
    {
        uint8_t validBuf[36]{};
        validBuf[bw::sig::kCharTexLoadTextureTableLeaOffset] = 0x8Du;
        validBuf[bw::sig::kCharTexLoadTextureTableLeaOffset + 1u] = 0x86u;
        const uint32_t expectedVa = 0x0084B3D8u;
        std::memcpy(validBuf + bw::sig::kCharTexLoadTextureTableDispOffset, &expectedVa, sizeof(expectedVa));

        const auto ok = bw::sig::DecodeCharTexTableVa(validBuf, sizeof(validBuf));
        EXPECT(ok.has_value() && *ok == expectedVa);
        EXPECT(!bw::sig::DecodeCharTexTableVa(nullptr, sizeof(validBuf)).has_value());
        EXPECT(!bw::sig::DecodeCharTexTableVa(validBuf, bw::sig::kCharTexLoadTextureTableDispOffset + 3u).has_value());

        const uint32_t zeroVa = 0u;
        std::memcpy(validBuf + bw::sig::kCharTexLoadTextureTableDispOffset, &zeroVa, sizeof(zeroVa));
        EXPECT(!bw::sig::DecodeCharTexTableVa(validBuf, sizeof(validBuf)).has_value());

        validBuf[bw::sig::kCharTexLoadTextureTableLeaOffset + 1u] = 0x85u;
        std::memcpy(validBuf + bw::sig::kCharTexLoadTextureTableDispOffset, &expectedVa, sizeof(expectedVa));
        EXPECT(!bw::sig::DecodeCharTexTableVa(validBuf, sizeof(validBuf)).has_value());

        bw::Config disabledCfg{};
        disabledCfg.enabled = false;
        disabledCfg.graphics.hdContent = true;
        EXPECT(!bw::ShouldInstallSkinnedCharPatch(disabledCfg));
        EXPECT(!bw::InstallSkinnedCharPatch(disabledCfg));

        bw::Config hdOffCfg{};
        hdOffCfg.enabled = true;
        hdOffCfg.graphics.hdContent = false;
        EXPECT(!bw::ShouldInstallSkinnedCharPatch(hdOffCfg));
        EXPECT(!bw::InstallSkinnedCharPatch(hdOffCfg));

        bw::Config hdOnCfg{};
        hdOnCfg.enabled = true;
        hdOnCfg.graphics.hdContent = true;
        EXPECT(bw::ShouldInstallSkinnedCharPatch(hdOnCfg));
    }

    // 9. Weapon socket node name verification (defense-in-depth against non-weapon C3DNode reuse).
    {
        const uint32_t sockR = static_cast<uint32_t>(bw::BwCharSocketId::WeaponRight);
        const uint32_t sockL = static_cast<uint32_t>(bw::BwCharSocketId::WeaponLeft);
        const uint32_t sockMid = static_cast<uint32_t>(bw::BwCharSocketId::Middle);

        EXPECT(bw::IsExpectedWeaponSocketNodeName("dmyw_001", sockR));
        EXPECT(bw::IsExpectedWeaponSocketNodeName("DMYW_001", sockR));
        EXPECT(bw::IsExpectedWeaponSocketNodeName("dmyw_001_sort2", sockR));
        EXPECT(!bw::IsExpectedWeaponSocketNodeName("dmyw_002", sockR));
        EXPECT(!bw::IsExpectedWeaponSocketNodeName("dmyp_middle", sockR));

        EXPECT(bw::IsExpectedWeaponSocketNodeName("dmyw_002", sockL));
        EXPECT(bw::IsExpectedWeaponSocketNodeName("DmyW_002_extra", sockL));
        EXPECT(!bw::IsExpectedWeaponSocketNodeName("dmyw_001", sockL));
        EXPECT(!bw::IsExpectedWeaponSocketNodeName("dmyp_middle", sockL));

        EXPECT(!bw::IsExpectedWeaponSocketNodeName("dmyw_001", sockMid));
        EXPECT(!bw::IsExpectedWeaponSocketNodeName("dmyw_00", sockR));
        EXPECT(!bw::IsExpectedWeaponSocketNodeName("", sockR));
    }
}

void TestOfflinePeAoBVerification() {
    VerifyRetailBinarySignatures(L"BW_SOA_RU_EXE", "RU v1.1.2.178", false);
    VerifyRetailBinarySignatures(L"BW_SOA_EN_EXE", "EN v1.1.2.178", true);

    // Cross-edition verification: assert the 67-entry retail keymap table at 0x00865820
    // is byte-identical between RU and EN v1.1.2.178 binaries.
    const wchar_t* ruPathEnv = _wgetenv(L"BW_SOA_RU_EXE");
    const wchar_t* enPathEnv = _wgetenv(L"BW_SOA_EN_EXE");
    if (ruPathEnv && ruPathEnv[0] != L'\0' && enPathEnv && enPathEnv[0] != L'\0') {
        const auto ruData = bw::LoadPeFileSection(std::filesystem::path(ruPathEnv), ".data");
        const auto enData = bw::LoadPeFileSection(std::filesystem::path(enPathEnv), ".data");
        EXPECT(ruData.has_value() && enData.has_value());
        if (ruData && enData) {
            const uint64_t ruBase = static_cast<uint64_t>(ruData->imageBase) + static_cast<uint64_t>(ruData->virtualAddress);
            const uint64_t enBase = static_cast<uint64_t>(enData->imageBase) + static_cast<uint64_t>(enData->virtualAddress);
            const size_t ruOff = static_cast<size_t>(0x00865820u - ruBase);
            const size_t enOff = static_cast<size_t>(0x00865820u - enBase);
            const size_t tblBytes = bw::kRetailActionKeyCount * sizeof(bw::RetailActionKey);
            EXPECT(ruOff + tblBytes <= ruData->bytes.size());
            EXPECT(enOff + tblBytes <= enData->bytes.size());
            if (ruOff + tblBytes <= ruData->bytes.size() && enOff + tblBytes <= enData->bytes.size()) {
                EXPECT(std::memcmp(ruData->bytes.data() + ruOff, enData->bytes.data() + enOff, tblBytes) == 0);
            }
        }
    }
}

void TestFontAtlasAndSoundVolumeLogic() {
    // 1. CUICaption GlyphQuad UV rescaling on CDXFont::GrowAtlas (512->1024, 1024->2048, 512->2048, 2048->4096).
    {
        struct FakeGlyphQuad {
            float x0, y0, x1, y1;
            float u0, v0, u1, v1;
        };
        static_assert(sizeof(FakeGlyphQuad) == bw::kUiCaptionGlyphQuadStride);

        FakeGlyphQuad quads[2]{
            {10.0f, 20.0f, 30.0f, 40.0f, 0.25f, 0.50f, 0.75f, 1.00f},
            {32.0f, 20.0f, 52.0f, 40.0f, 0.50f, 0.75f, 1.00f, 1.00f},
        };
        auto* begin = reinterpret_cast<uint8_t*>(quads);
        auto* end = begin + sizeof(quads);

        EXPECT(bw::RescaleCaptionGlyphQuads(begin, end, 512, 1024));
        EXPECT(std::fabs(quads[0].x0 - 10.0f) < 1e-6f && std::fabs(quads[0].y1 - 40.0f) < 1e-6f);
        EXPECT(std::fabs(quads[0].u0 - 0.125f) < 1e-6f && std::fabs(quads[0].v0 - 0.25f) < 1e-6f);
        EXPECT(std::fabs(quads[0].u1 - 0.375f) < 1e-6f && std::fabs(quads[0].v1 - 0.50f) < 1e-6f);
        EXPECT(std::fabs(quads[1].u0 - 0.25f) < 1e-6f && std::fabs(quads[1].v1 - 0.50f) < 1e-6f);

        // Chained growth 1024 -> 4096 (0.25x):
        EXPECT(bw::RescaleCaptionGlyphQuads(begin, end, 1024, 4096));
        EXPECT(std::fabs(quads[0].u1 - 0.09375f) < 1e-6f && std::fabs(quads[1].v1 - 0.125f) < 1e-6f);

        // Reject invalid ranges/sizes:
        EXPECT(!bw::RescaleCaptionGlyphQuads(begin, end, 1024, 1024));
        EXPECT(!bw::RescaleCaptionGlyphQuads(begin, end, 2048, 1024));
        EXPECT(!bw::RescaleCaptionGlyphQuads(begin, end - 4, 512, 1024));
        EXPECT(!bw::RescaleCaptionGlyphQuads(nullptr, end, 512, 1024));
    }

    // 2. AllocAtlasSlot 4K cap site byte verification.
    {
        std::vector<uint8_t> fakeFunc(bw::sig::kDxFontAllocAtlasCap2Offset + 16u, 0x90u);
        const uint8_t cap1[8] = {0x81u, 0x7Eu, 0x0Cu, 0x00u, 0x04u, 0x00u, 0x00u, 0x7Fu};
        const uint8_t cap2[8] = {0x81u, 0x7Eu, 0x0Cu, 0x00u, 0x04u, 0x00u, 0x00u, 0x7Eu};
        std::memcpy(fakeFunc.data() + bw::sig::kDxFontAllocAtlasCap1Offset, cap1, sizeof(cap1));
        std::memcpy(fakeFunc.data() + bw::sig::kDxFontAllocAtlasCap2Offset, cap2, sizeof(cap2));
        EXPECT(bw::VerifyFontAtlasCapPatchSites(fakeFunc.data(), fakeFunc.size()));
        fakeFunc[bw::sig::kDxFontAllocAtlasCap2Offset + 4u] = 0x08u;
        EXPECT(!bw::VerifyFontAtlasCapPatchSites(fakeFunc.data(), fakeFunc.size()));
    }

    // 3. DirectSound SFX master volume combination (VolSound).
    {
        EXPECT(bw::CombineSoundVolumeDb(0, 0) == 0);
        EXPECT(bw::CombineSoundVolumeDb(0, -1000) == -1000);
        EXPECT(bw::CombineSoundVolumeDb(-500, -1000) == -1500);
        EXPECT(bw::CombineSoundVolumeDb(0, -10000) == -10000);
        EXPECT(bw::CombineSoundVolumeDb(-10000, 0) == -10000);
        EXPECT(bw::CombineSoundVolumeDb(-6000, -6000) == -10000);
        EXPECT(bw::CombineSoundVolumeDb(100, -500) == -500);
    }
}

void TestStage9VfxBridgeLogic() {
    using namespace bw::dx7_bridge;

    // 1. Wave 1 ParticleWrapper vtable RVA classification (RU == EN).
    {
        const auto expPart = bw::ClassifyVfxParticleVtableRva(bw::kVfxVtableRvaExpPart01);
        EXPECT(expPart.kind == bw::VfxParticleClass::ExpPart01);
        EXPECT(expPart.classIdHash == HashVfxClassIdAscii("exppart01", 9u));
        EXPECT(!expPart.isSustained);

        const auto expSmoke = bw::ClassifyVfxParticleVtableRva(bw::kVfxVtableRvaExpSmoke01);
        EXPECT(expSmoke.kind == bw::VfxParticleClass::ExpSmoke01);
        EXPECT(expSmoke.classIdHash == HashVfxClassIdAscii("expsmoke01", 10u));
        EXPECT(!expSmoke.isSustained);

        const auto expJunk = bw::ClassifyVfxParticleVtableRva(bw::kVfxVtableRvaExplosionJunk);
        EXPECT(expJunk.kind == bw::VfxParticleClass::ExplosionJunk);
        EXPECT(expJunk.classIdHash == HashVfxClassIdAscii("explosionjunk", 13u));
        EXPECT(!expJunk.isSustained);

        const auto shellHit = bw::ClassifyVfxParticleVtableRva(bw::kVfxVtableRvaShellHit);
        EXPECT(shellHit.kind == bw::VfxParticleClass::ShellHit);
        EXPECT(shellHit.classIdHash == HashVfxClassIdAscii("shellhit", 8u));
        EXPECT(!shellHit.isSustained);

        const auto fire01 = bw::ClassifyVfxParticleVtableRva(bw::kVfxVtableRvaFire01);
        EXPECT(fire01.kind == bw::VfxParticleClass::Fire01);
        EXPECT(fire01.classIdHash == HashVfxClassIdAscii("fire01", 6u));
        EXPECT(fire01.isSustained);

        const auto flame = bw::ClassifyVfxParticleVtableRva(bw::kVfxVtableRvaFlameThrower);
        EXPECT(flame.kind == bw::VfxParticleClass::FlameThrower);
        EXPECT(flame.classIdHash == HashVfxClassIdAscii("flamethrower", 12u));
        EXPECT(flame.isSustained);

        const auto rocket1 = bw::ClassifyVfxParticleVtableRva(bw::kVfxVtableRvaRocketSmoke1);
        const auto rocket2 = bw::ClassifyVfxParticleVtableRva(bw::kVfxVtableRvaRocketSmoke2);
        EXPECT(rocket1.kind == bw::VfxParticleClass::RocketSmoke && rocket1.isSustained);
        EXPECT(rocket2.kind == bw::VfxParticleClass::RocketSmoke && rocket2.isSustained);
        EXPECT(rocket1.classIdHash == HashVfxClassIdAscii("rocketsmoke", 11u));
        EXPECT(rocket2.classIdHash == rocket1.classIdHash);

        // Wave 2B ParticleWrapper vtable RVA classification (RU == EN).
        const auto smoke01 = bw::ClassifyVfxParticleVtableRva(bw::kVfxVtableRvaSmoke01);
        EXPECT(smoke01.kind == bw::VfxParticleClass::Smoke01);
        EXPECT(smoke01.className != nullptr && std::strcmp(smoke01.className, "smoke01") == 0);
        EXPECT(smoke01.classIdHash == HashVfxClassIdAscii("smoke01", 7u));
        EXPECT(smoke01.isSustained);

        const auto smoke03 = bw::ClassifyVfxParticleVtableRva(bw::kVfxVtableRvaSmoke03);
        EXPECT(smoke03.kind == bw::VfxParticleClass::Smoke03);
        EXPECT(smoke03.className != nullptr && std::strcmp(smoke03.className, "smoke03") == 0);
        EXPECT(smoke03.classIdHash == HashVfxClassIdAscii("smoke03", 7u));
        EXPECT(smoke03.isSustained);

        const auto gasCloud = bw::ClassifyVfxParticleVtableRva(bw::kVfxVtableRvaGasCloud);
        EXPECT(gasCloud.kind == bw::VfxParticleClass::GasCloud);
        EXPECT(gasCloud.className != nullptr && std::strcmp(gasCloud.className, "gascloud") == 0);
        EXPECT(gasCloud.classIdHash == HashVfxClassIdAscii("gascloud", 8u));
        EXPECT(gasCloud.isSustained);

        const auto vehSmoke01 = bw::ClassifyVfxParticleVtableRva(bw::kVfxVtableRvaVehicleSmoke01);
        EXPECT(vehSmoke01.kind == bw::VfxParticleClass::VehicleSmoke01);
        EXPECT(vehSmoke01.className != nullptr && std::strcmp(vehSmoke01.className, "vehiclesmoke01") == 0);
        EXPECT(vehSmoke01.classIdHash == HashVfxClassIdAscii("vehiclesmoke01", 14u));
        EXPECT(vehSmoke01.isSustained);

        const auto vehSmoke02 = bw::ClassifyVfxParticleVtableRva(bw::kVfxVtableRvaVehicleSmoke02);
        EXPECT(vehSmoke02.kind == bw::VfxParticleClass::VehicleSmoke02);
        EXPECT(vehSmoke02.className != nullptr && std::strcmp(vehSmoke02.className, "vehiclesmoke02") == 0);
        EXPECT(vehSmoke02.classIdHash == HashVfxClassIdAscii("vehiclesmoke02", 14u));
        EXPECT(vehSmoke02.isSustained);

        const auto bloodSplash = bw::ClassifyVfxParticleVtableRva(bw::kVfxVtableRvaBloodSplash);
        EXPECT(bw::kVfxVtableRvaBloodSplash == bw::kVtableRvaBloodSplash);
        EXPECT(bloodSplash.kind == bw::VfxParticleClass::BloodSplash);
        EXPECT(bloodSplash.className != nullptr && std::strcmp(bloodSplash.className, "bloodsplash") == 0);
        EXPECT(bloodSplash.classIdHash == HashVfxClassIdAscii("bloodsplash", 11u));
        EXPECT(!bloodSplash.isSustained);

        const auto flyingJunk = bw::ClassifyVfxParticleVtableRva(bw::kVfxVtableRvaFlyingJunk);
        EXPECT(flyingJunk.kind == bw::VfxParticleClass::FlyingJunk);
        EXPECT(flyingJunk.className != nullptr && std::strcmp(flyingJunk.className, "flyingjunk") == 0);
        EXPECT(flyingJunk.classIdHash == HashVfxClassIdAscii("flyingjunk", 10u));
        EXPECT(!flyingJunk.isSustained);

        // Unmapped particle classes must remain unclassified (None).
        EXPECT(bw::ClassifyVfxParticleVtableRva(0u).kind == bw::VfxParticleClass::None);
        EXPECT(bw::ClassifyVfxParticleVtableRva(0x003D0000u).kind == bw::VfxParticleClass::None);
        EXPECT(bw::ClassifyVfxParticleVtableRva(0xFFFFFFFFu).kind == bw::VfxParticleClass::None);
    }

    // 2. TracerAmmo color classification (ballistic vs Unborn plasma: B > R + 40).
    {
        EXPECT(!bw::IsTracerColorUnborn(0xFFFFB030u)); // warm amber ballistic
        EXPECT(!bw::IsTracerColorUnborn(0xFFFF2020u)); // red ballistic
        EXPECT(!bw::IsTracerColorUnborn(0xFF40FF40u)); // green tracer
        EXPECT(!bw::IsTracerColorUnborn(0xFFFFFFFFu)); // white tracer
        EXPECT(!bw::IsTracerColorUnborn(0xFF64008Cu)); // boundary: R=100, B=140 (B == R + 40)
        EXPECT(bw::ClassifyTracerClassIdHash(0xFFFFB030u) == HashVfxClassIdAscii("tracerammo", 10u));

        EXPECT(bw::IsTracerColorUnborn(0xFF20F0FFu));  // cyan Unborn plasma
        EXPECT(bw::IsTracerColorUnborn(0xFF3050FFu));  // blue Unborn plasma
        EXPECT(bw::IsTracerColorUnborn(0xFF64008Du));  // boundary: R=100, B=141 (B == R + 41)
        EXPECT(bw::ClassifyTracerClassIdHash(0xFF20F0FFu) == HashVfxClassIdAscii("tracerunborn", 12u));
    }

    // 3. Ex01, FireShape01, BulletHit, BulletHitLS struct builders.
    {
        alignas(16) uint8_t fxBuf[0x100]{};
        auto writeU32 = [&](size_t off, uint32_t v) { std::memcpy(fxBuf + off, &v, sizeof(v)); };
        auto writeF32 = [&](size_t off, float v) { std::memcpy(fxBuf + off, &v, sizeof(v)); };
        auto writeQuad = [&](float cx, float cy, float cz, float halfSide) {
            const float pts[4][3] = {
                {cx - halfSide, cy - halfSide, cz},
                {cx + halfSide, cy - halfSide, cz},
                {cx + halfSide, cy + halfSide, cz},
                {cx - halfSide, cy + halfSide, cz},
            };
            for (size_t i = 0u; i < 4u; ++i) {
                std::memcpy(fxBuf + 0x50u + i * 0x18u, pts[i], sizeof(pts[i]));
            }
        };

        // Active Ex01 quad at (10, 20, 1.5), halfSide = 1.5 -> halfDiag = sqrt(4.5) ~ 2.1213
        writeU32(0x38u, 1500u);
        writeU32(0x3Cu, 1000u);
        writeU32(0x40u, 2200u);
        writeQuad(10.0f, 20.0f, 1.5f, 1.5f);

        BwDx7VfxEvent exEvt{};
        EXPECT(bw::BuildEx01VfxEvent(fxBuf, exEvt));
        EXPECT(exEvt.structSize == sizeof(BwDx7VfxEvent));
        EXPECT(exEvt.classIdHash == HashVfxClassIdAscii("ex01", 4u));
        EXPECT(exEvt.eventKey == bw::MakeVfxOneShotEventKey(fxBuf, 1000u));
        EXPECT(std::fabs(exEvt.origin[0] - 10.0f) < 1e-4f);
        EXPECT(std::fabs(exEvt.origin[1] - 20.0f) < 1e-4f);
        EXPECT(std::fabs(exEvt.origin[2] - 1.5f) < 1e-4f);
        EXPECT(std::fabs(exEvt.scale - std::sqrt(4.5f)) < 1e-3f);
        EXPECT(std::fabs(exEvt.startTimeSec - 1.0f) < 1e-4f);

        // Inactive Ex01 rejected.
        writeU32(0x38u, 900u);
        EXPECT(!bw::BuildEx01VfxEvent(fxBuf, exEvt));
        writeU32(0x38u, 2300u);
        EXPECT(!bw::BuildEx01VfxEvent(fxBuf, exEvt));

        // Active FireShape01 (null vtable -> quad fallback, scale at +0xD8).
        writeU32(0x38u, 1500u);
        writeF32(0xD8u, 2.25f);
        BwDx7VfxEmitter fireEm{};
        EXPECT(bw::BuildFireShape01VfxEmitter(fxBuf, fireEm));
        EXPECT(fireEm.structSize == sizeof(BwDx7VfxEmitter));
        EXPECT(fireEm.classIdHash == HashVfxClassIdAscii("fireshape01", 11u));
        EXPECT(fireEm.emitterKey == static_cast<uint64_t>(reinterpret_cast<uintptr_t>(fxBuf)));
        EXPECT(std::fabs(fireEm.origin[0] - 10.0f) < 1e-4f);
        EXPECT(std::fabs(fireEm.scale - 2.25f) < 1e-4f);

        // BulletHit & BulletHitLS time-window gating (curTime > startTime && curTime <= endTime).
        BwDx7VfxEvent bhEvt{};
        EXPECT(bw::BuildBulletHitVfxEvent(fxBuf, false, bhEvt));
        EXPECT(bhEvt.classIdHash == HashVfxClassIdAscii("bullethit", 9u));
        EXPECT(bw::BuildBulletHitVfxEvent(fxBuf, true, bhEvt));
        EXPECT(bhEvt.classIdHash == HashVfxClassIdAscii("bullethitls", 11u));
        writeU32(0x38u, 1000u); // curTime == startTime -> must reject
        EXPECT(!bw::BuildBulletHitVfxEvent(fxBuf, false, bhEvt));
        writeU32(0x38u, 2201u); // curTime > endTime -> must reject
        EXPECT(!bw::BuildBulletHitVfxEvent(fxBuf, true, bhEvt));
    }

    // 4. TracerAmmo struct builder (segment + forward + color classification).
    {
        alignas(16) uint8_t trBuf[0x100]{};
        const float p0[3] = {1.0f, 2.0f, 3.0f};
        const float p1[3] = {5.0f, 2.0f, 3.0f};
        const float width = 0.22f;
        const uint32_t unbornColor = 0xFF10E0FFu;
        std::memcpy(trBuf + 0xC0u, p0, sizeof(p0));
        std::memcpy(trBuf + 0xCCu, p1, sizeof(p1));
        std::memcpy(trBuf + 0xD8u, &width, sizeof(width));
        std::memcpy(trBuf + 0x54u, &unbornColor, sizeof(unbornColor));

        BwDx7VfxEmitter trEm{};
        EXPECT(bw::BuildTracerAmmoVfxEmitter(trBuf, trEm));
        EXPECT(trEm.classIdHash == HashVfxClassIdAscii("tracerunborn", 12u));
        EXPECT(trEm.flags == (kVfxFlagHasEndPos | kVfxFlagHasForward | kVfxFlagHasColorRgb));
        EXPECT(std::fabs(trEm.origin[0] - 1.0f) < 1e-4f && std::fabs(trEm.endPos[0] - 5.0f) < 1e-4f);
        EXPECT(std::fabs(trEm.forward[0] - 1.0f) < 1e-4f && std::fabs(trEm.forward[1]) < 1e-4f);
        EXPECT(trEm.colorRgb == 0x0010E0FFu);

        const uint32_t ballisticColor = 0xFFFFAA33u;
        std::memcpy(trBuf + 0x54u, &ballisticColor, sizeof(ballisticColor));
        EXPECT(bw::BuildTracerAmmoVfxEmitter(trBuf, trEm));
        EXPECT(trEm.classIdHash == HashVfxClassIdAscii("tracerammo", 10u));
        EXPECT(trEm.colorRgb == 0x00FFAA33u);

        // Zero-length tracer segment rejected.
        std::memcpy(trBuf + 0xCCu, p0, sizeof(p0));
        EXPECT(!bw::BuildTracerAmmoVfxEmitter(trBuf, trEm));
    }

    // 5. ParticleWrapper builders (ExpPart01 one-shot, RocketSmoke lead particle, FlameThrower nozzle+forward).
    {
        alignas(16) uint8_t particles[3u * 0x54u]{};
        auto setParticle = [&](size_t idx, float x, float y, float z, uint32_t age, uint32_t life) {
            uint8_t* p = particles + idx * 0x54u;
            const float pt[3] = {x, y, z};
            std::memcpy(p + 0x00u, pt, sizeof(pt));
            std::memcpy(p + 0x0Cu, pt, sizeof(pt));
            std::memcpy(p + 0x18u, pt, sizeof(pt));
            std::memcpy(p + 0x24u, pt, sizeof(pt));
            std::memcpy(p + 0x30u, &age, sizeof(age));
            std::memcpy(p + 0x34u, &life, sizeof(life));
        };
        setParticle(0u, 0.0f, 0.0f, 2.0f, 500u, 1000u);  // oldest
        setParticle(1u, 10.0f, 0.0f, 2.0f, 200u, 1000u); // middle
        setParticle(2u, 20.0f, 0.0f, 2.0f, 10u, 1000u);  // youngest (missile/nozzle lead!)

        alignas(16) uint8_t fxObj[0x100]{};
        const uint32_t startTime = 3500u;
        const uint8_t* arrPtr = particles;
        const uint32_t count = 3u;
        std::memcpy(fxObj + 0x3Cu, &startTime, sizeof(startTime));
        std::memcpy(fxObj + 0x48u + 0x0Cu, &arrPtr, sizeof(arrPtr));
        std::memcpy(fxObj + 0x48u + 0x24u, &count, sizeof(count));

        BwDx7VfxEvent partEvt{};
        EXPECT(bw::BuildParticleWrapperVfxEvent(
            bw::ClassifyVfxParticleVtableRva(bw::kVfxVtableRvaExpPart01),
            fxObj,
            fxObj + 0x48u,
            partEvt
        ));
        EXPECT(partEvt.classIdHash == HashVfxClassIdAscii("exppart01", 9u));
        EXPECT(std::fabs(partEvt.origin[0] - 10.0f) < 1e-3f);
        EXPECT(partEvt.eventKey == bw::MakeVfxOneShotEventKey(fxObj, startTime));

        // RocketSmoke must track the youngest/lead particle (x = 20), not the midpoint (x = 10)!
        BwDx7VfxEmitter rocketEm{};
        EXPECT(bw::BuildParticleWrapperVfxEmitter(
            bw::ClassifyVfxParticleVtableRva(bw::kVfxVtableRvaRocketSmoke1),
            fxObj,
            fxObj + 0x48u,
            rocketEm
        ));
        EXPECT(rocketEm.classIdHash == HashVfxClassIdAscii("rocketsmoke", 11u));
        EXPECT(std::fabs(rocketEm.origin[0] - 20.0f) < 1e-3f);
        EXPECT((rocketEm.flags & kVfxFlagHasForward) != 0u);
        EXPECT(rocketEm.forward[0] > 0.99f);

        // FlameThrower originates at nozzle (x = 20) and aims toward plume centroid (x = 10 -> -X).
        BwDx7VfxEmitter flameEm{};
        EXPECT(bw::BuildParticleWrapperVfxEmitter(
            bw::ClassifyVfxParticleVtableRva(bw::kVfxVtableRvaFlameThrower),
            fxObj,
            fxObj + 0x48u,
            flameEm
        ));
        EXPECT(flameEm.classIdHash == HashVfxClassIdAscii("flamethrower", 12u));
        EXPECT(std::fabs(flameEm.origin[0] - 20.0f) < 1e-3f);
        EXPECT((flameEm.flags & kVfxFlagHasForward) != 0u);
        EXPECT(flameEm.forward[0] < -0.99f);

        // 5b. Wave 2B sustained BaseSmoke emitters (Smoke01, Smoke03, GasCloud, VehicleSmoke01, VehicleSmoke02):
        //     lead-particle origin tracking (x = 20), effectSize (+0xB0) clamping, and effectColorRgb (+0xAC) tint gating.
        auto setBaseSmokeParams = [&](uint32_t colorRgb, float effectSize) {
            std::memcpy(fxObj + bw::kVfxBaseSmokeColorRgbOffset, &colorRgb, sizeof(colorRgb));
            std::memcpy(fxObj + bw::kVfxBaseSmokeSizeOffset, &effectSize, sizeof(effectSize));
        };

        // VehicleSmoke01 / VehicleSmoke02 / Smoke01 / Smoke03 propagate valid tint (>= 48) and lead origin.
        const uint32_t tintableRvas[4] = {
            bw::kVfxVtableRvaSmoke01,
            bw::kVfxVtableRvaSmoke03,
            bw::kVfxVtableRvaVehicleSmoke01,
            bw::kVfxVtableRvaVehicleSmoke02,
        };
        for (uint32_t rva : tintableRvas) {
            const auto cls = bw::ClassifyVfxParticleVtableRva(rva);
            setBaseSmokeParams(0x00D84820u, 1.65f);
            BwDx7VfxEmitter em{};
            EXPECT(bw::BuildParticleWrapperVfxEmitter(cls, fxObj, fxObj + 0x48u, em));
            EXPECT(em.classIdHash == cls.classIdHash);
            EXPECT(em.emitterKey == static_cast<uint64_t>(reinterpret_cast<uintptr_t>(fxObj)));
            EXPECT(std::fabs(em.origin[0] - 20.0f) < 1e-3f);
            EXPECT(std::fabs(em.endPos[0] - 20.0f) < 1e-3f);
            EXPECT(std::fabs(em.scale - 1.65f) < 1e-4f);
            EXPECT(em.colorRgb == 0x00D84820u);
            EXPECT((em.flags & kVfxFlagHasColorRgb) != 0u);
        }

        // Tint gating edge cases on Smoke03:
        const auto clsSmoke03 = bw::ClassifyVfxParticleVtableRva(bw::kVfxVtableRvaSmoke03);
        {
            BwDx7VfxEmitter em{};
            // Exact threshold (max channel == 64) -> accepted.
            setBaseSmokeParams(0x00004000u, 0.20f); // size clamps to 0.45f
            EXPECT(bw::BuildParticleWrapperVfxEmitter(clsSmoke03, fxObj, fxObj + 0x48u, em));
            EXPECT(std::fabs(em.scale - 0.45f) < 1e-4f);
            EXPECT(em.colorRgb == 0x00004000u && (em.flags & kVfxFlagHasColorRgb) != 0u);

            // Retail VehicleSmoke01 ctor default 0x0032270E (max channel == 50 < 64) -> ignored so dust keeps calibrated palette.
            setBaseSmokeParams(0x0032270Eu, 5.0f); // size clamps to 2.5f
            EXPECT(bw::BuildParticleWrapperVfxEmitter(clsSmoke03, fxObj, fxObj + 0x48u, em));
            EXPECT(std::fabs(em.scale - 2.5f) < 1e-4f);
            EXPECT(em.colorRgb == 0u && (em.flags & kVfxFlagHasColorRgb) == 0u);

            // Zero color & non-positive / NaN effectSize -> untinted, scale fallback 1.0f.
            setBaseSmokeParams(0u, 0.04f);
            EXPECT(bw::BuildParticleWrapperVfxEmitter(clsSmoke03, fxObj, fxObj + 0x48u, em));
            EXPECT(std::fabs(em.scale - 1.0f) < 1e-4f);
            EXPECT(em.colorRgb == 0u && (em.flags & kVfxFlagHasColorRgb) == 0u);

            setBaseSmokeParams(0xFFAA8866u, std::numeric_limits<float>::quiet_NaN()); // > 0x00FFFFFF rejected
            EXPECT(bw::BuildParticleWrapperVfxEmitter(clsSmoke03, fxObj, fxObj + 0x48u, em));
            EXPECT(std::fabs(em.scale - 1.0f) < 1e-4f);
            EXPECT(em.colorRgb == 0u && (em.flags & kVfxFlagHasColorRgb) == 0u);
        }

        // GasCloud tracks lead particle & scales by effectSize, but NEVER propagates effectColorRgb.
        {
            const auto clsGas = bw::ClassifyVfxParticleVtableRva(bw::kVfxVtableRvaGasCloud);
            setBaseSmokeParams(0x00FF4020u, 1.35f);
            BwDx7VfxEmitter gasEm{};
            EXPECT(bw::BuildParticleWrapperVfxEmitter(clsGas, fxObj, fxObj + 0x48u, gasEm));
            EXPECT(gasEm.classIdHash == HashVfxClassIdAscii("gascloud", 8u));
            EXPECT(std::fabs(gasEm.origin[0] - 20.0f) < 1e-3f);
            EXPECT(std::fabs(gasEm.scale - 1.35f) < 1e-4f);
            EXPECT(gasEm.colorRgb == 0u);
            EXPECT((gasEm.flags & kVfxFlagHasColorRgb) == 0u);
        }

        // 5c. Wave 2B one-shot BaseSmoke events (BloodSplash, FlyingJunk):
        //     deterministic eventKey, centroid origin (x = 10), effectSize clamp [0.5, 2.2], always untinted.
        const uint32_t wave2bOneShotRvas[2] = {
            bw::kVfxVtableRvaBloodSplash,
            bw::kVfxVtableRvaFlyingJunk,
        };
        for (uint32_t rva : wave2bOneShotRvas) {
            const auto cls = bw::ClassifyVfxParticleVtableRva(rva);
            BwDx7VfxEvent ev{};

            setBaseSmokeParams(0x00CC2020u, 1.45f);
            EXPECT(bw::BuildParticleWrapperVfxEvent(cls, fxObj, fxObj + 0x48u, ev));
            EXPECT(ev.classIdHash == cls.classIdHash);
            EXPECT(ev.eventKey == bw::MakeVfxOneShotEventKey(fxObj, startTime));
            EXPECT(std::fabs(ev.origin[0] - 10.0f) < 1e-3f);
            EXPECT(std::fabs(ev.scale - 1.45f) < 1e-4f);
            EXPECT(ev.colorRgb == 0u && ev.flags == 0u);

            setBaseSmokeParams(0x00FFFFFFu, 0.20f); // clamps to 0.5f
            EXPECT(bw::BuildParticleWrapperVfxEvent(cls, fxObj, fxObj + 0x48u, ev));
            EXPECT(std::fabs(ev.scale - 0.5f) < 1e-4f);
            EXPECT(ev.colorRgb == 0u && ev.flags == 0u);

            setBaseSmokeParams(0x00FFFFFFu, 4.50f); // clamps to 2.2f
            EXPECT(bw::BuildParticleWrapperVfxEvent(cls, fxObj, fxObj + 0x48u, ev));
            EXPECT(std::fabs(ev.scale - 2.2f) < 1e-4f);
            EXPECT(ev.colorRgb == 0u && ev.flags == 0u);

            setBaseSmokeParams(0u, 0.05f); // <= 0.05f falls back to 1.0f
            EXPECT(bw::BuildParticleWrapperVfxEvent(cls, fxObj, fxObj + 0x48u, ev));
            EXPECT(std::fabs(ev.scale - 1.0f) < 1e-4f);
            EXPECT(ev.colorRgb == 0u && ev.flags == 0u);

            setBaseSmokeParams(0u, std::numeric_limits<float>::quiet_NaN());
            EXPECT(bw::BuildParticleWrapperVfxEvent(cls, fxObj, fxObj + 0x48u, ev));
            EXPECT(std::fabs(ev.scale - 1.0f) < 1e-4f);
        }
    }

    // 6. WeaponFlash event builder and FoW-safe owner visibility gating
    //    (visible on-foot shooter, FoW-hidden undiscovered & previously-seen shooters,
    //    and boarded-in-vehicle shooter).
    {
        int dummyWeapon = 0;
        const float pos[3] = {4.0f, 5.0f, 1.8f};
        BwDx7VfxEvent wf1{};
        BwDx7VfxEvent wf2{};
        EXPECT(bw::BuildWeaponFlashVfxEvent(&dummyWeapon, 1u, pos, wf1));
        EXPECT(bw::BuildWeaponFlashVfxEvent(&dummyWeapon, 2u, pos, wf2));
        EXPECT(wf1.classIdHash == HashVfxClassIdAscii("weaponflash", 11u));
        EXPECT(wf1.eventKey != wf2.eventKey);
        EXPECT(std::fabs(wf1.origin[2] - 1.8f) < 1e-4f);
        const float badPos[3] = {std::numeric_limits<float>::quiet_NaN(), 0.0f, 0.0f};
        EXPECT(!bw::BuildWeaponFlashVfxEvent(&dummyWeapon, 3u, badPos, wf1));

        // Synthetic PlayerLibrary with local player and enemy player.
        alignas(16) uint8_t localPlayer[0x60]{};
        alignas(16) uint8_t enemyPlayer[0x60]{};
        const uint32_t isLocalOne = 1u;
        const uint32_t isLocalZero = 0u;
        std::memcpy(localPlayer + bw::kPlayerIsLocalFlagOffset, &isLocalOne, sizeof(isLocalOne));
        std::memcpy(enemyPlayer + bw::kPlayerIsLocalFlagOffset, &isLocalZero, sizeof(isLocalZero));

        const void* playerPtrs[2] = {localPlayer, enemyPlayer};
        alignas(16) uint8_t playerLib[0x40]{};
        const void* cachedLocal = localPlayer;
        const uintptr_t pBegin = reinterpret_cast<uintptr_t>(&playerPtrs[0]);
        const uintptr_t pEnd = reinterpret_cast<uintptr_t>(&playerPtrs[2]);
        std::memcpy(playerLib + bw::kPlayerLibraryCachedLocalOffset, &cachedLocal, sizeof(cachedLocal));
        std::memcpy(playerLib + bw::kPlayerLibraryVecBeginOffset, &pBegin, sizeof(pBegin));
        std::memcpy(playerLib + bw::kPlayerLibraryVecEndOffset, &pEnd, sizeof(pEnd));

        auto initEmptyVisList = [](bw::RetailVisibilityNode& sentinel, bw::RetailVisibilityList& list) {
            sentinel.next = &sentinel;
            sentinel.prev = &sentinel;
            sentinel.value = nullptr;
            list.head = &sentinel;
            list.size = 0u;
        };
        auto initSingleVisList = [](
            bw::RetailVisibilityNode& sentinel,
            bw::RetailVisibilityNode& entry,
            const void* playerPtr,
            bw::RetailVisibilityList& list
        ) {
            sentinel.next = &entry;
            sentinel.prev = &entry;
            sentinel.value = nullptr;
            entry.next = &sentinel;
            entry.prev = &sentinel;
            entry.value = playerPtr;
            list.head = &sentinel;
            list.size = 1u;
        };

        auto setBasicObjVis = [](
            uint8_t* objBytes,
            uint32_t classType,
            const void* renderItem,
            uint8_t isActive,
            uint8_t isVisible,
            const bw::RetailVisibilityList& visList
        ) {
            std::memcpy(objBytes + bw::kVfxBasicObjClassTypeOffset, &classType, sizeof(classType));
            std::memcpy(objBytes + bw::kVfxBasicObjRenderItemOffset, &renderItem, sizeof(renderItem));
            std::memcpy(objBytes + bw::kVfxBasicObjActiveFlagOffset, &isActive, sizeof(isActive));
            std::memcpy(objBytes + bw::kVfxBasicObjVisibleFlagOffset, &isVisible, sizeof(isVisible));
            std::memcpy(objBytes + bw::kVfxBasicObjVisibilityListOffset, &visList, sizeof(visList));
        };

        alignas(16) uint8_t weaponBuf[0x100]{};
        alignas(16) uint8_t charOwner[0x400]{};
        alignas(16) uint8_t vehicleObj[0x200]{};
        alignas(16) uint8_t renderItem[0xA0]{};
        float alphaFull = 1.0f;
        float alphaZero = 0.0f;
        std::memcpy(renderItem + bw::kVfxRenderItemFadeAlphaOffset, &alphaFull, sizeof(alphaFull));

        bw::RetailVisibilityNode visSentinel{};
        bw::RetailVisibilityNode visEntry{};
        bw::RetailVisibilityList visLocal{};
        initSingleVisList(visSentinel, visEntry, localPlayer, visLocal);

        bw::RetailVisibilityNode emptySentinel{};
        bw::RetailVisibilityList visEmpty{};
        initEmptyVisList(emptySentinel, visEmpty);

        bw::RetailVisibilityNode enemySentinel{};
        bw::RetailVisibilityNode enemyEntry{};
        bw::RetailVisibilityList visEnemyOnly{};
        initSingleVisList(enemySentinel, enemyEntry, enemyPlayer, visEnemyOnly);

        // Fail-closed on null weapon, null playerLibrary, or null owner.
        EXPECT(!bw::IsWeaponOwnerVisibleToPlayer(nullptr, playerLib));
        EXPECT(!bw::IsWeaponOwnerVisibleToPlayer(weaponBuf, nullptr));
        EXPECT(!bw::IsWeaponOwnerVisibleToPlayer(weaponBuf, playerLib)); // owner == nullptr

        // 6a. Visible on-foot shooter -> accepted.
        const void* ownerPtr = charOwner;
        std::memcpy(weaponBuf + bw::kVfxWeaponOwnerOffset, &ownerPtr, sizeof(ownerPtr));
        setBasicObjVis(charOwner, bw::kVfxBasicObjClassTypeChar, renderItem, 1u, 1u, visLocal);
        EXPECT(bw::IsWeaponOwnerVisibleToPlayer(weaponBuf, playerLib));

        // 6b. FoW-hidden undiscovered shooter (empty or enemy-only visibility list) -> rejected.
        setBasicObjVis(charOwner, bw::kVfxBasicObjClassTypeChar, renderItem, 1u, 1u, visEmpty);
        EXPECT(!bw::IsWeaponOwnerVisibleToPlayer(weaponBuf, playerLib));
        setBasicObjVis(charOwner, bw::kVfxBasicObjClassTypeChar, renderItem, 1u, 1u, visEnemyOnly);
        EXPECT(!bw::IsWeaponOwnerVisibleToPlayer(weaponBuf, playerLib));

        // 6c. Previously-seen shooter hidden by FoW (isVisible == 0 or fadeAlpha == 0 or isActive == 0) -> rejected.
        setBasicObjVis(charOwner, bw::kVfxBasicObjClassTypeChar, renderItem, 1u, 0u, visLocal);
        EXPECT(!bw::IsWeaponOwnerVisibleToPlayer(weaponBuf, playerLib));
        setBasicObjVis(charOwner, bw::kVfxBasicObjClassTypeChar, renderItem, 0u, 1u, visLocal);
        EXPECT(!bw::IsWeaponOwnerVisibleToPlayer(weaponBuf, playerLib));
        setBasicObjVis(charOwner, bw::kVfxBasicObjClassTypeChar, renderItem, 1u, 1u, visLocal);
        std::memcpy(renderItem + bw::kVfxRenderItemFadeAlphaOffset, &alphaZero, sizeof(alphaZero));
        EXPECT(!bw::IsWeaponOwnerVisibleToPlayer(weaponBuf, playerLib));
        std::memcpy(renderItem + bw::kVfxRenderItemFadeAlphaOffset, &alphaFull, sizeof(alphaFull));
        setBasicObjVis(charOwner, bw::kVfxBasicObjClassTypeChar, nullptr, 1u, 1u, visLocal);
        EXPECT(!bw::IsWeaponOwnerVisibleToPlayer(weaponBuf, playerLib));

        // 6d. Boarded-in-vehicle shooter uses boarded vehicle's visibility ([char + 0x3A4]):
        //     char itself is hidden (isVisible=0, visEmpty), while vehicle is visible -> accepted;
        //     when vehicle enters FoW (isVisible=0) -> rejected!
        setBasicObjVis(charOwner, bw::kVfxBasicObjClassTypeChar, nullptr, 0u, 0u, visEmpty);
        const void* vehPtr = vehicleObj;
        std::memcpy(charOwner + bw::kVfxCharBoardedVehicleOffset, &vehPtr, sizeof(vehPtr));
        setBasicObjVis(vehicleObj, 2u, renderItem, 1u, 1u, visLocal);
        EXPECT(bw::IsWeaponOwnerVisibleToPlayer(weaponBuf, playerLib));

        setBasicObjVis(vehicleObj, 2u, renderItem, 1u, 0u, visLocal);
        EXPECT(!bw::IsWeaponOwnerVisibleToPlayer(weaponBuf, playerLib));
        setBasicObjVis(vehicleObj, 2u, renderItem, 1u, 1u, visEmpty);
        EXPECT(!bw::IsWeaponOwnerVisibleToPlayer(weaponBuf, playerLib));
    }

    // 7. Expired Ex01 inside multi-second Combo stays tagged (without re-submitting a duplicate
    //    explosion) when previously handled by Tier-3 VFX, while never-seen expired Ex01 returns false.
    {
        struct Ex01Mock {
            uint32_t submitCalls = 0u;
            uint32_t vfxActive = 1u;
            uint32_t submitRet = 1u;
        };
        static Ex01Mock s_ex01;
        s_ex01 = Ex01Mock{};
        struct Ex01Fns {
            static HMODULE Query() noexcept { return reinterpret_cast<HMODULE>(static_cast<uintptr_t>(0x6901u)); }
            static uint32_t WINAPI IsActive() { return s_ex01.vfxActive; }
            static uint32_t WINAPI SubmitEvt(const BwDx7VfxEvent*) {
                ++s_ex01.submitCalls;
                return s_ex01.submitRet;
            }
            static bw::Dx7BridgeDispatch Resolve(HMODULE) noexcept {
                bw::Dx7BridgeDispatch d{};
                d.isVfxActive = &IsActive;
                d.submitVfxEvent = &SubmitEvt;
                return d;
            }
        };

        bw::ClearVfxBridgeRuntimeCaches();
        bw::RenderPassBridgeClient exClient(&Ex01Fns::Query, &Ex01Fns::Resolve);
        bw::ScopedSceneMode missionScope(exClient, SceneMode::Mission);

        alignas(16) uint8_t exBuf[0x100]{};
        auto writeU32 = [&](size_t off, uint32_t v) { std::memcpy(exBuf + off, &v, sizeof(v)); };
        const float pts[4][3] = {
            {0.0f, 0.0f, 1.0f}, {2.0f, 0.0f, 1.0f}, {2.0f, 2.0f, 1.0f}, {0.0f, 2.0f, 1.0f}
        };
        for (size_t i = 0u; i < 4u; ++i) {
            std::memcpy(exBuf + 0x50u + i * 0x18u, pts[i], sizeof(pts[i]));
        }

        // Never-seen expired Ex01 (curTime > endTime) must return false (no late spawn).
        writeU32(0x38u, 3000u);
        writeU32(0x3Cu, 1000u);
        writeU32(0x40u, 1600u);
        EXPECT(!bw::TrySubmitEx01VfxWithClient(exBuf, exClient));
        EXPECT(s_ex01.submitCalls == 0u);

        // Active Ex01 submits and records its eventKey.
        writeU32(0x38u, 1200u);
        EXPECT(bw::TrySubmitEx01VfxWithClient(exBuf, exClient));
        EXPECT(s_ex01.submitCalls == 1u);

        // Same Ex01 after endTime inside Combo still returns true (keeps ScopedVfxVanillaTag active)
        // WITHOUT calling SubmitVfxEvent again.
        writeU32(0x38u, 2500u);
        EXPECT(bw::TrySubmitEx01VfxWithClient(exBuf, exClient));
        EXPECT(s_ex01.submitCalls == 1u);

        // Turning VFX off fails closed immediately even for previously handled Ex01.
        s_ex01.vfxActive = 0u;
        EXPECT(!bw::TrySubmitEx01VfxWithClient(exBuf, exClient));
        bw::ClearVfxBridgeRuntimeCaches();
    }

    // 8. Stage 9 Wave 2 Weather: bw_config VfxWeather parsing, ABI v10 dispatch,
    //    BuildWeatherState (rain/snow + 17x17 terrain height grid), and fail-closed client gating.
    {
        // Config default & override
        const bw::Config defCfg = bw::ParseConfigText("");
        EXPECT(defCfg.graphics.vfxWeather);
        const bw::Config offCfg = bw::ParseConfigText("[Graphics]\nVfxWeather=0\n");
        EXPECT(!offCfg.graphics.vfxWeather);
        const bw::Config onCfg = bw::ParseConfigText("[Graphics]\nVfxWeather=true\n");
        EXPECT(onCfg.graphics.vfxWeather);

        // BuildWeatherState validation & synthetic landscape heightmap sampling
        alignas(16) uint8_t weatherObj[0x40]{};
        float positions[64][3]{};
        positions[0][0] = std::numeric_limits<float>::quiet_NaN();
        positions[1][0] = std::numeric_limits<float>::quiet_NaN();
        for (int i = 2; i < 33; ++i) {
            positions[i][0] = 100.0f;
            positions[i][1] = 180.0f;
            positions[i][2] = 10.0f;
        }
        for (int i = 33; i < 64; ++i) {
            positions[i][0] = 140.0f;
            positions[i][1] = 220.0f;
            positions[i][2] = 20.0f;
        }
        auto setWeatherObj = [&](
            int32_t dropCount,
            float vxMs, float vyMs, float vzMs,
            uint8_t isStreak,
            float dropHalf,
            const float (*posPtr)[3],
            float boxSz
        ) {
            std::memset(weatherObj, 0, sizeof(weatherObj));
            std::memcpy(weatherObj + bw::kVfxWeatherDropCountOffset, &dropCount, sizeof(dropCount));
            const float v[3] = {vxMs, vyMs, vzMs};
            std::memcpy(weatherObj + bw::kVfxWeatherVelPerMsOffset, v, sizeof(v));
            std::memcpy(weatherObj + bw::kVfxWeatherIsStreakModeOffset, &isStreak, sizeof(isStreak));
            std::memcpy(weatherObj + bw::kVfxWeatherDropHalfSizeOffset, &dropHalf, sizeof(dropHalf));
            std::memcpy(weatherObj + bw::kVfxWeatherPositionsPtrOffset, &posPtr, sizeof(posPtr));
            std::memcpy(weatherObj + bw::kVfxWeatherBoxSizeOffset, &boxSz, sizeof(boxSz));
        };

        // Synthetic CLandscape world: 512x512 map, height(x, y) = 0.02 * x + 0.01 * y
        // Retail CLandscape offsets verified in patch_active_pause: +0x10 width, +0x14 height, +0x18 int16_t* heightmap
        constexpr uint32_t kMapW = 512u;
        constexpr uint32_t kMapH = 512u;
        std::vector<int16_t> heightmap(static_cast<size_t>(kMapW) * kMapH, 0);
        for (uint32_t y = 0u; y < kMapH; ++y) {
            for (uint32_t x = 0u; x < kMapW; ++x) {
                const float h = 0.02f * static_cast<float>(x) + 0.01f * static_cast<float>(y);
                heightmap[static_cast<size_t>(y) * kMapW + x] =
                    static_cast<int16_t>(std::lround(h * 256.0f));
            }
        }
        alignas(16) uint8_t fakeWorld[0x40]{};
        const int16_t* hmPtr = heightmap.data();
        std::memcpy(fakeWorld + bw::kPauseWorldHmWidthOffset, &kMapW, sizeof(kMapW));
        std::memcpy(fakeWorld + bw::kPauseWorldHmHeightOffset, &kMapH, sizeof(kMapH));
        std::memcpy(fakeWorld + bw::kPauseWorldHmDataOffset, &hmPtr, sizeof(hmPtr));

        BwDx7WeatherState st{};
        EXPECT(!bw::BuildWeatherState(nullptr, fakeWorld, st));

        // Reject invalid dropCount / boxSize / NaN velocity
        setWeatherObj(0, 0.004f, 0.0f, -0.022f, 1u, 0.08f, positions, 40.0f);
        EXPECT(!bw::BuildWeatherState(weatherObj, fakeWorld, st));
        setWeatherObj(70000, 0.004f, 0.0f, -0.022f, 1u, 0.08f, positions, 40.0f);
        EXPECT(!bw::BuildWeatherState(weatherObj, fakeWorld, st));
        setWeatherObj(1000, 0.004f, 0.0f, -0.022f, 1u, 0.0f, positions, 40.0f);
        EXPECT(!bw::BuildWeatherState(weatherObj, fakeWorld, st));
        setWeatherObj(1000, 0.004f, 0.0f, -0.022f, 1u, 0.08f, positions, -1.0f);
        EXPECT(!bw::BuildWeatherState(weatherObj, fakeWorld, st));
        setWeatherObj(1000, std::numeric_limits<float>::quiet_NaN(), 0.0f, -0.022f, 1u, 0.08f, positions, 40.0f);
        EXPECT(!bw::BuildWeatherState(weatherObj, fakeWorld, st));

        // Valid Rain with terrain patch
        setWeatherObj(1000, 0.004f, -0.001f, -0.022f, 1u, 0.08f, positions, 40.0f);
        EXPECT(bw::BuildWeatherState(weatherObj, fakeWorld, st));
        EXPECT(st.structSize == sizeof(BwDx7WeatherState));
        EXPECT(st.weatherType == kWeatherTypeRain);
        EXPECT((st.flags & kWeatherFlagHasWindVel) != 0u);
        EXPECT((st.flags & kWeatherFlagHasTerrainGrid) != 0u);
        EXPECT(std::fabs(st.intensity - 1.0f) < 1.0e-5f);
        EXPECT(std::fabs(st.windVel[0] - 4.0f) < 1.0e-4f);
        EXPECT(std::fabs(st.windVel[1] - (-1.0f)) < 1.0e-4f);
        EXPECT(std::fabs(st.windVel[2] - (-22.0f)) < 1.0e-4f);
        EXPECT(std::fabs(st.terrainCenterX - 120.0f) < 1.0e-4f);
        EXPECT(std::fabs(st.terrainCenterY - 200.0f) < 1.0e-4f);
        EXPECT(std::fabs(st.terrainHalfExtent - 48.0f) < 1.0e-4f);
        // Center cell [8 * 17 + 8] at (120, 200): h = 0.02*120 + 0.01*200 = 4.4
        EXPECT(std::fabs(st.terrainZ[8u * 17u + 8u] - 4.4f) < 0.05f);
        // Corner [0] at (72, 152): h = 0.02*72 + 0.01*152 = 2.96
        EXPECT(std::fabs(st.terrainZ[0u] - 2.96f) < 0.05f);

        // Valid Snow without landscape world
        setWeatherObj(500, 0.002f, 0.001f, -0.003f, 0u, 0.12f, nullptr, 35.0f);
        EXPECT(bw::BuildWeatherState(weatherObj, nullptr, st));
        EXPECT(st.weatherType == kWeatherTypeSnow);
        EXPECT((st.flags & kWeatherFlagHasTerrainGrid) == 0u);
        EXPECT(std::fabs(st.intensity - 0.5f) < 1.0e-5f);

        // TrySubmitWeatherVfxWithClient gating (ABI v10, Mission, IsVfxActive, VfxWeather, SubmitWeather)
        struct WeatherMock {
            uint32_t vfxActive = 1u;
            uint32_t submitRet = 1u;
            uint32_t submitCalls = 0u;
            uint32_t lastType = 0u;
        };
        static WeatherMock s_wm;
        s_wm = WeatherMock{};
        struct WeatherFns {
            static HMODULE Query() noexcept { return reinterpret_cast<HMODULE>(static_cast<uintptr_t>(0x6910u)); }
            static uint32_t WINAPI IsActive() { return s_wm.vfxActive; }
            static uint32_t WINAPI SubmitWeather(const BwDx7WeatherState* s) {
                ++s_wm.submitCalls;
                s_wm.lastType = s ? s->weatherType : 0u;
                return s_wm.submitRet;
            }
            static bw::Dx7BridgeDispatch Resolve(HMODULE) noexcept {
                bw::Dx7BridgeDispatch d{};
                d.isVfxActive = &IsActive;
                d.submitWeather = &SubmitWeather;
                return d;
            }
        };

        bw::RenderPassBridgeClient wClient(&WeatherFns::Query, &WeatherFns::Resolve);
        setWeatherObj(1000, 0.004f, 0.0f, -0.022f, 1u, 0.08f, positions, 40.0f);

        // Outside Mission -> rejected
        EXPECT(!bw::TrySubmitWeatherVfxWithClient(weatherObj, fakeWorld, true, wClient));
        {
            bw::ScopedSceneMode bunkerScope(wClient, SceneMode::Bunker);
            EXPECT(!bw::TrySubmitWeatherVfxWithClient(weatherObj, fakeWorld, true, wClient));
        }
        {
            bw::ScopedSceneMode missionScope(wClient, SceneMode::Mission);
            // VfxWeather disabled -> rejected
            EXPECT(!bw::TrySubmitWeatherVfxWithClient(weatherObj, fakeWorld, false, wClient));
            // IsVfxActive == 0 -> rejected
            s_wm.vfxActive = 0u;
            EXPECT(!bw::TrySubmitWeatherVfxWithClient(weatherObj, fakeWorld, true, wClient));
            EXPECT(s_wm.submitCalls == 0u);
            // Active -> accepted
            s_wm.vfxActive = 1u;
            s_wm.submitRet = 1u;
            EXPECT(bw::TrySubmitWeatherVfxWithClient(weatherObj, fakeWorld, true, wClient));
            EXPECT(s_wm.submitCalls == 1u && s_wm.lastType == kWeatherTypeRain);
            // Backend returns 0 (missing assets) -> fail-closed false
            s_wm.submitRet = 0u;
            EXPECT(!bw::TrySubmitWeatherVfxWithClient(weatherObj, fakeWorld, true, wClient));
            EXPECT(s_wm.submitCalls == 2u);
        }
    }
}

void TestAchievementsSystemLogic() {
    using namespace bw;

    // 1. Catalog invariants: 24 unique entries, valid icon indices, zero em/en dashes.
    uint32_t count = 0u;
    const AchievementDef* cat = GetAchievementCatalog(count);
    EXPECT(cat != nullptr && count == 24u);
    for (uint32_t i = 0u; i < count; ++i) {
        EXPECT(static_cast<uint32_t>(cat[i].id) == i);
        EXPECT(cat[i].apiName != nullptr && cat[i].apiName[0] != '\0');
        EXPECT(cat[i].titleEn != nullptr && cat[i].titleEn[0] != '\0');
        EXPECT(cat[i].titleRu != nullptr && cat[i].titleRu[0] != '\0');
        EXPECT(cat[i].hintEn != nullptr && cat[i].hintEn[0] != '\0');
        EXPECT(cat[i].hintRu != nullptr && cat[i].hintRu[0] != '\0');
        EXPECT(cat[i].progressMax >= 1u);
        EXPECT(cat[i].iconIndex == i);
        EXPECT(FindAchievementByApiName(cat[i].apiName) == cat[i].id);
        // Zero em dash (U+2014 = E2 80 94) or en dash (U+2013 = E2 80 93) in player-facing strings.
        for (const char* s : {cat[i].titleEn, cat[i].titleRu, cat[i].hintEn, cat[i].hintRu}) {
            const std::string str(s);
            EXPECT(str.find("\xE2\x80\x94") == std::string::npos);
            EXPECT(str.find("\xE2\x80\x93") == std::string::npos);
        }
    }

    // 2. LocalJsonAchievementBackend atomic save/load + bitmask + progress round-trip.
    const auto tempDir = MakeUniqueTempDir(L"achievements_backend");
    const std::wstring storePath = (tempDir / L"achievements.json").wstring();
    {
        LocalJsonAchievementBackend be(storePath);
        be.SetClockOverrideForTest(1735689600ull);
        EXPECT(be.Load());
        EXPECT(be.GetUnlockedCount() == 0u);
        EXPECT(be.Unlock(AchievementId::MechNoFlyZone));
        EXPECT(!be.Unlock(AchievementId::MechNoFlyZone)); // idempotent
        EXPECT(be.GetRecord(AchievementId::MechNoFlyZone).unlockedAt == 1735689600ull);
        EXPECT(!be.AddProgress(AchievementId::MechDefusalExpert, 1u));
        EXPECT(!be.AddProgress(AchievementId::MechDefusalExpert, 1u));
        EXPECT(be.GetRecord(AchievementId::MechDefusalExpert).progress == 2u);
        EXPECT(be.AddProgress(AchievementId::MechDefusalExpert, 1u));
        EXPECT(be.IsUnlocked(AchievementId::MechDefusalExpert));
        EXPECT(!be.SetBitmaskBit(AchievementId::MissAllEndings, 0u));
        EXPECT(!be.SetBitmaskBit(AchievementId::MissAllEndings, 0u)); // duplicate bit
        EXPECT(!be.SetBitmaskBit(AchievementId::MissAllEndings, 2u));
        EXPECT(be.GetRecord(AchievementId::MissAllEndings).progress == 2u);
        EXPECT(be.SetBitmaskBit(AchievementId::MissAllEndings, 1u));
        EXPECT(be.IsUnlocked(AchievementId::MissAllEndings));
        EXPECT(be.GetUnlockedCount() == 3u);
    }
    {
        LocalJsonAchievementBackend reloaded(storePath);
        EXPECT(reloaded.Load());
        EXPECT(reloaded.GetUnlockedCount() == 3u);
        EXPECT(reloaded.IsUnlocked(AchievementId::MechNoFlyZone));
        EXPECT(reloaded.IsUnlocked(AchievementId::MechDefusalExpert));
        EXPECT(reloaded.IsUnlocked(AchievementId::MissAllEndings));
        EXPECT(reloaded.GetRecord(AchievementId::MissAllEndings).mask == 0x7u);
        EXPECT(reloaded.GetRecord(AchievementId::MechNoFlyZone).unlockedAt == 1735689600ull);
    }

    // 3. Sidecar JSON round-trip and fingerprint verification.
    {
        AchievementRunSidecar sc{};
        sc.missionLeaf = "mission_4";
        sc.saveSize = 4096000u;
        sc.saveMtime = 133000000000000000ull;
        sc.tainted = true;
        sc.m4DecidedSide = 2u;
        sc.m8aAlarmRaised = true;
        sc.defusedMineIds = {101u, 202u};
        sc.hijackCandidateUnitIds = {777u};
        const std::string json = SerializeAchievementSidecarJson(sc);
        AchievementRunSidecar parsed{};
        EXPECT(ParseAchievementSidecarJson(json, parsed));
        EXPECT(parsed.missionLeaf == "mission_4");
        EXPECT(parsed.tainted == true);
        EXPECT(parsed.m4DecidedSide == 2u);
        EXPECT(parsed.m8aAlarmRaised == true);
        EXPECT(parsed.defusedMineIds.size() == 2u && parsed.defusedMineIds[1] == 202u);
        EXPECT(parsed.hijackCandidateUnitIds.size() == 1u && parsed.hijackCandidateUnitIds[0] == 777u);
        EXPECT(VerifySidecarFingerprint(parsed, 4096000u, 133000000005000000ull));
        EXPECT(!VerifySidecarFingerprint(parsed, 4096001u, 133000000000000000ull));
        // Missing mandatory field (`tainted`) must fail closed!
        AchievementRunSidecar incomplete{};
        EXPECT(!ParseAchievementSidecarJson(
            "{\"schema_version\":1,\"mission_leaf\":\"mission_4\",\"save_size\":10,\"save_mtime\":20,\"m8a_alarm_raised\":false}",
            incomplete
        ));
    }

    // 4. Console cheat whitelist vs tainting.
    EXPECT(!IsMissionConsoleCheatCommand(0u));  // quitter
    EXPECT(IsMissionConsoleCheatCommand(1u));   // hittingandhealing
    EXPECT(IsMissionConsoleCheatCommand(3u));   // immortalone
    EXPECT(IsMissionConsoleCheatCommand(5u));   // speedhack
    EXPECT(!IsMissionConsoleCheatCommand(10u)); // sfxon
    EXPECT(!IsBunkerConsoleCheatCommand(0u));   // quitter
    EXPECT(!IsBunkerConsoleCheatCommand(3u));   // getsetting
    EXPECT(IsBunkerConsoleCheatCommand(1u));    // soldierspawn
    EXPECT(IsBunkerConsoleCheatCommand(7u));    // ronny
    EXPECT(IsBunkerConsoleCheatCommand(14u));   // allvehicles

    // 5. Tracker state machine: all 24 achievements, MP fail-closed, cheat tainting, and mechanic windows.
    {
        const std::wstring trackerStore = (tempDir / L"tracker_all24.json").wstring();
        LocalJsonAchievementBackend be(trackerStore);
        std::vector<AchievementId> toasts;
        AchievementTrackerCore tr(&be, [&](AchievementId id) { toasts.push_back(id); });

        // MP fail-closed: nothing unlocks when isSafeSp == false.
        tr.OnMissionStartedFresh("Missions\\Tutorial\\Tutorial.mis");
        tr.OnDialogStarted("PlayerAttacksHimselfDial", false);
        EXPECT(!be.IsUnlocked(AchievementId::JokeTutFriendlyFire));

        // Tutorial gags (SP)
        tr.OnDialogStarted("PlayerAttacksHimselfDial", true);
        tr.OnDialogStarted("GETOUT_DIALOG", true);
        EXPECT(be.IsUnlocked(AchievementId::JokeTutFriendlyFire));
        EXPECT(be.IsUnlocked(AchievementId::JokeTutImpatientPilot));
        // Sapper trap & mine disarm must NOT count in Tutorial
        tr.OnPlayerCharDisarmedMine(501u, true);
        EXPECT(be.GetRecord(AchievementId::MechDefusalExpert).progress == 0u);

        // Mission 1: dialogs + mechanics
        tr.OnMissionStartedFresh("Missions\\Campaign\\Mission_1\\Mission_1.mis");
        tr.OnDialogStarted("Walking_Dialog", true);
        tr.OnDialogStarted("Hillbilly_Dialog", true);
        tr.OnDialogStarted("Graveyard_Dialog", true);
        EXPECT(be.IsUnlocked(AchievementId::JokeM1EnjoyTheWalk));
        EXPECT(be.IsUnlocked(AchievementId::MissM1Hermit));
        EXPECT(be.GetRecord(AchievementId::MissGhostsAndDemons).progress == 1u);

        // #1 No-Fly Zone (any weapon)
        AchievementKillEvent heliKill{};
        heliKill.attackerIsPlayer = true;
        heliKill.victimIsHostile = true;
        heliKill.victimClassType = kAchObjClassAirUnit;
        heliKill.victimOlbId = kAchOlbUnitHind;
        heliKill.ammoId = 1u;
        tr.OnKillEvent(heliKill, true);
        EXPECT(be.IsUnlocked(AchievementId::MechNoFlyZone));

        // #2 Silent Approach (knife)
        AchievementKillEvent knifeKill{};
        knifeKill.attackerIsPlayer = true;
        knifeKill.victimIsHostile = true;
        knifeKill.victimClassType = kAchObjClassChar;
        knifeKill.ammoId = kAchAmmoKnife;
        tr.OnKillEvent(knifeKill, true);
        EXPECT(be.IsUnlocked(AchievementId::MechSilentBlade));

        // #3 Over the Fence (climb -> kill within 30s)
        tr.OnPlayerCharClimbed(42u, 10000u);
        AchievementKillEvent climbKill{};
        climbKill.nowMs = 25000u;
        climbKill.attackerIsPlayer = true;
        climbKill.attackerObjectId = 42u;
        climbKill.victimIsHostile = true;
        climbKill.victimClassType = kAchObjClassChar;
        tr.OnKillEvent(climbKill, true);
        EXPECT(be.IsUnlocked(AchievementId::MechWallClimber));

        // #4 Road Gift (armored vehicle destroyed by mine/C4)
        AchievementKillEvent mineKill{};
        mineKill.attackerIsPlayer = true;
        mineKill.victimIsHostile = true;
        mineKill.victimClassType = kAchObjClassUnit;
        mineKill.victimOlbId = 14u; // T-55
        mineKill.viaPlayerMineOrC4 = true;
        tr.OnKillEvent(mineKill, true);
        EXPECT(be.IsUnlocked(AchievementId::MechSapperTrap));

        // #5 Finders Keepers (3 distinct enemy mines, skip own & duplicates)
        tr.OnPlayerMinePlaced(900u);
        tr.OnPlayerCharDisarmedMine(900u, true); // own mine ignored
        tr.OnPlayerCharDisarmedMine(901u, true);
        tr.OnPlayerCharDisarmedMine(901u, true); // duplicate ignored
        tr.OnPlayerCharDisarmedMine(902u, true);
        EXPECT(!be.IsUnlocked(AchievementId::MechDefusalExpert));
        tr.OnPlayerCharDisarmedMine(903u, true);
        EXPECT(be.IsUnlocked(AchievementId::MechDefusalExpert));

        // #6 Smoke Screen (within 10s of enemy fire)
        tr.OnPlayerUnitDamagedByEnemy(300u, 50000u);
        tr.OnPlayerUnitThrewSmoke(300u, 65000u); // too late (15s)
        EXPECT(!be.IsUnlocked(AchievementId::MechSmokeScreen));
        tr.OnPlayerUnitThrewSmoke(300u, 54000u); // within 4s
        EXPECT(be.IsUnlocked(AchievementId::MechSmokeScreen));

        // #7 Witness Me! (3 kills under a single Fly dose; upward timer jump resets streak across doses)
        tr.OnPlayerCharUsedFly(55u, 0u);
        for (uint32_t t : {20000u, 15000u}) {
            AchievementKillEvent flyKill{};
            flyKill.attackerIsPlayer = true;
            flyKill.attackerObjectId = 55u;
            flyKill.attackerFlyTimerMs = t;
            flyKill.victimIsHostile = true;
            flyKill.victimClassType = kAchObjClassChar;
            tr.OnKillEvent(flyKill, true);
        }
        EXPECT(!be.IsUnlocked(AchievementId::MechFlyHigh));
        // Second dose starts while active (prevFlyTimerMs > 0): streak must also reset!
        tr.OnPlayerCharUsedFly(55u, 12000u);
        {
            AchievementKillEvent dose2Kill1{};
            dose2Kill1.attackerIsPlayer = true;
            dose2Kill1.attackerObjectId = 55u;
            dose2Kill1.attackerFlyTimerMs = 28000u;
            dose2Kill1.victimIsHostile = true;
            dose2Kill1.victimClassType = kAchObjClassChar;
            tr.OnKillEvent(dose2Kill1, true);
            EXPECT(!be.IsUnlocked(AchievementId::MechFlyHigh));
        }
        // Even if timer is already lower than before after a mid-buff redose, streak stays reset.
        for (uint32_t t : {22000u, 12000u}) {
            AchievementKillEvent flyKill{};
            flyKill.attackerIsPlayer = true;
            flyKill.attackerObjectId = 55u;
            flyKill.attackerFlyTimerMs = t;
            flyKill.victimIsHostile = true;
            flyKill.victimClassType = kAchObjClassChar;
            tr.OnKillEvent(flyKill, true);
        }
        EXPECT(be.IsUnlocked(AchievementId::MechFlyHigh));

        // #8 Playing with Fire (Molotov)
        AchievementKillEvent fireKill{};
        fireKill.attackerIsPlayer = true;
        fireKill.victimIsHostile = true;
        fireKill.victimClassType = kAchObjClassChar;
        fireKill.ammoId = kAchAmmoMolotov;
        tr.OnKillEvent(fireKill, true);
        EXPECT(be.IsUnlocked(AchievementId::MechFireStarter));

        // #9 Eyes on Target (binoculars active + Dragunov long range)
        tr.OnPlayerCharFernglasStart(60u, 70000u);
        AchievementKillEvent snipKill{};
        snipKill.nowMs = 72000u;
        snipKill.attackerIsPlayer = true;
        snipKill.victimIsHostile = true;
        snipKill.victimClassType = kAchObjClassChar;
        snipKill.ammoId = kAchAmmoDragunov;
        snipKill.distance = 60.0f;
        tr.OnKillEvent(snipKill, true);
        EXPECT(be.IsUnlocked(AchievementId::MechSpotterSniper));
        tr.OnPlayerCharFernglasEnd(60u, 73000u);

        // #10 Clean Sweep (3 distinct hostiles in one hand grenade splash wave)
        for (uint32_t v = 1u; v <= 3u; ++v) {
            AchievementKillEvent gKill{};
            gKill.attackerIsPlayer = true;
            gKill.victimIsHostile = true;
            gKill.victimClassType = kAchObjClassChar;
            gKill.victimObjectId = 800u + v;
            gKill.ammoId = kAchAmmoGrenade;
            gKill.splashWaveId = 17u;
            tr.OnKillEvent(gKill, true);
        }
        EXPECT(be.IsUnlocked(AchievementId::MechGrenadeStrike));

        // #11 Under New Management (crew killed intact -> saved/reloaded -> player claims vehicle)
        tr.OnEnemyVehicleCrewEliminatedIntact(444u);
        const AchievementRunSidecar snap = tr.BuildSidecarSnapshot(12345u, 67890u);
        tr.OnMissionLoadedFromSave("mission_1", &snap);
        tr.OnUnitOwnershipTransferredToPlayer(444u, kAchOlbUnitHummer, false, true);
        EXPECT(be.IsUnlocked(AchievementId::MechCleanHijack));

        // #25 Unshakeable Faith (kirche olbId 162)
        AchievementKillEvent churchKill{};
        churchKill.attackerIsPlayer = true;
        churchKill.victimClassType = kAchObjClassBuild;
        churchKill.victimOlbId = kAchOlbBuildKirche;
        tr.OnKillEvent(churchKill, true);
        EXPECT(be.IsUnlocked(AchievementId::JokeToughChurch));

        // Remaining campaign secrets & gags
        tr.OnMissionStartedFresh("Mission_2.mis");
        tr.OnDialogStarted("Lunatic_Dialog", true);
        tr.OnMissionStartedFresh("Mission_3.mis");
        // Capturing an ordinary hostile Hummer in Mission 3 must NOT unlock #14!
        tr.OnUnitOwnershipTransferredToPlayer(701u, kAchOlbUnitHummer, false, true);
        EXPECT(!be.IsUnlocked(AchievementId::MissM3ContainerCar));
        // Discovering the hidden container Hummer ("hummer found") unlocks #14.
        tr.OnDialogStarted("hummer found", true);
        EXPECT(be.IsUnlocked(AchievementId::MissM3ContainerCar));

        tr.OnMissionStartedFresh("Mission_4.mis");
        tr.OnDialogStarted("Preacher_Dialog", true);
        EXPECT(be.IsUnlocked(AchievementId::MissGhostsAndDemons));
        tr.OnDialogStarted("TFR_Win_Dialog", true);
        EXPECT(!be.IsUnlocked(AchievementId::MissM4BothSides));
        tr.OnDialogStarted("Claw_Win_Dialog", true);
        EXPECT(be.IsUnlocked(AchievementId::MissM4BothSides));

        tr.OnMissionStartedFresh("Mission_7.mis");
        tr.OnTigerSpottedByPlayer(true);
        tr.OnUnitOwnershipTransferredToPlayer(702u, kAchOlbUnitBm21, false, true);
        tr.OnDialogStarted("Self_Destruct_Dialog", true);
        EXPECT(be.IsUnlocked(AchievementId::MissM7LastTiger));
        EXPECT(be.IsUnlocked(AchievementId::MissM7Bm21Snatch));
        EXPECT(be.IsUnlocked(AchievementId::JokeM7BeepingNoise));

        tr.OnMissionStartedFresh("Mission_8a.mis");
        tr.OnDialogStarted("MissionDial_1", true);
        EXPECT(be.IsUnlocked(AchievementId::MissM8aPerfectCover));

        // Custom / non-finale mission must NOT award MissAllEndings!
        tr.OnMissionStartedFresh("CustomMap.mis");
        tr.OnMissionExtroExecuted(1u, true);
        EXPECT(be.GetRecord(AchievementId::MissAllEndings).progress == 0u);

        tr.OnMissionStartedFresh("Mission_9a.mis");
        tr.OnMissionExtroExecuted(1u, true);
        tr.OnMissionStartedFresh("Mission_9b.mis");
        tr.OnMissionExtroExecuted(2u, true);
        tr.OnMissionExtroExecuted(3u, true);
        EXPECT(be.IsUnlocked(AchievementId::MissAllEndings));

        // All 24 unlocked exactly once!
        EXPECT(be.GetUnlockedCount() == 24u);
        EXPECT(toasts.size() == 24u);

        // Cheat taint test: bunker cheat carries into next fresh mission and blocks unlocks.
        const std::wstring taintStore = (tempDir / L"taint_test.json").wstring();
        LocalJsonAchievementBackend beTaint(taintStore);
        AchievementTrackerCore trTaint(&beTaint);
        trTaint.OnBunkerConsoleCommand(3u); // getsetting -> benign
        EXPECT(!trTaint.IsBunkerTainted());
        trTaint.OnBunkerConsoleCommand(7u); // ronny -> cheat!
        EXPECT(trTaint.IsBunkerTainted());
        trTaint.OnMissionStartedFresh("Mission_1.mis");
        EXPECT(trTaint.IsRunTainted());
        trTaint.OnDialogStarted("Walking_Dialog", true);
        EXPECT(!beTaint.IsUnlocked(AchievementId::JokeM1EnjoyTheWalk));
        // Fresh clean mission clears taint
        trTaint.OnMissionStartedFresh("Mission_1.mis");
        EXPECT(!trTaint.IsRunTainted());
        // Missing sidecar (e.g. deleted `.ach.json` + restart) forces fail-closed taint and clears stale leaf
        trTaint.OnMissionLoadedFromSave("", nullptr, false);
        EXPECT(trTaint.IsRunTainted());
        EXPECT(trTaint.ActiveMissionLeaf().empty());
        // Tampered sidecar also forces fail-closed taint
        trTaint.OnMissionLoadedFromSave("Mission_1.mis", nullptr, true);
        EXPECT(trTaint.IsRunTainted());
        trTaint.OnDialogStarted("Walking_Dialog", true);
        EXPECT(!beTaint.IsUnlocked(AchievementId::JokeM1EnjoyTheWalk));
        // Clean fresh start unlocks normally
        trTaint.OnMissionStartedFresh("Mission_1.mis");
        EXPECT(!trTaint.IsRunTainted());
        trTaint.OnDialogStarted("Walking_Dialog", true);
        EXPECT(beTaint.IsUnlocked(AchievementId::JokeM1EnjoyTheWalk));
    }

    // 6. Complex #1 (REQ-6) Binary Attribution & Hardening Unit Tests.
    {
        // 6a. Verified crew list offset constant (0x430) & passenger list offset (0x43C).
        EXPECT(kAchUnitCrewListOffset == 0x430u);
        EXPECT(kAchUnitPassListOffset == 0x43Cu);

        // 6b. Read-only diplomacy map lookup (enemy == 1 vs neutral == 0 vs friend == 2 vs sentinel/mismatch/self).
        struct FakeDiploNode {
            FakeDiploNode* left = nullptr;
            FakeDiploNode* parent = nullptr;
            FakeDiploNode* right = nullptr;
            uint32_t key = 0u;
            uint32_t relation = 0u;
        };
        static_assert(offsetof(FakeDiploNode, key) == kAchDiplomacyNodeKeyOffset);
        static_assert(offsetof(FakeDiploNode, relation) == kAchDiplomacyNodeRelationOffset);

        struct FakeDiploMap {
            uint32_t pad0 = 0u;
            FakeDiploNode* head = nullptr; // +0x04
            uint32_t size = 0u;
        };
        static_assert(offsetof(FakeDiploMap, head) == kAchDiplomacyMapHeadOffset);

        struct FakeDiploLookup {
            static const void* __thiscall LowerBound(const void* mapThis, const uint32_t* keyPtr) {
                const auto* m = static_cast<const FakeDiploMap*>(mapThis);
                if (!m || !m->head || !keyPtr) return nullptr;
                const uint32_t targetKey = *keyPtr;
                const FakeDiploNode* head = m->head;
                const FakeDiploNode* cur = head->parent; // root
                const FakeDiploNode* res = head;
                while (cur != nullptr) {
                    if (cur->key < targetKey) {
                        cur = cur->right;
                    } else {
                        res = cur;
                        cur = cur->left;
                    }
                }
                return res;
            }
        };

        FakeDiploNode head{};
        FakeDiploNode nodeNeutral{};
        FakeDiploNode nodeEnemy{};
        FakeDiploNode nodeFriend{};
        // BST: root = enemy (id 20, rel 1), left = neutral (id 10, rel 0), right = friend (id 30, rel 2)
        nodeNeutral.key = 10u; nodeNeutral.relation = kAchDiplomacyRelationNeutral;
        nodeEnemy.key   = 20u; nodeEnemy.relation   = kAchDiplomacyRelationEnemy;
        nodeFriend.key  = 30u; nodeFriend.relation  = kAchDiplomacyRelationFriend;
        nodeEnemy.left = &nodeNeutral;
        nodeEnemy.right = &nodeFriend;
        head.parent = &nodeEnemy;

        alignas(16) uint8_t localPlayer[0xC0]{};
        FakeDiploMap mapVal{};
        mapVal.head = &head;
        mapVal.size = 3u;
        std::memcpy(localPlayer + kAchPlayerDiplomacyMapOffset, &mapVal, sizeof(mapVal));
        const uint32_t localId = 1u;
        std::memcpy(localPlayer + kAchPlayerIdOffset, &localId, sizeof(localId));

        auto makePlayer = [](uint8_t (&buf)[0x60], uint32_t id) {
            std::memset(buf, 0, sizeof(buf));
            std::memcpy(buf + kAchPlayerIdOffset, &id, sizeof(id));
        };
        alignas(16) uint8_t neutralPlayer[0x60]{};
        alignas(16) uint8_t enemyPlayer[0x60]{};
        alignas(16) uint8_t allyPlayer[0x60]{};
        alignas(16) uint8_t unlistedLowPlayer[0x60]{};  // id 15 (lower_bound returns key 20 -> key mismatch!)
        alignas(16) uint8_t unlistedHighPlayer[0x60]{}; // id 99 (lower_bound returns head sentinel!)
        makePlayer(neutralPlayer, 10u);
        makePlayer(enemyPlayer, 20u);
        makePlayer(allyPlayer, 30u);
        makePlayer(unlistedLowPlayer, 15u);
        makePlayer(unlistedHighPlayer, 99u);

        auto makePartyObj = [](uint8_t (&buf)[0x1B0], const void* ownerPlayer) {
            std::memset(buf, 0, sizeof(buf));
            std::memcpy(buf + 0x198u, &ownerPlayer, sizeof(ownerPlayer));
        };
        alignas(16) uint8_t ownObj[0x1B0]{};
        alignas(16) uint8_t neutralObj[0x1B0]{};
        alignas(16) uint8_t enemyObj[0x1B0]{};
        alignas(16) uint8_t allyObj[0x1B0]{};
        alignas(16) uint8_t unlistedLowObj[0x1B0]{};
        alignas(16) uint8_t unlistedHighObj[0x1B0]{};
        alignas(16) uint8_t nullOwnerObj[0x1B0]{};
        makePartyObj(ownObj, localPlayer);
        makePartyObj(neutralObj, neutralPlayer);
        makePartyObj(enemyObj, enemyPlayer);
        makePartyObj(allyObj, allyPlayer);
        makePartyObj(unlistedLowObj, unlistedLowPlayer);
        makePartyObj(unlistedHighObj, unlistedHighPlayer);
        makePartyObj(nullOwnerObj, nullptr);

        const DiplomacyLowerBoundFn lbFn = &FakeDiploLookup::LowerBound;
        EXPECT(IsPartyObjectHostileToPlayerWithLookup(enemyObj, localPlayer, lbFn));
        EXPECT(!IsPartyObjectHostileToPlayerWithLookup(neutralObj, localPlayer, lbFn));
        EXPECT(!IsPartyObjectHostileToPlayerWithLookup(allyObj, localPlayer, lbFn));
        EXPECT(!IsPartyObjectHostileToPlayerWithLookup(ownObj, localPlayer, lbFn));
        EXPECT(!IsPartyObjectHostileToPlayerWithLookup(nullOwnerObj, localPlayer, lbFn));
        EXPECT(!IsPartyObjectHostileToPlayerWithLookup(unlistedLowObj, localPlayer, lbFn));
        EXPECT(!IsPartyObjectHostileToPlayerWithLookup(unlistedHighObj, localPlayer, lbFn));
        EXPECT(!IsPartyObjectHostileToPlayerWithLookup(enemyObj, localPlayer, nullptr)); // fail-closed
        // Map size must remain untouched (read-only lookup never inserts).
        FakeDiploMap mapAfter{};
        std::memcpy(&mapAfter, localPlayer + kAchPlayerDiplomacyMapOffset, sizeof(mapAfter));
        EXPECT(mapAfter.size == 3u);

        // 6c. ApplyWeaponDamage context (ammoDataset+0x08, damageSource+0x10/+0x14) & DamageInfo.words[5].
        alignas(16) uint8_t ammoDataset[0x90]{};
        const uint32_t dragunovId = kAchAmmoDragunov;
        std::memcpy(ammoDataset + kAchAmmoDatasetIdOffset, &dragunovId, sizeof(dragunovId));
        alignas(16) uint8_t dmgSrc[0x30]{};
        const void* shooterPtr = ownObj;
        const void* playerPtr = localPlayer;
        std::memcpy(dmgSrc + kAchDamageSourceOwnerObjOffset, &shooterPtr, sizeof(shooterPtr));
        std::memcpy(dmgSrc + kAchDamageSourcePlayerOffset, &playerPtr, sizeof(playerPtr));

        const ThreadDamageContext wepCtx = BuildWeaponDamageContext(ammoDataset, dmgSrc);
        EXPECT(wepCtx.ammoId == kAchAmmoDragunov);
        EXPECT(wepCtx.ownerPtr == shooterPtr);
        EXPECT(wepCtx.ownerPlayerPtr == playerPtr);
        EXPECT(wepCtx.sourcePtr == dmgSrc);

        RetailDamageInfoPod dmgPod{};
        dmgPod.words[5] = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(dmgSrc));
        dmgPod.words[6] = 0xDEADBEEFu; // words[6] must NEVER be read as source pointer
        EXPECT(ExtractDamageInfoSourcePtr(dmgPod) == dmgSrc);
        dmgPod.words[5] = 0u;
        EXPECT(ExtractDamageInfoSourcePtr(dmgPod) == nullptr);

        // 6d. SafeResolveScriptCharOwner (+0x0C first with inner per-offset SEH resisting 0xFFFFFFFF at +0x10).
        alignas(16) uint8_t fakeChar[0x40]{};
        const uint32_t charClass = kAchObjClassChar;
        std::memcpy(fakeChar + 0x08u, &charClass, sizeof(charClass));
        const void* subobjPtr = fakeChar + 0x14u;
        alignas(16) uint8_t scriptElem[0x30]{};
        const uint32_t sentinelNegOne = 0xFFFFFFFFu;
        std::memcpy(scriptElem + 0x0Cu, &subobjPtr, sizeof(subobjPtr));
        std::memcpy(scriptElem + 0x10u, &sentinelNegOne, sizeof(sentinelNegOne));
        EXPECT(SafeResolveScriptCharOwner(scriptElem) == fakeChar);

        // Deterministically inaccessible PAGE_NOACCESS address at +0x0C must be caught by inner per-offset SEH
        // so +0x14 still resolves cleanly.
        auto* const noAccessPage = static_cast<uint8_t*>(
            VirtualAlloc(nullptr, 4096u, MEM_COMMIT | MEM_RESERVE, PAGE_NOACCESS)
        );
        EXPECT(noAccessPage != nullptr);
        if (noAccessPage) {
            const uintptr_t badUnmapped = reinterpret_cast<uintptr_t>(noAccessPage + 0x100u);
            std::memcpy(scriptElem + 0x0Cu, &badUnmapped, sizeof(badUnmapped));
            std::memcpy(scriptElem + 0x14u, &subobjPtr, sizeof(subobjPtr));
            EXPECT(SafeResolveScriptCharOwner(scriptElem) == fakeChar);
            VirtualFree(noAccessPage, 0, MEM_RELEASE);
        }
        EXPECT(SafeResolveScriptCharOwner(nullptr) == nullptr);

        // 6e. AreaSplashDmg caller-context ammoId & mine/C4 resolution (never reads DamageSource+0x14 Player* as ammoId).
        AreaSplashCallerSites splashSites{};
        splashSites.basicObjDestroyRet = 0x0057B54Bu;
        splashSites.rocketRet1         = 0x005C8D4Fu;
        splashSites.rocketRet2         = 0x005C9643u;
        splashSites.rocketDirectHitRet = 0x005C958Cu;
        splashSites.weaponRets[0]      = 0x005E1DC6u;

        alignas(16) uint8_t grenadeDataset[0x90]{};
        const uint32_t grenadeId = kAchAmmoGrenade;
        std::memcpy(grenadeDataset + kAchAmmoDatasetIdOffset, &grenadeId, sizeof(grenadeId));

        alignas(16) uint8_t fakeRocket[0x180]{};
        const void* dsPtr = grenadeDataset;
        std::memcpy(fakeRocket + kAchRocketAmmoDatasetOffset, &dsPtr, sizeof(dsPtr));
        std::memcpy(fakeRocket + kAchObjDamageSourceOffset + kAchDamageSourceOwnerObjOffset, &shooterPtr, sizeof(shooterPtr));
        std::memcpy(fakeRocket + kAchObjDamageSourceOffset + kAchDamageSourcePlayerOffset, &playerPtr, sizeof(playerPtr));
        const ThreadDamageContext rocketCtx = BuildAreaSplashDamageContext(
            splashSites.rocketRet2, splashSites, fakeRocket + kAchObjDamageSourceOffset, nullptr, 42u
        );
        EXPECT(rocketCtx.ammoId == kAchAmmoGrenade);
        EXPECT(rocketCtx.ownerPtr == shooterPtr);
        EXPECT(rocketCtx.ownerPlayerPtr == playerPtr);
        EXPECT(rocketCtx.splashWaveId == 42u);
        EXPECT(!rocketCtx.inMineOrC4);

        alignas(16) uint8_t molotovDataset[0x90]{};
        const uint32_t molotovId = kAchAmmoMolotov;
        std::memcpy(molotovDataset + kAchAmmoDatasetIdOffset, &molotovId, sizeof(molotovId));
        alignas(16) uint8_t fakeAmmoSlot[0x40]{};
        const void* molDsPtr = molotovDataset;
        std::memcpy(fakeAmmoSlot + kAchAmmoSlotDatasetOffset, &molDsPtr, sizeof(molDsPtr));
        alignas(16) uint8_t fakeWeapon[0x120]{};
        const void* slotPtr = fakeAmmoSlot;
        std::memcpy(fakeWeapon + kAchWeaponAmmoSlotOffset, &slotPtr, sizeof(slotPtr));
        std::memcpy(fakeWeapon + kAchWeaponDamageSourceOffset + kAchDamageSourceOwnerObjOffset, &shooterPtr, sizeof(shooterPtr));
        std::memcpy(fakeWeapon + kAchWeaponDamageSourceOffset + kAchDamageSourcePlayerOffset, &playerPtr, sizeof(playerPtr));
        const ThreadDamageContext weaponSplashCtx = BuildAreaSplashDamageContext(
            splashSites.weaponRets[0], splashSites, fakeWeapon + kAchWeaponDamageSourceOffset, nullptr, 43u
        );
        EXPECT(weaponSplashCtx.ammoId == kAchAmmoMolotov);
        EXPECT(weaponSplashCtx.ownerPtr == shooterPtr);
        EXPECT(weaponSplashCtx.ownerPlayerPtr == playerPtr);

        // BasicObj destroy splash: TimeBomb sets inMineOrC4=true, exploding Unit sets inMineOrC4=false.
        alignas(16) uint8_t fakeC4[0x100]{};
        const uint32_t c4Class = kAchObjClassTimeBomb;
        std::memcpy(fakeC4 + 0x08u, &c4Class, sizeof(c4Class));
        std::memcpy(fakeC4 + kAchMinePlanterPlayerOffset, &playerPtr, sizeof(playerPtr));
        const ThreadDamageContext c4SplashCtx = BuildAreaSplashDamageContext(
            splashSites.basicObjDestroyRet, splashSites, fakeC4 + kAchObjDamageSourceOffset, fakeC4, 44u
        );
        EXPECT(c4SplashCtx.inMineOrC4);
        EXPECT(c4SplashCtx.ownerPlayerPtr == playerPtr);

        alignas(16) uint8_t fakeVehicle[0x100]{};
        const uint32_t unitClass = kAchObjClassUnit;
        std::memcpy(fakeVehicle + 0x08u, &unitClass, sizeof(unitClass));
        const ThreadDamageContext vehSplashCtx = BuildAreaSplashDamageContext(
            splashSites.basicObjDestroyRet, splashSites, fakeVehicle + kAchObjDamageSourceOffset, fakeVehicle, 45u
        );
        EXPECT(!vehSplashCtx.inMineOrC4);
        EXPECT(vehSplashCtx.ammoId == 0u);

        // 6f. CY2KKIMine planter ownership at [mine+0x7C/+0x80] (independent of +0x198).
        alignas(16) uint8_t playerMine[0x1B0]{};
        std::memcpy(playerMine + kAchMinePlanterPlayerOffset, &playerPtr, sizeof(playerPtr));
        EXPECT(IsExplosivePlantedByPlayer(playerMine, localPlayer));
        std::memset(playerMine, 0, sizeof(playerMine));
        std::memcpy(playerMine + kAchMinePlanterObjOffset, &shooterPtr, sizeof(shooterPtr));
        EXPECT(IsExplosivePlantedByPlayer(playerMine, localPlayer));
        alignas(16) uint8_t enemyMine[0x1B0]{};
        const void* enemyObjPtr = enemyObj;
        const void* enemyPlayerPtr = enemyPlayer;
        std::memcpy(enemyMine + kAchMinePlanterObjOffset, &enemyObjPtr, sizeof(enemyObjPtr));
        std::memcpy(enemyMine + kAchMinePlanterPlayerOffset, &enemyPlayerPtr, sizeof(enemyPlayerPtr));
        std::memcpy(enemyMine + 0x198u, &playerPtr, sizeof(playerPtr)); // garbage at +0x198 must be ignored!
        EXPECT(!IsExplosivePlantedByPlayer(enemyMine, localPlayer));

        // 6g. Signed int32_t Fly timer normalization (<= 0 -> 0).
        EXPECT(NormalizeSignedFlyTimerMs(25000) == 25000u);
        EXPECT(NormalizeSignedFlyTimerMs(1) == 1u);
        EXPECT(NormalizeSignedFlyTimerMs(0) == 0u);
        EXPECT(NormalizeSignedFlyTimerMs(-1) == 0u);
        EXPECT(NormalizeSignedFlyTimerMs(-5000) == 0u);
        EXPECT(NormalizeSignedFlyTimerMs(std::numeric_limits<int32_t>::min()) == 0u);

        // 6h. Nested TLS ScopedThreadDamageContext: zero bleed across chain explosions & clean restore.
        EXPECT(GetCurrentThreadDamageContext().depth == 0);
        {
            ThreadDamageContext flameOuter{};
            flameOuter.inFlameCone = true;
            flameOuter.ammoId = kAchAmmoFlamer;
            flameOuter.ownerPtr = const_cast<void*>(shooterPtr);
            ScopedThreadDamageContext outerScope(flameOuter);
            EXPECT(GetCurrentThreadDamageContext().depth == 1);
            EXPECT(GetCurrentThreadDamageContext().inFlameCone);
            EXPECT(GetCurrentThreadDamageContext().ammoId == kAchAmmoFlamer);

            {
                ThreadDamageContext chainInner{};
                chainInner.splashWaveId = 77u;
                ScopedThreadDamageContext innerScope(chainInner);
                const ThreadDamageContext cur = GetCurrentThreadDamageContext();
                EXPECT(cur.depth == 2);
                EXPECT(!cur.inFlameCone); // must NOT bleed from outer flame
                EXPECT(!cur.inMineOrC4);
                EXPECT(cur.ammoId == 0u);
                EXPECT(cur.splashWaveId == 77u);
                EXPECT(cur.ownerPtr == nullptr);
            }

            const ThreadDamageContext restored = GetCurrentThreadDamageContext();
            EXPECT(restored.depth == 1);
            EXPECT(restored.inFlameCone);
            EXPECT(restored.ammoId == kAchAmmoFlamer);
            EXPECT(restored.splashWaveId == 0u);
        }
        EXPECT(GetCurrentThreadDamageContext().depth == 0);

        // 6i. Tracker hardening: Fernglas erase-only grace, signed Fly timer kill, mine anti-farm sidecar persistence,
        //     official campaign leaf allowlist, fail-closed anti-cheat hook flag, and MissionExtro null-context guard.
        const std::wstring c1Store = (tempDir / L"tracker_c1_hardening.json").wstring();
        LocalJsonAchievementBackend c1Be(c1Store);
        AchievementTrackerCore c1Tr(&c1Be);

        // Custom / skirmish map must block BOTH general and mission achievements!
        c1Tr.OnMissionStartedFresh("Missions\\Custom\\Skirmish_Arena.mis");
        {
            AchievementKillEvent customKill{};
            customKill.attackerIsPlayer = true;
            customKill.victimIsHostile = true;
            customKill.victimClassType = kAchObjClassChar;
            customKill.ammoId = kAchAmmoKnife;
            c1Tr.OnKillEvent(customKill, true);
            EXPECT(!c1Be.IsUnlocked(AchievementId::MechSilentBlade));

            c1Tr.OnPlayerUnitDamagedByEnemy(10u, 1000u);
            c1Tr.OnPlayerUnitThrewSmoke(10u, 2000u, true);
            EXPECT(!c1Be.IsUnlocked(AchievementId::MechSmokeScreen));
        }

        // Tutorial allows tutorial gags & general knife kill, blocks #4 SapperTrap and #5 DefusalExpert.
        c1Tr.OnMissionStartedFresh("Missions\\Tutorial\\Tutorial.mis");
        {
            AchievementKillEvent tutMineKill{};
            tutMineKill.attackerIsPlayer = true;
            tutMineKill.victimIsHostile = true;
            tutMineKill.victimClassType = kAchObjClassUnit;
            tutMineKill.victimOlbId = 14u;
            tutMineKill.viaPlayerMineOrC4 = true;
            c1Tr.OnKillEvent(tutMineKill, true);
            EXPECT(!c1Be.IsUnlocked(AchievementId::MechSapperTrap));
        }

        // Switch to official campaign map (Mission 1).
        c1Tr.OnMissionStartedFresh("Missions\\Campaign\\Mission_1\\Mission_1.mis");

        // Fernglas OnEnd without matching OnStart must NOT arm the 8s spotter grace window!
        c1Tr.OnPlayerCharFernglasEnd(77u, 10000u);
        {
            AchievementKillEvent noStartSnipe{};
            noStartSnipe.nowMs = 12000u;
            noStartSnipe.attackerIsPlayer = true;
            noStartSnipe.victimIsHostile = true;
            noStartSnipe.victimClassType = kAchObjClassChar;
            noStartSnipe.ammoId = kAchAmmoDragunov;
            noStartSnipe.distance = 60.0f;
            c1Tr.OnKillEvent(noStartSnipe, true);
            EXPECT(!c1Be.IsUnlocked(AchievementId::MechSpotterSniper));
        }
        // Paired Start -> End DOES arm grace, and duplicate End after erase does NOT extend it!
        c1Tr.OnPlayerCharFernglasStart(77u, 20000u);
        c1Tr.OnPlayerCharFernglasEnd(77u, 21000u);
        c1Tr.OnPlayerCharFernglasEnd(77u, 35000u); // already erased -> must NOT update lastFernglasEndMs_
        {
            AchievementKillEvent expiredSnipe{};
            expiredSnipe.nowMs = 36000u; // 15s after 21000ms (> 8s grace), only 1s after bogus 35000ms!
            expiredSnipe.attackerIsPlayer = true;
            expiredSnipe.victimIsHostile = true;
            expiredSnipe.victimClassType = kAchObjClassChar;
            expiredSnipe.ammoId = kAchAmmoDragunov;
            expiredSnipe.distance = 60.0f;
            c1Tr.OnKillEvent(expiredSnipe, true);
            EXPECT(!c1Be.IsUnlocked(AchievementId::MechSpotterSniper));

            AchievementKillEvent validGraceSnipe = expiredSnipe;
            validGraceSnipe.nowMs = 25000u; // within 8s of real End (21000ms)
            c1Tr.OnKillEvent(validGraceSnipe, true);
            EXPECT(c1Be.IsUnlocked(AchievementId::MechSpotterSniper));
        }

        // Negative Fly timer normalized to 0 breaks Fly streak and never unlocks #7.
        c1Tr.OnPlayerCharUsedFly(88u, 0u);
        for (int32_t rawT : {25000, 15000, -100, -50}) {
            AchievementKillEvent fk{};
            fk.attackerIsPlayer = true;
            fk.attackerObjectId = 88u;
            fk.attackerFlyTimerMs = NormalizeSignedFlyTimerMs(rawT);
            fk.victimIsHostile = true;
            fk.victimClassType = kAchObjClassChar;
            c1Tr.OnKillEvent(fk, true);
        }
        EXPECT(!c1Be.IsUnlocked(AchievementId::MechFlyHigh));

        // Mine placement sidecar persistence prevents self-mine farming across save/load!
        c1Tr.OnPlayerMinePlaced(1234u);
        const AchievementRunSidecar mineSnap = c1Tr.BuildSidecarSnapshot(50000u, 133000000000000000ull);
        EXPECT(mineSnap.playerPlacedMineIds.size() == 1u && mineSnap.playerPlacedMineIds[0] == 1234u);
        const std::string mineJson = SerializeAchievementSidecarJson(mineSnap);
        AchievementRunSidecar parsedMineSnap{};
        EXPECT(ParseAchievementSidecarJson(mineJson, parsedMineSnap));
        EXPECT(parsedMineSnap.playerPlacedMineIds.size() == 1u && parsedMineSnap.playerPlacedMineIds[0] == 1234u);

        c1Tr.OnMissionLoadedFromSave("mission_1", &parsedMineSnap, false);
        c1Tr.OnPlayerCharDisarmedMine(1234u, true); // own mine after save/load -> MUST NOT count!
        EXPECT(c1Be.GetRecord(AchievementId::MechDefusalExpert).progress == 0u);
        c1Tr.OnPlayerCharDisarmedMine(5678u, true); // enemy mine -> counts!
        EXPECT(c1Be.GetRecord(AchievementId::MechDefusalExpert).progress == 1u);

        // Failed full-inventory PickUpObject on an enemy/world mine:
        // retail PickUpObject overwrites [mine+0x7C/+0x80] with the player sapper before failing capacity check.
        // Preserved non-player attribution must survive save/load, block false #4 unlocks on detonation,
        // and still allow #5 credit on retry disarm.
        alignas(16) uint8_t failedPickupMine[0x1B0]{};
        const uint32_t mineClassId = kAchObjClassMine;
        const uint32_t failedMineId = 9001u;
        std::memcpy(failedPickupMine + 0x08u, &mineClassId, sizeof(mineClassId));
        std::memcpy(failedPickupMine + 0x10u, &failedMineId, sizeof(failedMineId));
        std::memcpy(failedPickupMine + kAchMinePlanterObjOffset, &enemyObjPtr, sizeof(enemyObjPtr));
        std::memcpy(failedPickupMine + kAchMinePlanterPlayerOffset, &enemyPlayerPtr, sizeof(enemyPlayerPtr));
        EXPECT(!IsMineOwnedByPlayerForDisarm(failedPickupMine, failedMineId, localPlayer, &c1Tr));

        // Simulate retail SetDamageSource pollution during a failed full-inventory pickup.
        std::memcpy(failedPickupMine + kAchMinePlanterObjOffset, &shooterPtr, sizeof(shooterPtr));
        std::memcpy(failedPickupMine + kAchMinePlanterPlayerOffset, &playerPtr, sizeof(playerPtr));
        EXPECT(IsExplosivePlantedByPlayer(failedPickupMine, localPlayer)); // raw retail fields are now polluted!
        c1Tr.OnNonPlayerMineTouchedByFailedPickup(failedMineId);
        // Own player-placed mine must never be reclassified as non-player.
        c1Tr.OnNonPlayerMineTouchedByFailedPickup(1234u);
        EXPECT(c1Tr.IsNonPlayerMine(failedMineId));
        EXPECT(!c1Tr.IsNonPlayerMine(1234u));

        // Verify non_player_mine_ids persists across sidecar save/load.
        const AchievementRunSidecar fpSnap = c1Tr.BuildSidecarSnapshot(51000u, 133000000000000100ull);
        EXPECT(fpSnap.nonPlayerMineIds.size() == 1u && fpSnap.nonPlayerMineIds[0] == failedMineId);
        const std::string fpJson = SerializeAchievementSidecarJson(fpSnap);
        AchievementRunSidecar parsedFpSnap{};
        EXPECT(ParseAchievementSidecarJson(fpJson, parsedFpSnap));
        EXPECT(parsedFpSnap.nonPlayerMineIds.size() == 1u && parsedFpSnap.nonPlayerMineIds[0] == failedMineId);

        c1Tr.OnMissionLoadedFromSave("mission_1", &parsedFpSnap, false);
        EXPECT(c1Tr.IsNonPlayerMine(failedMineId));
        EXPECT(c1Tr.IsPlayerPlacedMine(1234u));

        // Detonation of the polluted non-player mine after save/load must NOT credit #4 (neither CheckTrigger/Explode nor AreaSplashDmg).
        {
            const ThreadDamageContext detCtx =
                BuildExplosiveDetonationContext(failedPickupMine, c1Tr.IsNonPlayerMine(failedMineId));
            EXPECT(detCtx.inMineOrC4);
            EXPECT(detCtx.ownerPtr == nullptr);
            EXPECT(detCtx.ownerPlayerPtr == nullptr);
            EXPECT(detCtx.suppressDamageSourceFallback);

            RetailDamageInfoPod pollutedDmgPod{};
            pollutedDmgPod.words[5] = static_cast<uint32_t>(
                reinterpret_cast<uintptr_t>(failedPickupMine + kAchObjDamageSourceOffset)
            );
            const void* effAttackerObj = reinterpret_cast<const void*>(1u);
            const void* effAttackerPlayer = reinterpret_cast<const void*>(1u);
            ResolveEffectiveDamageAttacker(detCtx, pollutedDmgPod, effAttackerObj, effAttackerPlayer);
            EXPECT(effAttackerObj == nullptr);
            EXPECT(effAttackerPlayer == nullptr);

            const ThreadDamageContext splashDetCtx = BuildAreaSplashDamageContext(
                splashSites.basicObjDestroyRet,
                splashSites,
                failedPickupMine + kAchObjDamageSourceOffset,
                failedPickupMine,
                99u,
                c1Tr.IsNonPlayerMine(failedMineId)
            );
            EXPECT(splashDetCtx.inMineOrC4);
            EXPECT(splashDetCtx.ownerPtr == nullptr);
            EXPECT(splashDetCtx.ownerPlayerPtr == nullptr);
            EXPECT(splashDetCtx.suppressDamageSourceFallback);

            const bool effAttackerIsPlayer =
                (effAttackerPlayer == localPlayer) ||
                (effAttackerObj == shooterPtr);
            EXPECT(!effAttackerIsPlayer);

            AchievementKillEvent pollutedMineKill{};
            pollutedMineKill.attackerIsPlayer = effAttackerIsPlayer;
            pollutedMineKill.victimIsHostile = true;
            pollutedMineKill.victimClassType = kAchObjClassUnit;
            pollutedMineKill.victimOlbId = 14u;
            pollutedMineKill.viaPlayerMineOrC4 = detCtx.inMineOrC4 && effAttackerIsPlayer;
            c1Tr.OnKillEvent(pollutedMineKill, true);
            EXPECT(!c1Be.IsUnlocked(AchievementId::MechSapperTrap));
        }

        // Retry disarm of the same polluted enemy mine after save/load MUST still count toward #5.
        EXPECT(!IsMineOwnedByPlayerForDisarm(failedPickupMine, failedMineId, localPlayer, &c1Tr));
        c1Tr.OnPlayerCharDisarmedMine(failedMineId, true);
        EXPECT(c1Be.GetRecord(AchievementId::MechDefusalExpert).progress == 2u);
        EXPECT(!c1Tr.IsNonPlayerMine(failedMineId));

        // Control: real player-placed mine stays owned by player and still unlocks #4 normally.
        EXPECT(IsMineOwnedByPlayerForDisarm(playerMine, 1234u, localPlayer, &c1Tr));
        {
            const ThreadDamageContext ownMineDetCtx =
                BuildExplosiveDetonationContext(playerMine, c1Tr.IsNonPlayerMine(1234u));
            EXPECT(ownMineDetCtx.inMineOrC4);
            EXPECT(!ownMineDetCtx.suppressDamageSourceFallback);
            EXPECT(ownMineDetCtx.ownerPtr == shooterPtr);

            RetailDamageInfoPod emptyDmgPod{};
            const void* effObj = nullptr;
            const void* effPlayer = nullptr;
            ResolveEffectiveDamageAttacker(ownMineDetCtx, emptyDmgPod, effObj, effPlayer);
            EXPECT(effObj == shooterPtr);
            EXPECT(effPlayer == nullptr);
        }

        // Backwards compatibility: v1 sidecar JSON without non_player_mine_ids still parses cleanly.
        {
            const std::string legacySidecar =
                "{\"schema_version\":1,\"mission_leaf\":\"mission_1\",\"save_size\":10,\"save_mtime\":20,"
                "\"tainted\":false,\"m4_decided_side\":0,\"m8a_alarm_raised\":false,"
                "\"player_placed_mine_ids\":[1234],\"defused_mine_ids\":[],\"hijack_candidate_unit_ids\":[]}";
            AchievementRunSidecar legacyParsed{};
            EXPECT(ParseAchievementSidecarJson(legacySidecar, legacyParsed));
            EXPECT(legacyParsed.nonPlayerMineIds.empty());
            EXPECT(legacyParsed.playerPlacedMineIds.size() == 1u && legacyParsed.playerPlacedMineIds[0] == 1234u);
        }

        // Missing console cheat hooks fail closed (blocks all unlocks).
        c1Tr.SetAntiCheatHooksInstalled(false);
        EXPECT(!c1Tr.AreAntiCheatHooksInstalled());
        c1Tr.OnDialogStarted("Walking_Dialog", true);
        EXPECT(!c1Be.IsUnlocked(AchievementId::JokeM1EnjoyTheWalk));
        c1Tr.SetAntiCheatHooksInstalled(true);
        c1Tr.OnDialogStarted("Walking_Dialog", true);
        EXPECT(c1Be.IsUnlocked(AchievementId::JokeM1EnjoyTheWalk));

        // MissionExtro null-context guard & decoder check.
        int dummyMissionObj = 1;
        EXPECT(!ShouldRecordMissionExtro(nullptr, S_OK, 1u));
        EXPECT(!ShouldRecordMissionExtro(&dummyMissionObj, E_FAIL, 1u));
        EXPECT(!ShouldRecordMissionExtro(&dummyMissionObj, S_OK, 0u));
        EXPECT(ShouldRecordMissionExtro(&dummyMissionObj, S_OK, 1u));

        const uint8_t validExtroBytes[9] = {0xA1u, 0x94u, 0x5Au, 0x87u, 0x00u, 0x85u, 0xC0u, 0x74u, 0x0Fu};
        const auto decodedExtroSlot = bw::sig::DecodeAchMissionExtroContextSlotVa(validExtroBytes, sizeof(validExtroBytes));
        EXPECT(decodedExtroSlot.has_value() && *decodedExtroSlot == 0x00875A94u);
        EXPECT(!bw::sig::DecodeAchMissionExtroContextSlotVa(validExtroBytes, 4u).has_value());

        // 6j. PickUpObject deferred-delete / world-link detach classification (both success and failure + retry).
        struct FakeVtables {
            static uint8_t __fastcall IsDestroyedFalse(void*) { return 0u; }
            static uint8_t __fastcall IsDestroyedTrue(void*) { return 1u; }
        };
        void* vtableAlive[0x1A4u / sizeof(void*) + 1u]{};
        void* vtableDead[0x1A4u / sizeof(void*) + 1u]{};
        vtableAlive[0x1A0u / sizeof(void*)] = reinterpret_cast<void*>(&FakeVtables::IsDestroyedFalse);
        vtableDead[0x1A0u / sizeof(void*)] = reinterpret_cast<void*>(&FakeVtables::IsDestroyedTrue);

        {
            struct FakeDeleteNode {
                FakeDeleteNode* next = nullptr;
                FakeDeleteNode* prev = nullptr;
                void* vtbl = nullptr;
                void* obj = nullptr;
                uint32_t flag = 1u;
            };
            static_assert(offsetof(FakeDeleteNode, obj) == 0x0Cu, "Delete queue node obj offset must be +0x0C");

            alignas(16) uint8_t fakeObjLib[0x100]{};
            FakeDeleteNode delHead{};
            delHead.next = &delHead;
            delHead.prev = &delHead;
            const void* delHeadPtr = &delHead;
            std::memcpy(fakeObjLib + kAchObjLibDeleteQueueHeadOffset, &delHeadPtr, sizeof(delHeadPtr));

            alignas(16) uint8_t groundMine[0x1C0]{};
            void* vtAlivePtr = vtableAlive;
            const uint32_t mCls = kAchObjClassMine;
            const uint32_t mId = 9101u;
            const uint8_t activeOne = 1u;
            int dummyWorldWrapper = 42;
            const void* worldWrapperPtr = &dummyWorldWrapper;
            std::memcpy(groundMine + 0x00u, &vtAlivePtr, sizeof(vtAlivePtr));
            std::memcpy(groundMine + 0x08u, &mCls, sizeof(mCls));
            std::memcpy(groundMine + 0x10u, &mId, sizeof(mId));
            std::memcpy(groundMine + kLootObjActiveFlagOffset, &activeOne, sizeof(activeOne));
            std::memcpy(groundMine + kAchMinePlanterObjOffset, &enemyObjPtr, sizeof(enemyObjPtr));
            std::memcpy(groundMine + kAchMinePlanterPlayerOffset, &enemyPlayerPtr, sizeof(enemyPlayerPtr));
            std::memcpy(groundMine + kAchObjWorldLinkOffset, &worldWrapperPtr, sizeof(worldWrapperPtr));

            void* itemsVec[1] = {groundMine};
            const uintptr_t itemsBegin = reinterpret_cast<uintptr_t>(itemsVec);
            const uintptr_t itemsEnd = reinterpret_cast<uintptr_t>(itemsVec + 1);
            std::memcpy(fakeObjLib + kAchObjLibItemsVecBeginOffset, &itemsBegin, sizeof(itemsBegin));
            std::memcpy(fakeObjLib + kAchObjLibItemsVecEndOffset, &itemsEnd, sizeof(itemsEnd));

            // Attempt 1 (failed full-inventory pickup): retail pollutes +0x7C/+0x80, keeps +0x178 non-null,
            // does NOT queue into +0x60, and leaves mine active in +0x6C/+0x70.
            EXPECT(!IsMineOwnedByPlayerForDisarm(groundMine, mId, localPlayer, &c1Tr));
            std::memcpy(groundMine + kAchMinePlanterObjOffset, &shooterPtr, sizeof(shooterPtr));
            std::memcpy(groundMine + kAchMinePlanterPlayerOffset, &playerPtr, sizeof(playerPtr));
            bool queuedBefore = false;
            EXPECT(SafeIsObjectQueuedForDeleteInObjLib(fakeObjLib, groundMine, queuedBefore) && !queuedBefore);
            const MinePickupOutcome failOutcome = EvaluateMinePickupOutcome(
                fakeObjLib, groundMine, mId,
                /*hadWorldLinkBefore=*/true,
                /*wasQueuedForDeleteBefore=*/false,
                /*wasCharAliveBefore=*/true,
                /*isCharDestroyedAfter=*/false
            );
            EXPECT(failOutcome == MinePickupOutcome::FailedStillOnGround);
            c1Tr.OnNonPlayerMineTouchedByFailedPickup(mId);
            EXPECT(c1Tr.IsNonPlayerMine(mId));
            const uint32_t progressBeforeRetry = c1Be.GetRecord(AchievementId::MechDefusalExpert).progress;

            // Attempt 2 (retry succeeds): retail PickUpObject zeros [mine+0x178] via 0x575E70 and queues mine
            // into [objLib+0x60] via 0x5AAEE0 while leaving mine in +0x6C/+0x70 with +0xB4==1 and IsDestroyed()==false!
            EXPECT(!IsMineOwnedByPlayerForDisarm(groundMine, mId, localPlayer, &c1Tr));
            const void* nullPtr = nullptr;
            std::memcpy(groundMine + kAchObjWorldLinkOffset, &nullPtr, sizeof(nullPtr));
            FakeDeleteNode delNode{};
            delNode.next = &delHead;
            delNode.prev = &delHead;
            delNode.obj = groundMine;
            delHead.next = &delNode;
            delHead.prev = &delNode;

            bool queuedAfter = false;
            EXPECT(SafeIsObjectQueuedForDeleteInObjLib(fakeObjLib, groundMine, queuedAfter) && queuedAfter);
            const MinePickupOutcome okOutcome = EvaluateMinePickupOutcome(
                fakeObjLib, groundMine, mId,
                /*hadWorldLinkBefore=*/true,
                /*wasQueuedForDeleteBefore=*/false,
                /*wasCharAliveBefore=*/true,
                /*isCharDestroyedAfter=*/false
            );
            EXPECT(okOutcome == MinePickupOutcome::PickedUp);
            c1Tr.OnPlayerCharDisarmedMine(mId, true);
            EXPECT(c1Be.GetRecord(AchievementId::MechDefusalExpert).progress == progressBeforeRetry + 1u);
            EXPECT(!c1Tr.IsNonPlayerMine(mId));

            // Branch 3: successful pickup via deferred-delete queue alone when preWorldLink was null (0x6F69AF path).
            const MinePickupOutcome queueOnlyOutcome = EvaluateMinePickupOutcome(
                fakeObjLib, groundMine, mId,
                /*hadWorldLinkBefore=*/false,
                /*wasQueuedForDeleteBefore=*/false,
                /*wasCharAliveBefore=*/true,
                /*isCharDestroyedAfter=*/false
            );
            EXPECT(queueOnlyOutcome == MinePickupOutcome::PickedUp);

            // Branch 4: exploded mine (+0x1B8 == 1) or dead sapper never counts as PickedUp.
            const uint8_t explodedOne = 1u;
            std::memcpy(groundMine + kAchMineExplodedFlagOffset, &explodedOne, sizeof(explodedOne));
            EXPECT(EvaluateMinePickupOutcome(fakeObjLib, groundMine, mId, true, false, true, false) ==
                   MinePickupOutcome::AbortedOrExploded);
            const uint8_t explodedZero = 0u;
            std::memcpy(groundMine + kAchMineExplodedFlagOffset, &explodedZero, sizeof(explodedZero));
            EXPECT(EvaluateMinePickupOutcome(fakeObjLib, groundMine, mId, true, false, true, true) ==
                   MinePickupOutcome::AbortedOrExploded);
        }

        // 6k. Synthetic ObjectLibrary Units vector (+0x88/+0x8C) lookup with crew list +0x430 & passenger list +0x43C (#11).
        {
            struct FakeCrewNode {
                FakeCrewNode* next = nullptr;
                FakeCrewNode* prev = nullptr;
                uint32_t seatPad0 = 0u;
                uint32_t seatPad1 = 0u;
                const void* member = nullptr;
            };
            static_assert(offsetof(FakeCrewNode, member) == 0x10u, "Crew node member offset must be +0x10");

            alignas(16) uint8_t fakeObjLib[0x100]{};
            // Leave +0x6C/+0x70 items vector empty to prove Units are resolved from +0x88/+0x8C!
            alignas(16) uint8_t enemyCrewChar[0x40]{};
            alignas(16) uint8_t heliPassChar[0x40]{};
            alignas(16) uint8_t allyCrewChar[0x40]{};
            alignas(16) uint8_t deadVehCrewChar[0x40]{};

            auto initUnit = [&](uint8_t* buf, void* vt, uint32_t cls, uint32_t id, const void* ownerPlayer,
                                FakeCrewNode* crewHead, FakeCrewNode* passHead) {
                std::memcpy(buf + 0x00u, &vt, sizeof(vt));
                std::memcpy(buf + 0x08u, &cls, sizeof(cls));
                std::memcpy(buf + 0x10u, &id, sizeof(id));
                std::memcpy(buf + 0x198u, &ownerPlayer, sizeof(ownerPlayer));
                std::memcpy(buf + kAchUnitCrewListOffset, &crewHead, sizeof(crewHead));
                std::memcpy(buf + kAchUnitPassListOffset, &passHead, sizeof(passHead));
            };

            FakeCrewNode emptyHead{};
            emptyHead.next = &emptyHead;
            emptyHead.prev = &emptyHead;

            FakeCrewNode enemyCrewHead{}, enemyCrewNode{};
            enemyCrewHead.next = &enemyCrewNode;
            enemyCrewHead.prev = &enemyCrewNode;
            enemyCrewNode.next = &enemyCrewHead;
            enemyCrewNode.prev = &enemyCrewHead;
            enemyCrewNode.member = enemyCrewChar;

            FakeCrewNode heliPassHead{}, heliPassNode{};
            heliPassHead.next = &heliPassNode;
            heliPassHead.prev = &heliPassNode;
            heliPassNode.next = &heliPassHead;
            heliPassNode.prev = &heliPassHead;
            heliPassNode.member = heliPassChar;

            FakeCrewNode allyCrewHead{}, allyCrewNode{};
            allyCrewHead.next = &allyCrewNode;
            allyCrewHead.prev = &allyCrewNode;
            allyCrewNode.next = &allyCrewHead;
            allyCrewNode.prev = &allyCrewHead;
            allyCrewNode.member = allyCrewChar;

            FakeCrewNode deadCrewHead{}, deadCrewNode{};
            deadCrewHead.next = &deadCrewNode;
            deadCrewHead.prev = &deadCrewNode;
            deadCrewNode.next = &deadCrewHead;
            deadCrewNode.prev = &deadCrewHead;
            deadCrewNode.member = deadVehCrewChar;

            alignas(16) uint8_t enemyUnit[0x460]{};
            alignas(16) uint8_t enemyHeli[0x460]{};
            alignas(16) uint8_t allyUnit[0x460]{};
            alignas(16) uint8_t deadEnemyUnit[0x460]{};
            initUnit(enemyUnit, vtableAlive, kAchObjClassUnit, 4401u, enemyPlayer, &enemyCrewHead, &emptyHead);
            initUnit(enemyHeli, vtableAlive, kAchObjClassAirUnit, 4402u, enemyPlayer, &emptyHead, &heliPassHead);
            initUnit(allyUnit, vtableAlive, kAchObjClassUnit, 4403u, allyPlayer, &allyCrewHead, &emptyHead);
            initUnit(deadEnemyUnit, vtableDead, kAchObjClassUnit, 4404u, enemyPlayer, &deadCrewHead, &emptyHead);

            void* unitsVec[4] = {allyUnit, deadEnemyUnit, enemyUnit, enemyHeli};
            const uintptr_t uBegin = reinterpret_cast<uintptr_t>(unitsVec);
            const uintptr_t uEnd = reinterpret_cast<uintptr_t>(unitsVec + 4);
            std::memcpy(fakeObjLib + kAchObjLibUnitsVecBeginOffset, &uBegin, sizeof(uBegin));
            std::memcpy(fakeObjLib + kAchObjLibUnitsVecEndOffset, &uEnd, sizeof(uEnd));

            const HostileCrewVehicleSnapshot snapCrew =
                FindIntactHostileVehicleHoldingCharInObjLib(fakeObjLib, enemyCrewChar, localPlayer, lbFn);
            EXPECT(snapCrew.unitPtr == enemyUnit && snapCrew.unitObjId == 4401u);

            const HostileCrewVehicleSnapshot snapHeli =
                FindIntactHostileVehicleHoldingCharInObjLib(fakeObjLib, heliPassChar, localPlayer, lbFn);
            EXPECT(snapHeli.unitPtr == enemyHeli && snapHeli.unitObjId == 4402u);

            const HostileCrewVehicleSnapshot snapAlly =
                FindIntactHostileVehicleHoldingCharInObjLib(fakeObjLib, allyCrewChar, localPlayer, lbFn);
            EXPECT(snapAlly.unitPtr == nullptr && snapAlly.unitObjId == 0u);

            const HostileCrewVehicleSnapshot snapDead =
                FindIntactHostileVehicleHoldingCharInObjLib(fakeObjLib, deadVehCrewChar, localPlayer, lbFn);
            EXPECT(snapDead.unitPtr == nullptr && snapDead.unitObjId == 0u);
        }

        // 6l. Synthetic ObjectLibrary Chars list ([objLib + 0x30], [node + 0x08]) lookup & Fly dose streak reset (#7).
        {
            struct FakeCharListNode {
                FakeCharListNode* next = nullptr;
                FakeCharListNode* prev = nullptr;
                const void* charObj = nullptr;
            };
            static_assert(offsetof(FakeCharListNode, charObj) == 0x08u, "Chars list node ptr offset must be +0x08");

            alignas(16) uint8_t fakeObjLib[0x100]{};
            // Leave +0x6C/+0x70 items vector empty to prove Chars are resolved from [objLib + 0x30]!
            alignas(16) uint8_t enemyRpg[0x80]{};
            alignas(16) uint8_t playerRpg[0x80]{};
            alignas(16) uint8_t enemyCharObj[0x340]{};
            alignas(16) uint8_t playerCharObj[0x340]{};

            const uint32_t clsChar = kAchObjClassChar;
            const uint32_t enemyCharId = 7001u;
            const uint32_t playerCharId = 7002u;
            const void* enemyRpgPtr = enemyRpg;
            const void* playerRpgPtr = playerRpg;
            std::memcpy(enemyCharObj + 0x08u, &clsChar, sizeof(clsChar));
            std::memcpy(enemyCharObj + 0x10u, &enemyCharId, sizeof(enemyCharId));
            std::memcpy(enemyCharObj + 0x198u, &enemyPlayerPtr, sizeof(enemyPlayerPtr));
            std::memcpy(enemyCharObj + 0x320u, &enemyRpgPtr, sizeof(enemyRpgPtr));

            std::memcpy(playerCharObj + 0x08u, &clsChar, sizeof(clsChar));
            std::memcpy(playerCharObj + 0x10u, &playerCharId, sizeof(playerCharId));
            std::memcpy(playerCharObj + 0x198u, &playerPtr, sizeof(playerPtr));
            std::memcpy(playerCharObj + 0x320u, &playerRpgPtr, sizeof(playerRpgPtr));

            FakeCharListNode cHead{}, cNode1{}, cNode2{};
            cHead.next = &cNode1;
            cHead.prev = &cNode2;
            cNode1.next = &cNode2;
            cNode1.prev = &cHead;
            cNode1.charObj = enemyCharObj;
            cNode2.next = &cHead;
            cNode2.prev = &cNode1;
            cNode2.charObj = playerCharObj;
            const void* cHeadPtr = &cHead;
            std::memcpy(fakeObjLib + kAchObjLibCharsListHeadOffset, &cHeadPtr, sizeof(cHeadPtr));

            EXPECT(FindPlayerCharIdForRpgCharInObjLib(fakeObjLib, enemyRpgPtr, localPlayer) == 0u);
            const uint32_t resolvedId = FindPlayerCharIdForRpgCharInObjLib(fakeObjLib, playerRpgPtr, localPlayer);
            EXPECT(resolvedId == playerCharId);

            // Dose 1: 2 kills (25s -> 20s). Then Dose 2 resets streak via real resolved charId even when
            // Dose 2's first kill timer (15s) is <= Dose 1's last kill timer (20s)!
            c1Tr.OnPlayerCharUsedFly(resolvedId, 0u);
            auto feedFlyKill = [&](uint32_t flyTimerMs) {
                AchievementKillEvent fk{};
                fk.attackerIsPlayer = true;
                fk.attackerObjectId = resolvedId;
                fk.attackerFlyTimerMs = flyTimerMs;
                fk.victimIsHostile = true;
                fk.victimClassType = kAchObjClassChar;
                c1Tr.OnKillEvent(fk, true);
            };
            feedFlyKill(25000u);
            feedFlyKill(20000u);
            EXPECT(!c1Be.IsUnlocked(AchievementId::MechFlyHigh));

            const uint32_t dose2CharId = FindPlayerCharIdForRpgCharInObjLib(fakeObjLib, playerRpgPtr, localPlayer);
            EXPECT(dose2CharId == playerCharId);
            c1Tr.OnPlayerCharUsedFly(dose2CharId, 18000u); // resets streak to 0!
            feedFlyKill(15000u); // kill 1 of dose 2 (timer <= 20000ms -> would falsely unlock without reset!)
            EXPECT(!c1Be.IsUnlocked(AchievementId::MechFlyHigh));
            feedFlyKill(12000u); // kill 2 of dose 2
            EXPECT(!c1Be.IsUnlocked(AchievementId::MechFlyHigh));
            feedFlyKill(9000u);  // kill 3 of dose 2 -> unlocks #7!
            EXPECT(c1Be.IsUnlocked(AchievementId::MechFlyHigh));
        }

        // 6m. Synthetic ObjectLibrary all-objects RB-tree ([objLib + 0x20]) lookup for ANIM_TIGER (class 3, olbId 4001),
        //     including post-erase MSVC6 _Nil sentinel (_Nil->_Parent != nullptr and poisoned [_Nil + 0x10]) and empty map.
        {
            struct FakeObjMapNode {
                FakeObjMapNode* left = nullptr;
                FakeObjMapNode* parent = nullptr;
                FakeObjMapNode* right = nullptr;
                uint32_t key = 0u;
                const void* obj = nullptr;
                uint32_t color = 1u;
            };
            static_assert(offsetof(FakeObjMapNode, obj) == 0x10u, "ObjectLibrary map node obj offset must be +0x10");

            auto* const poisonPage = static_cast<uint8_t*>(
                VirtualAlloc(nullptr, 4096u, MEM_COMMIT | MEM_RESERVE, PAGE_NOACCESS)
            );
            EXPECT(poisonPage != nullptr);

            alignas(16) uint8_t fakeObjLib[0x100]{};
            alignas(16) uint8_t fakeOtherObj[0x40]{};
            const uint32_t otherCls = kAchObjClassBuild;
            std::memcpy(fakeOtherObj + 0x08u, &otherCls, sizeof(otherCls));

            alignas(16) uint8_t fakeTiger[0x100]{};
            const uint32_t tigerOlb = kAchOlbAnimTiger;
            const uint32_t tigerCls = kAchObjClassAnim;
            const uint8_t oneByte = 1u;
            std::memcpy(fakeTiger + 0x04u, &tigerOlb, sizeof(tigerOlb));
            std::memcpy(fakeTiger + 0x08u, &tigerCls, sizeof(tigerCls));
            std::memcpy(fakeTiger + kLootObjActiveFlagOffset, &oneByte, sizeof(oneByte));
            std::memcpy(fakeTiger + kLootObjVisibleFlagOffset, &oneByte, sizeof(oneByte));

            RetailVisibilityNode visHead{}, visNode{};
            visHead.next = &visNode;
            visHead.prev = &visNode;
            visNode.next = &visHead;
            visNode.prev = &visHead;
            visNode.value = localPlayer;
            RetailVisibilityList visList{};
            visList.head = &visHead;
            visList.size = 1u;
            std::memcpy(fakeTiger + kLootObjVisibilityListOffset, &visList, sizeof(visList));

            // Post-erase MSVC6 _Nil sentinel: _Left == _Right == nullptr permanently,
            // while _Parent is dirty non-null (left over by _Tree::erase) and +0x10 is uninitialized/poisoned.
            FakeObjMapNode nilNode{};
            FakeObjMapNode mapHead{};
            FakeObjMapNode rootNode{};
            FakeObjMapNode tigerNode{};
            nilNode.left = nullptr;
            nilNode.right = nullptr;
            nilNode.parent = &rootNode;
            nilNode.obj = poisonPage ? (poisonPage + 0x100u) : nullptr;

            // Place _Nil in rootNode.left (popped BEFORE right subtree in LIFO DFS) and ANIM_TIGER in rootNode.right.
            mapHead.left = &rootNode;
            mapHead.parent = &rootNode;
            mapHead.right = &tigerNode;
            rootNode.left = &nilNode;
            rootNode.parent = &mapHead;
            rootNode.right = &tigerNode;
            rootNode.key = 100u;
            rootNode.obj = fakeOtherObj;

            tigerNode.left = &nilNode;
            tigerNode.parent = &rootNode;
            tigerNode.right = &nilNode;
            tigerNode.key = 200u;
            tigerNode.obj = fakeTiger;

            const void* mapHeadPtr = &mapHead;
            std::memcpy(fakeObjLib + kAchObjLibAllObjectsMapHeadOffset, &mapHeadPtr, sizeof(mapHeadPtr));

            EXPECT(CheckTigerVisibleToPlayerInObjLib(fakeObjLib, localPlayer));
            const uint8_t zeroByte = 0u;
            std::memcpy(fakeTiger + kLootObjVisibleFlagOffset, &zeroByte, sizeof(zeroByte));
            EXPECT(!CheckTigerVisibleToPlayerInObjLib(fakeObjLib, localPlayer));

            // Empty map after erasures (_Head->_Left == _Head, _Head->_Parent == _Nil with dirty _Nil->_Parent).
            mapHead.left = &mapHead;
            mapHead.right = &mapHead;
            mapHead.parent = &nilNode;
            EXPECT(!CheckTigerVisibleToPlayerInObjLib(fakeObjLib, localPlayer));

            if (poisonPage) {
                VirtualFree(poisonPage, 0, MEM_RELEASE);
            }
        }

        // 6n. Hand grenade (#10 Clean Sweep) direct-hit (0x5C9586 ApplyWeaponDamage, including CY2KKIUnit* crew
        //     forwarding) + AreaSplashDmg (0x5C963E) wave pairing: 1 direct + 2 splash unlocks #10, vehicle hit +
        //     crew forwarding + splash share one wave, duplicate victim deduplicates, nested vehicle explosion does
        //     not clobber pending direct hit, and separate grenades (even reusing the same heap address) never merge.
        {
            const std::wstring grenStore = (tempDir / L"tracker_c1_grenade_1plus2.json").wstring();
            LocalJsonAchievementBackend grenBe(grenStore);
            AchievementTrackerCore grenTr(&grenBe);
            grenTr.OnMissionStartedFresh("Missions\\Campaign\\Mission_1\\Mission_1.mis");

            GrenadeWaveCoordinator coord{};
            uint32_t nextWave = 100u;
            auto allocWave = [&]() -> uint32_t { return nextWave++; };

            alignas(16) uint8_t directVictim1[0x40]{};
            alignas(16) uint8_t directVictim2[0x40]{};
            alignas(16) uint8_t hitUnit[0x40]{};
            alignas(16) uint8_t crewChar1[0x40]{};
            alignas(16) uint8_t crewChar2[0x40]{};
            alignas(16) uint8_t crewChar3[0x40]{};
            void* const grenSource = fakeRocket + kAchObjDamageSourceOffset;
            constexpr uintptr_t kUnitSelfApplyRet = 0x0071D5B8u;
            constexpr uintptr_t kUnitCrewForwardRet = 0x0071D615u;

            auto feedGrenKill = [&](AchievementTrackerCore& tr, uint32_t victimId, uint32_t waveId,
                                    uint32_t victimCls = kAchObjClassChar) {
                AchievementKillEvent gk{};
                gk.attackerIsPlayer = true;
                gk.victimIsHostile = true;
                gk.victimClassType = victimCls;
                gk.victimObjectId = victimId;
                gk.ammoId = kAchAmmoGrenade;
                gk.splashWaveId = waveId;
                tr.OnKillEvent(gk, true);
            };

            // Throw #1: 1 direct hit + 1 splash = 2 kills (NOT 3).
            // Also verify deduplication if same victim ID were reported twice in the same wave.
            {
                const ThreadDamageContext wCtx = BuildWeaponDamageContext(grenadeDataset, grenSource);
                EXPECT(wCtx.ammoId == kAchAmmoGrenade);
                const uint32_t wDirect = coord.BeginDirectHit(
                    splashSites.rocketDirectHitRet, splashSites, directVictim1,
                    kAchObjClassChar, wCtx.ammoId, grenSource, allocWave()
                );
                EXPECT(wDirect != 0u);
                feedGrenKill(grenTr, 301u, wDirect);

                // Nested vehicle explosion (basicObjDestroyRet) inside ApplyWeaponDamage must NOT clobber pending wave.
                const uint32_t wNestedVeh = coord.ResolveAreaSplash(
                    splashSites.basicObjDestroyRet, splashSites, fakeVehicle + kAchObjDamageSourceOffset,
                    fakeVehicle, 0u, allocWave()
                );
                EXPECT(wNestedVeh != wDirect);

                const ThreadDamageContext sCtx = BuildAreaSplashDamageContext(
                    splashSites.rocketRet2, splashSites, grenSource, directVictim1, 0u
                );
                EXPECT(sCtx.ammoId == kAchAmmoGrenade);
                const uint32_t wSplash = coord.ResolveAreaSplash(
                    splashSites.rocketRet2, splashSites, grenSource, directVictim1, sCtx.ammoId, allocWave()
                );
                EXPECT(wSplash == wDirect); // paired into the same grenade wave!
                feedGrenKill(grenTr, 301u, wSplash); // duplicate victim ID -> deduplicated
                feedGrenKill(grenTr, 302u, wSplash); // 2nd distinct victim
                EXPECT(!grenBe.IsUnlocked(AchievementId::MechGrenadeStrike));
            }

            // Throw #2 (reusing EXACT SAME grenSource heap address!): 1 direct + 1 splash = 2 kills -> MUST NOT merge with Throw #1!
            {
                const uint32_t wDirect2 = coord.BeginDirectHit(
                    splashSites.rocketDirectHitRet, splashSites, directVictim2,
                    kAchObjClassChar, kAchAmmoGrenade, grenSource, allocWave()
                );
                const uint32_t wSplash2 = coord.ResolveAreaSplash(
                    splashSites.rocketRet2, splashSites, grenSource, directVictim2, kAchAmmoGrenade, allocWave()
                );
                EXPECT(wSplash2 == wDirect2);
                feedGrenKill(grenTr, 303u, wDirect2);
                feedGrenKill(grenTr, 304u, wSplash2);
                EXPECT(!grenBe.IsUnlocked(AchievementId::MechGrenadeStrike));
            }

            // Throw #3 (ground-only splash after an unconsumed direct hit, reusing same grenSource): must NOT merge!
            {
                const uint32_t wDirect3 = coord.BeginDirectHit(
                    splashSites.rocketDirectHitRet, splashSites, directVictim1,
                    kAchObjClassChar, kAchAmmoGrenade, grenSource, allocWave()
                );
                feedGrenKill(grenTr, 305u, wDirect3);
                // Next grenade hits ground (excludeObj == nullptr) -> gets fresh wave, clears stale pending!
                const uint32_t wGroundSplash = coord.ResolveAreaSplash(
                    splashSites.rocketRet1, splashSites, grenSource, nullptr, kAchAmmoGrenade, allocWave()
                );
                EXPECT(wGroundSplash != wDirect3);
                feedGrenKill(grenTr, 306u, wGroundSplash);
                feedGrenKill(grenTr, 307u, wGroundSplash);
                EXPECT(!grenBe.IsUnlocked(AchievementId::MechGrenadeStrike));
            }

            // Throw #4: 1 direct hit + 2 splash kills by ONE grenade -> total 3 distinct victims -> UNLOCKS #10!
            {
                const uint32_t wDirect4 = coord.BeginDirectHit(
                    splashSites.rocketDirectHitRet, splashSites, directVictim1,
                    kAchObjClassChar, kAchAmmoGrenade, grenSource, allocWave()
                );
                feedGrenKill(grenTr, 401u, wDirect4);
                const uint32_t wSplash4 = coord.ResolveAreaSplash(
                    splashSites.rocketRet2, splashSites, grenSource, directVictim1, kAchAmmoGrenade, allocWave()
                );
                EXPECT(wSplash4 == wDirect4);
                feedGrenKill(grenTr, 402u, wSplash4);
                EXPECT(!grenBe.IsUnlocked(AchievementId::MechGrenadeStrike));
                feedGrenKill(grenTr, 403u, wSplash4);
                EXPECT(grenBe.IsUnlocked(AchievementId::MechGrenadeStrike));
            }

            // Throw #5 (CY2KKIUnit* crew forwarding + splash pairing on a fresh tracker):
            // Grenade hits a vehicle (`hitUnit`), CY2KKIUnit::ApplyWeaponDamage calls 0x57CB70 on `hitUnit` then
            // forwards 0x57CB70 to 2 crewmen (2 kills), and 0x5C963E AreaSplashDmg(..., excludeObj = hitUnit) kills
            // 1 nearby soldier -> all share ONE wave and unlock #10!
            {
                const std::wstring vehStore = (tempDir / L"tracker_c1_grenade_veh_crew_splash.json").wstring();
                LocalJsonAchievementBackend vehBe(vehStore);
                AchievementTrackerCore vehTr(&vehBe);
                vehTr.OnMissionStartedFresh("Missions\\Campaign\\Mission_1\\Mission_1.mis");

                // Control: unconsumed unit direct hit + 1 crew kill, followed by a SECOND grenade reusing exact same
                // grenSource hitting a soldier directly at 0x5C9586 (rocketDirectHitRet) MUST NOT merge!
                const uint32_t wUnconsumedUnit = coord.BeginDirectHit(
                    kUnitSelfApplyRet, splashSites, hitUnit,
                    kAchObjClassUnit, kAchAmmoGrenade, grenSource, allocWave()
                );
                const uint32_t wUnconsumedCrew = coord.BeginDirectHit(
                    kUnitCrewForwardRet, splashSites, crewChar1,
                    kAchObjClassChar, kAchAmmoGrenade, grenSource, allocWave()
                );
                EXPECT(wUnconsumedCrew == wUnconsumedUnit);
                feedGrenKill(vehTr, 501u, wUnconsumedCrew);

                const uint32_t wSecondGrenDirectChar = coord.BeginDirectHit(
                    splashSites.rocketDirectHitRet, splashSites, directVictim1,
                    kAchObjClassChar, kAchAmmoGrenade, grenSource, allocWave()
                );
                EXPECT(wSecondGrenDirectChar != wUnconsumedUnit);
                const uint32_t wSecondGrenSplash = coord.ResolveAreaSplash(
                    splashSites.rocketRet2, splashSites, grenSource, directVictim1, kAchAmmoGrenade, allocWave()
                );
                EXPECT(wSecondGrenSplash == wSecondGrenDirectChar);
                feedGrenKill(vehTr, 502u, wSecondGrenDirectChar);
                feedGrenKill(vehTr, 503u, wSecondGrenSplash);
                EXPECT(!vehBe.IsUnlocked(AchievementId::MechGrenadeStrike));

                // Now one grenade hits `hitUnit`, forwards to crew1 + crew2 (2 kills), then AreaSplashDmg
                // (excludeObj = hitUnit) kills 1 nearby soldier -> total 3 kills in one wave -> UNLOCKS #10!
                const uint32_t wUnit = coord.BeginDirectHit(
                    kUnitSelfApplyRet, splashSites, hitUnit,
                    kAchObjClassUnit, kAchAmmoGrenade, grenSource, allocWave()
                );
                const uint32_t wCrew1 = coord.BeginDirectHit(
                    kUnitCrewForwardRet, splashSites, crewChar1,
                    kAchObjClassChar, kAchAmmoGrenade, grenSource, allocWave()
                );
                const uint32_t wCrew2 = coord.BeginDirectHit(
                    kUnitCrewForwardRet, splashSites, crewChar2,
                    kAchObjClassChar, kAchAmmoGrenade, grenSource, allocWave()
                );
                EXPECT(wCrew1 == wUnit && wCrew2 == wUnit);
                feedGrenKill(vehTr, 601u, wCrew1);
                feedGrenKill(vehTr, 602u, wCrew2);
                EXPECT(!vehBe.IsUnlocked(AchievementId::MechGrenadeStrike));

                const uint32_t wUnitSplash = coord.ResolveAreaSplash(
                    splashSites.rocketRet2, splashSites, grenSource, hitUnit, kAchAmmoGrenade, allocWave()
                );
                EXPECT(wUnitSplash == wUnit);
                feedGrenKill(vehTr, 603u, wUnitSplash);
                EXPECT(vehBe.IsUnlocked(AchievementId::MechGrenadeStrike));
            }

            // Throw #6: 3 crewmen killed inside one open vehicle (no splash kills needed) -> UNLOCKS #10!
            {
                const std::wstring crew3Store = (tempDir / L"tracker_c1_grenade_3crew.json").wstring();
                LocalJsonAchievementBackend crew3Be(crew3Store);
                AchievementTrackerCore crew3Tr(&crew3Be);
                crew3Tr.OnMissionStartedFresh("Missions\\Campaign\\Mission_1\\Mission_1.mis");

                const uint32_t wUnit = coord.BeginDirectHit(
                    kUnitSelfApplyRet, splashSites, hitUnit,
                    kAchObjClassUnit, kAchAmmoGrenade, grenSource, allocWave()
                );
                const uint32_t wC1 = coord.BeginDirectHit(
                    kUnitCrewForwardRet, splashSites, crewChar1,
                    kAchObjClassChar, kAchAmmoGrenade, grenSource, allocWave()
                );
                const uint32_t wC2 = coord.BeginDirectHit(
                    kUnitCrewForwardRet, splashSites, crewChar2,
                    kAchObjClassChar, kAchAmmoGrenade, grenSource, allocWave()
                );
                const uint32_t wC3 = coord.BeginDirectHit(
                    kUnitCrewForwardRet, splashSites, crewChar3,
                    kAchObjClassChar, kAchAmmoGrenade, grenSource, allocWave()
                );
                EXPECT(wC1 == wUnit && wC2 == wUnit && wC3 == wUnit);
                feedGrenKill(crew3Tr, 701u, wC1);
                feedGrenKill(crew3Tr, 702u, wC2);
                EXPECT(!crew3Be.IsUnlocked(AchievementId::MechGrenadeStrike));
                feedGrenKill(crew3Tr, 703u, wC3);
                EXPECT(crew3Be.IsUnlocked(AchievementId::MechGrenadeStrike));

                // Subsequent AreaSplashDmg consumes pending cleanly so a later grenade reusing grenSource gets a fresh wave.
                const uint32_t wPost = coord.ResolveAreaSplash(
                    splashSites.rocketRet2, splashSites, grenSource, hitUnit, kAchAmmoGrenade, allocWave()
                );
                EXPECT(wPost == wUnit);
                const uint32_t wNext = coord.BeginDirectHit(
                    kUnitSelfApplyRet, splashSites, hitUnit,
                    kAchObjClassUnit, kAchAmmoGrenade, grenSource, allocWave()
                );
                EXPECT(wNext != wUnit);
            }
        }

        // 6o. Sidecar ID-list capacity guard: kAchSidecarMaxIdListEntries (4096) IDs round-trip cleanly;
        //     4097 IDs are rejected fail-closed (no silent drop).
        {
            EXPECT(kAchSidecarMaxIdListEntries == 4096u);
            AchievementRunSidecar scMax{};
            scMax.missionLeaf = "mission_1";
            scMax.saveSize = 100u;
            scMax.saveMtime = 200u;
            scMax.playerPlacedMineIds.reserve(kAchSidecarMaxIdListEntries);
            for (uint32_t i = 1u; i <= static_cast<uint32_t>(kAchSidecarMaxIdListEntries); ++i) {
                scMax.playerPlacedMineIds.push_back(i);
            }
            const std::string jsonMax = SerializeAchievementSidecarJson(scMax);
            AchievementRunSidecar parsedMax{};
            EXPECT(ParseAchievementSidecarJson(jsonMax, parsedMax));
            EXPECT(parsedMax.playerPlacedMineIds.size() == kAchSidecarMaxIdListEntries);
            EXPECT(parsedMax.playerPlacedMineIds.back() == static_cast<uint32_t>(kAchSidecarMaxIdListEntries));

            // 4097 IDs must fail parsing (fail-closed) rather than silently dropping entry #4097!
            AchievementRunSidecar scOvf = scMax;
            scOvf.playerPlacedMineIds.push_back(static_cast<uint32_t>(kAchSidecarMaxIdListEntries + 1u));
            const std::string jsonOvf = SerializeAchievementSidecarJson(scOvf);
            AchievementRunSidecar parsedOvf{};
            EXPECT(!ParseAchievementSidecarJson(jsonOvf, parsedOvf));

            // Loading a rejected/overflowing sidecar taints the run and blocks achievements fail-closed.
            const std::wstring ovfStore = (tempDir / L"tracker_c1_sidecar_ovf.json").wstring();
            LocalJsonAchievementBackend ovfBe(ovfStore);
            AchievementTrackerCore ovfTr(&ovfBe);
            ovfTr.OnMissionLoadedFromSave("mission_1", nullptr, true);
            EXPECT(ovfTr.IsRunTainted());
            ovfTr.OnPlayerCharDisarmedMine(9999u, true);
            EXPECT(ovfBe.GetRecord(AchievementId::MechDefusalExpert).progress == 0u);
        }
    }

    std::error_code ec;
    std::filesystem::remove_all(tempDir, ec);
}

void TestBatchRuntimeSafety() {
    using namespace bw;

    // 1. PatchIatSlot hardening: reject OriginalFirstThunk == 0 and OOB RVAs (>= SizeOfImage).
    {
        constexpr uint32_t kImageSize = 4096u;
        auto* page = static_cast<uint8_t*>(
            VirtualAlloc(nullptr, kImageSize, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
        EXPECT(page != nullptr);
        if (page) {
            constexpr uint32_t kNtOffset = 0x80u;
            constexpr uint32_t kImpDescRva = 0x200u;
            constexpr uint32_t kDllNameRva = 0x300u;
            constexpr uint32_t kOrigThunkRva = 0x340u;
            constexpr uint32_t kFirstThunkRva = 0x360u;
            constexpr uint32_t kByNameRva = 0x380u;

            auto resetSyntheticPe = [&]() {
                std::memset(page, 0, kImageSize);
                auto* dos = reinterpret_cast<IMAGE_DOS_HEADER*>(page);
                dos->e_magic = IMAGE_DOS_SIGNATURE;
                dos->e_lfanew = static_cast<LONG>(kNtOffset);

                auto* nt = reinterpret_cast<IMAGE_NT_HEADERS32*>(page + kNtOffset);
                nt->Signature = IMAGE_NT_SIGNATURE;
                nt->OptionalHeader.Magic = IMAGE_NT_OPTIONAL_HDR32_MAGIC;
                nt->OptionalHeader.SizeOfImage = kImageSize;
                nt->OptionalHeader.NumberOfRvaAndSizes = IMAGE_NUMBEROF_DIRECTORY_ENTRIES;
                nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT].VirtualAddress = kImpDescRva;
                nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT].Size =
                    2u * sizeof(IMAGE_IMPORT_DESCRIPTOR);

                auto* desc = reinterpret_cast<IMAGE_IMPORT_DESCRIPTOR*>(page + kImpDescRva);
                desc->OriginalFirstThunk = kOrigThunkRva;
                desc->Name = kDllNameRva;
                desc->FirstThunk = kFirstThunkRva;

                std::memcpy(page + kDllNameRva, "KERNEL32.dll", 13u);

                auto* origThunk = reinterpret_cast<IMAGE_THUNK_DATA32*>(page + kOrigThunkRva);
                origThunk[0].u1.AddressOfData = kByNameRva;
                origThunk[1].u1.AddressOfData = 0u;

                auto* iatThunk = reinterpret_cast<IMAGE_THUNK_DATA32*>(page + kFirstThunkRva);
                iatThunk[0].u1.Function = 0x12345678u;
                iatThunk[1].u1.Function = 0u;

                auto* byName = reinterpret_cast<IMAGE_IMPORT_BY_NAME*>(page + kByNameRva);
                byName->Hint = 0u;
                std::memcpy(byName->Name, "GetStartupInfoA", 16u);
            };

            uint32_t dummyReplacementTarget = 0u;
            void* const replacementPtr = &dummyReplacementTarget;

            // 1a. Control: valid synthetic PE32 succeeds and returns original slot pointer.
            resetSyntheticPe();
            void* origOut = nullptr;
            EXPECT(PatchIatSlot(page, "KERNEL32.dll", "GetStartupInfoA", replacementPtr, &origOut));
            EXPECT(origOut == reinterpret_cast<void*>(static_cast<uintptr_t>(0x12345678u)));
            {
                const auto* iatThunk = reinterpret_cast<const IMAGE_THUNK_DATA32*>(page + kFirstThunkRva);
                EXPECT(iatThunk[0].u1.Function == reinterpret_cast<uint32_t>(replacementPtr));
            }

            // 1b. OriginalFirstThunk == 0 must be rejected without dereferencing bound FirstThunk VAs.
            resetSyntheticPe();
            {
                auto* desc = reinterpret_cast<IMAGE_IMPORT_DESCRIPTOR*>(page + kImpDescRva);
                auto* iatThunk = reinterpret_cast<IMAGE_THUNK_DATA32*>(page + kFirstThunkRva);
                desc->OriginalFirstThunk = 0u;
                iatThunk[0].u1.Function = 0x76543210u; // simulated bound VA (would crash if treated as RVA)
                origOut = nullptr;
                EXPECT(!PatchIatSlot(page, "KERNEL32.dll", "GetStartupInfoA", replacementPtr, &origOut));
                EXPECT(origOut == nullptr);
                EXPECT(iatThunk[0].u1.Function == 0x76543210u);
            }

            // 1c. OOB import directory RVA (>= SizeOfImage) must be rejected.
            resetSyntheticPe();
            {
                auto* nt = reinterpret_cast<IMAGE_NT_HEADERS32*>(page + kNtOffset);
                nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT].VirtualAddress = kImageSize;
                EXPECT(!PatchIatSlot(page, "KERNEL32.dll", "GetStartupInfoA", replacementPtr, nullptr));
                nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT].VirtualAddress = 0xFFFFFFF0u;
                EXPECT(!PatchIatSlot(page, "KERNEL32.dll", "GetStartupInfoA", replacementPtr, nullptr));
            }

            // 1d. OOB descriptor Name RVA (>= SizeOfImage) must be rejected.
            resetSyntheticPe();
            {
                auto* desc = reinterpret_cast<IMAGE_IMPORT_DESCRIPTOR*>(page + kImpDescRva);
                desc->Name = kImageSize;
                EXPECT(!PatchIatSlot(page, "KERNEL32.dll", "GetStartupInfoA", replacementPtr, nullptr));
            }

            // 1e. OOB OriginalFirstThunk / FirstThunk RVAs must be rejected.
            resetSyntheticPe();
            {
                auto* desc = reinterpret_cast<IMAGE_IMPORT_DESCRIPTOR*>(page + kImpDescRva);
                desc->OriginalFirstThunk = kImageSize;
                EXPECT(!PatchIatSlot(page, "KERNEL32.dll", "GetStartupInfoA", replacementPtr, nullptr));
            }
            resetSyntheticPe();
            {
                auto* desc = reinterpret_cast<IMAGE_IMPORT_DESCRIPTOR*>(page + kImpDescRva);
                desc->FirstThunk = kImageSize;
                EXPECT(!PatchIatSlot(page, "KERNEL32.dll", "GetStartupInfoA", replacementPtr, nullptr));
            }

            // 1f. OOB IMAGE_IMPORT_BY_NAME RVA (>= SizeOfImage) must be rejected.
            resetSyntheticPe();
            {
                auto* origThunk = reinterpret_cast<IMAGE_THUNK_DATA32*>(page + kOrigThunkRva);
                auto* iatThunk = reinterpret_cast<IMAGE_THUNK_DATA32*>(page + kFirstThunkRva);
                origThunk[0].u1.AddressOfData = kImageSize;
                EXPECT(!PatchIatSlot(page, "KERNEL32.dll", "GetStartupInfoA", replacementPtr, nullptr));
                EXPECT(iatThunk[0].u1.Function == 0x12345678u);
                origThunk[0].u1.AddressOfData = kImageSize - 1u;
                EXPECT(!PatchIatSlot(page, "KERNEL32.dll", "GetStartupInfoA", replacementPtr, nullptr));
            }

            // 1g. Unterminated DLL name at end of image must be rejected safely.
            resetSyntheticPe();
            {
                auto* desc = reinterpret_cast<IMAGE_IMPORT_DESCRIPTOR*>(page + kImpDescRva);
                desc->Name = kImageSize - 4u;
                std::memcpy(page + kImageSize - 4u, "KERN", 4u);
                EXPECT(!PatchIatSlot(page, "KERNEL32.dll", "GetStartupInfoA", replacementPtr, nullptr));
            }

            VirtualFree(page, 0, MEM_RELEASE);
        }
    }

    const auto tempDir = MakeUniqueTempDir(L"b1_safety");

    // 2. LocalJsonAchievementBackend::Load() preservation mode on corrupt, newer-schema, and locked files.
    {
        // 2a. Fresh missing file (ERROR_FILE_NOT_FOUND): succeeds and allows writes.
        const auto freshPath = tempDir / L"fresh_achievements.json";
        LocalJsonAchievementBackend freshBe(freshPath.wstring());
        EXPECT(freshBe.Load());
        EXPECT(!freshBe.IsReadOnlyPreservation());
        EXPECT(freshBe.Unlock(AchievementId::MechNoFlyZone));
        EXPECT(std::filesystem::exists(freshPath));

        // 2b. Missing parent directory (ERROR_PATH_NOT_FOUND): succeeds and allows writes.
        const auto nestedPath = tempDir / L"missing_subdir" / L"achievements.json";
        LocalJsonAchievementBackend nestedBe(nestedPath.wstring());
        EXPECT(nestedBe.Load());
        EXPECT(!nestedBe.IsReadOnlyPreservation());
        EXPECT(nestedBe.Unlock(AchievementId::MechSilentBlade));
        EXPECT(std::filesystem::exists(nestedPath));

        // 2c. Corrupt JSON: Load() fails, enters read-only preservation mode, never overwrites file.
        const auto corruptPath = tempDir / L"corrupt_achievements.json";
        const std::string corruptPayload = "{ \"schema_version\": 1, \"achievements\": BROKEN!!! ";
        {
            std::ofstream ofs(corruptPath, std::ios::binary | std::ios::trunc);
            ofs << corruptPayload;
        }
        LocalJsonAchievementBackend corruptBe(corruptPath.wstring());
        EXPECT(!corruptBe.Load());
        EXPECT(corruptBe.IsReadOnlyPreservation());
        EXPECT(corruptBe.Unlock(AchievementId::MechNoFlyZone));
        corruptBe.AddProgress(AchievementId::MechDefusalExpert, 1u);
        corruptBe.SetBitmaskBit(AchievementId::MissAllEndings, 0u);
        EXPECT(!corruptBe.Save());
        EXPECT(ReadTextFile(corruptPath) == corruptPayload);
        EXPECT(!std::filesystem::exists(corruptPath.wstring() + L".tmp"));

        // 2d. Newer schema version (schema_version: 2): preserved untouched.
        const auto newerPath = tempDir / L"schema_v2_achievements.json";
        const std::string newerPayload =
            "{\n"
            "  \"schema_version\": 2,\n"
            "  \"achievements\": {\n"
            "    \"mech_no_fly_zone\": { \"unlocked\": true, \"unlocked_at\": 1760000000, \"progress\": 1 }\n"
            "  }\n"
            "}\n";
        {
            std::ofstream ofs(newerPath, std::ios::binary | std::ios::trunc);
            ofs << newerPayload;
        }
        LocalJsonAchievementBackend newerBe(newerPath.wstring());
        EXPECT(!newerBe.Load());
        EXPECT(newerBe.IsReadOnlyPreservation());
        EXPECT(newerBe.Unlock(AchievementId::MechSilentBlade));
        newerBe.AddProgress(AchievementId::MechDefusalExpert, 2u);
        newerBe.SetBitmaskBit(AchievementId::MissM4BothSides, 0u);
        EXPECT(!newerBe.Save());
        EXPECT(ReadTextFile(newerPath) == newerPayload);
        EXPECT(!std::filesystem::exists(newerPath.wstring() + L".tmp"));

        // 2e. Locked file (ERROR_SHARING_VIOLATION): Load() fails, enters read-only preservation mode,
        // never overwrites file, and recovers cleanly once unlocked.
        const auto lockedPath = tempDir / L"locked_achievements.json";
        {
            LocalJsonAchievementBackend seedBe(lockedPath.wstring());
            seedBe.SetClockOverrideForTest(1760000123ull);
            EXPECT(seedBe.Load());
            EXPECT(seedBe.Unlock(AchievementId::MechNoFlyZone));
        }
        const std::string originalLockedJson = ReadTextFile(lockedPath);
        EXPECT(originalLockedJson.find("mech_no_fly_zone") != std::string::npos);

        HANDLE hLock = CreateFileW(
            lockedPath.c_str(),
            GENERIC_READ | GENERIC_WRITE,
            0u, // exclusive lock -> triggers ERROR_SHARING_VIOLATION on reader
            nullptr,
            OPEN_EXISTING,
            FILE_ATTRIBUTE_NORMAL,
            nullptr
        );
        EXPECT(hLock != INVALID_HANDLE_VALUE);
        if (hLock != INVALID_HANDLE_VALUE) {
            LocalJsonAchievementBackend lockedBe(lockedPath.wstring());
            EXPECT(!lockedBe.Load());
            EXPECT(lockedBe.IsReadOnlyPreservation());
            EXPECT(lockedBe.Unlock(AchievementId::MechSilentBlade));
            lockedBe.AddProgress(AchievementId::MechDefusalExpert, 1u);
            lockedBe.SetBitmaskBit(AchievementId::MissM4BothSides, 1u);
            EXPECT(!lockedBe.Save());
            CloseHandle(hLock);

            // Original file on disk must remain byte-for-byte intact.
            EXPECT(ReadTextFile(lockedPath) == originalLockedJson);
            EXPECT(!std::filesystem::exists(lockedPath.wstring() + L".tmp"));

            // Once unlocked, Reload exits preservation mode and restores original state.
            EXPECT(lockedBe.Load());
            EXPECT(!lockedBe.IsReadOnlyPreservation());
            EXPECT(lockedBe.IsUnlocked(AchievementId::MechNoFlyZone));
            EXPECT(!lockedBe.IsUnlocked(AchievementId::MechSilentBlade));
        }
    }

    // 3. Cyrillic UTF-8 path conversion and logger safety (no %ls C-locale failure or garbage).
    {
        const std::wstring cyrillicDirName =
            L"\u0418\u0433\u0440\u043E\u043A_\u0422\u0435\u0441\u0442_"
            L"\u041A\u0438\u0440\u0438\u043B\u043B\u0438\u0446\u0430";
        const std::string expectedCyrillicUtf8 =
            "\xD0\x98\xD0\xB3\xD1\x80\xD0\xBE\xD0\xBA_"
            "\xD0\xA2\xD0\xB5\xD1\x81\xD1\x82_"
            "\xD0\x9A\xD0\xB8\xD1\x80\xD0\xB8\xD0\xBB\xD0\xBB\xD0\xB8\xD1\x86\xD0\xB0";

        EXPECT(WidePathToUtf8(L"").empty());
        EXPECT(WidePathToUtf8(cyrillicDirName) == expectedCyrillicUtf8);

        const auto cyrDir = tempDir / cyrillicDirName;
        std::error_code dirEc;
        std::filesystem::create_directories(cyrDir, dirEc);
        const auto cyrStore = cyrDir / L"achievements.json";
        {
            std::ofstream ofs(cyrStore, std::ios::binary | std::ios::trunc);
            ofs << "{ invalid_cyrillic_test ";
        }

        const auto logPath = tempDir / L"cyrillic_utf8.log";
        Logger::Init(logPath.wstring());
        BW_LOG_INFO("UTF8_DIRECT: '%s'", WidePathToUtf8(cyrStore.wstring()).c_str());

        LocalJsonAchievementBackend cyrBe(cyrStore.wstring());
        EXPECT(!cyrBe.Load());
        EXPECT(cyrBe.IsReadOnlyPreservation());
        EXPECT(cyrBe.Unlock(AchievementId::MechNoFlyZone));
        Logger::Write(LogLevel::Info, nullptr); // zero-init / null-fmt guard
        Logger::Shutdown();

        const std::string logText = ReadTextFile(logPath);
        EXPECT(logText.find("UTF8_DIRECT: '") != std::string::npos);
        EXPECT(logText.find(expectedCyrillicUtf8) != std::string::npos);
        EXPECT(logText.find("entering read-only preservation mode") != std::string::npos);
        EXPECT(logText.find("preserving existing '") != std::string::npos);
        // Verify all three log lines carry the full UTF-8 Cyrillic segment intact.
        size_t occurrences = 0u;
        size_t pos = 0u;
        while ((pos = logText.find(expectedCyrillicUtf8, pos)) != std::string::npos) {
            ++occurrences;
            pos += expectedCyrillicUtf8.size();
        }
        EXPECT(occurrences >= 3u);
    }

    // 4. Runtime::Initialize() on an unrecognized x86 host (bw_tests.exe) must not create soa_bw.log/ini.
    {
        EXPECT(DetectCurrentBuild().build == GameBuild::Unknown);
        wchar_t exePathBuf[MAX_PATH]{};
        const DWORD exeLen = GetModuleFileNameW(nullptr, exePathBuf, MAX_PATH);
        if (exeLen > 0u && exeLen < MAX_PATH) {
            const auto exeDir = std::filesystem::path(std::wstring(exePathBuf, exeLen)).parent_path();
            const auto logFile = exeDir / L"soa_bw.log";
            const auto iniFile = exeDir / L"soa_bw.ini";
            const bool logExistedBefore = std::filesystem::exists(logFile);
            const bool iniExistedBefore = std::filesystem::exists(iniFile);
            Runtime::Initialize();
            Runtime::Shutdown();
            if (!logExistedBefore) {
                EXPECT(!std::filesystem::exists(logFile));
            }
            if (!iniExistedBefore) {
                EXPECT(!std::filesystem::exists(iniFile));
            }
        }
    }

    std::error_code ec;
    std::filesystem::remove_all(tempDir, ec);
}

void TestBatchHooksFowSehLauncher() {
    using namespace bw;

    // 1. patch_lod: forced-mesh override in HookedObjectGetRenderLod & TerrainTileBakeLimit gating.
    {
        int meshH = 1, meshM = 2, meshL = 3, forcedMesh = 99;
        const ObjectLodEntry entries[3] = {
            {30.0f, &meshH},
            {70.0f, &meshM},
            {1000.0f, &meshL},
        };

        alignas(16) uint8_t obj3d[0x90]{};
        const ObjectLodEntry* beginPtr = entries;
        const ObjectLodEntry* endPtr = entries + 3;
        const float dist = 150.0f;
        std::memcpy(obj3d + k3dObjCameraDistOffset, &dist, sizeof(dist));
        std::memcpy(obj3d + k3dObjLodBeginOffset, &beginPtr, sizeof(beginPtr));
        std::memcpy(obj3d + k3dObjLodEndOffset, &endPtr, sizeof(endPtr));

        struct FallbackCtx {
            int calls = 0;
            void* retMesh = nullptr;
            float retAlpha = 0.77f;
        };
        auto fallbackFn = [](void* /*self*/, float* outAlpha, void* userCtx) -> void* {
            auto* ctx = static_cast<FallbackCtx*>(userCtx);
            ++ctx->calls;
            if (outAlpha) {
                *outAlpha = ctx->retAlpha;
            }
            return ctx->retMesh;
        };

        // 1a. No forced mesh in SP -> overrides to meshH without calling fallback.
        EXPECT(!HasObjectForcedMeshOverride(nullptr));
        EXPECT(!HasObjectForcedMeshOverride(obj3d));
        FallbackCtx fb{};
        fb.retMesh = &forcedMesh;
        float alpha = 0.0f;
        void* mesh = ResolveObjectRenderLodWithFallback(obj3d, &alpha, /*isMultiplayer=*/false, fallbackFn, &fb);
        EXPECT(mesh == &meshH);
        EXPECT(std::fabs(alpha - 1.0f) < 1e-6f);
        EXPECT(fb.calls == 0);

        // 1b. Non-null forcedMesh at +0x80 -> must defer to retail fallback (never clobber forcedMesh).
        void* forcedPtr = &forcedMesh;
        std::memcpy(obj3d + k3dObjForcedMeshOffset, &forcedPtr, sizeof(forcedPtr));
        EXPECT(HasObjectForcedMeshOverride(obj3d));
        alpha = 0.0f;
        mesh = ResolveObjectRenderLodWithFallback(obj3d, &alpha, /*isMultiplayer=*/false, fallbackFn, &fb);
        EXPECT(mesh == &forcedMesh);
        EXPECT(std::fabs(alpha - 0.77f) < 1e-6f);
        EXPECT(fb.calls == 1);

        // 1c. Clear forcedMesh, multiplayer active -> must defer to retail fallback.
        forcedPtr = nullptr;
        std::memcpy(obj3d + k3dObjForcedMeshOffset, &forcedPtr, sizeof(forcedPtr));
        fb.retMesh = &meshL;
        mesh = ResolveObjectRenderLodWithFallback(obj3d, &alpha, /*isMultiplayer=*/true, fallbackFn, &fb);
        EXPECT(mesh == &meshL);
        EXPECT(fb.calls == 2);

        // 1d. Invalid LOD span in SP -> must defer to retail fallback.
        std::memcpy(obj3d + k3dObjLodEndOffset, &beginPtr, sizeof(beginPtr));
        mesh = ResolveObjectRenderLodWithFallback(obj3d, &alpha, /*isMultiplayer=*/false, fallbackFn, &fb);
        EXPECT(mesh == &meshL);
        EXPECT(fb.calls == 3);

        // 1e. Config gating plan & TerrainTileBakeLimit gating.
        Config cfgDisabled{};
        cfgDisabled.enabled = false;
        cfgDisabled.graphics.objectLod = false;
        cfgDisabled.graphics.terrainLod = false;
        const LodPatchPlan planDisabled = ComputeLodPatchPlan(cfgDisabled);
        EXPECT(!planDisabled.disableObjectLod);
        EXPECT(!planDisabled.disableTerrainLod);
        EXPECT(!planDisabled.patchTerrainTileBakeLimit);
        EXPECT(!InstallLodPatch(cfgDisabled));

        Config cfgStockBoth{};
        cfgStockBoth.enabled = true;
        cfgStockBoth.graphics.objectLod = true;
        cfgStockBoth.graphics.terrainLod = true;
        const LodPatchPlan planStock = ComputeLodPatchPlan(cfgStockBoth);
        EXPECT(!planStock.disableObjectLod);
        EXPECT(!planStock.disableTerrainLod);
        EXPECT(!planStock.patchTerrainTileBakeLimit);
        EXPECT(!InstallLodPatch(cfgStockBoth));

        Config cfgOnlyObj{};
        cfgOnlyObj.enabled = true;
        cfgOnlyObj.graphics.objectLod = false;
        cfgOnlyObj.graphics.terrainLod = true;
        const LodPatchPlan planOnlyObj = ComputeLodPatchPlan(cfgOnlyObj);
        EXPECT(planOnlyObj.disableObjectLod);
        EXPECT(!planOnlyObj.disableTerrainLod);
        EXPECT(!planOnlyObj.patchTerrainTileBakeLimit);

        Config cfgOnlyTerrain{};
        cfgOnlyTerrain.enabled = true;
        cfgOnlyTerrain.graphics.objectLod = true;
        cfgOnlyTerrain.graphics.terrainLod = false;
        const LodPatchPlan planOnlyTerrain = ComputeLodPatchPlan(cfgOnlyTerrain);
        EXPECT(!planOnlyTerrain.disableObjectLod);
        EXPECT(planOnlyTerrain.disableTerrainLod);
        EXPECT(planOnlyTerrain.patchTerrainTileBakeLimit);

        Config cfgBothDisabled{};
        cfgBothDisabled.enabled = true;
        cfgBothDisabled.graphics.objectLod = false;
        cfgBothDisabled.graphics.terrainLod = false;
        const LodPatchPlan planBoth = ComputeLodPatchPlan(cfgBothDisabled);
        EXPECT(planBoth.disableObjectLod);
        EXPECT(planBoth.disableTerrainLod);
        EXPECT(planBoth.patchTerrainTileBakeLimit);
    }

    // 2. patch_dynamic_lights: POD SEH guards on malformed inputs & WeaponFlash FoW visibility filter.
    {
        BwDx7DynamicLight light{};
        const void* const unmappedPtr = reinterpret_cast<const void*>(static_cast<uintptr_t>(0x100u));

        // 2a. Unmapped pointers into BuildParticleSystemDynamicLight / FireShape01 / Ex01 / WeaponFlash.
        EXPECT(!BuildParticleSystemDynamicLight(ParticleLightKind::ExpPart01, unmappedPtr, unmappedPtr, 1000u, light));
        EXPECT(!BuildFireShape01DynamicLight(unmappedPtr, 1000u, light));
        EXPECT(!BuildEx01DynamicLight(unmappedPtr, light));

        // Valid particle system struct pointing to unmapped particle array.
        alignas(16) uint8_t badPs[0x30]{};
        const uint8_t* badArr = reinterpret_cast<const uint8_t*>(static_cast<uintptr_t>(0x200u));
        const uint32_t badCount = 8u;
        std::memcpy(badPs + 0x0Cu, &badArr, sizeof(badArr));
        std::memcpy(badPs + 0x24u, &badCount, sizeof(badCount));
        EXPECT(!BuildParticleSystemDynamicLight(ParticleLightKind::Fire01, badPs, badPs, 1000u, light));

        float worldPos[3]{};
        EXPECT(!ExtractWeaponFlashActivePosition(unmappedPtr, worldPos));

        // Weapon with unmapped flash entry vector.
        alignas(16) uint8_t badWeapon[0xF8]{};
        const uintptr_t badVecBegin = 0x1000u;
        const uintptr_t badVecEnd = 0x1008u;
        std::memcpy(badWeapon + 0xE8u, &badVecBegin, sizeof(badVecBegin));
        std::memcpy(badWeapon + 0xECu, &badVecEnd, sizeof(badVecEnd));
        EXPECT(!ExtractWeaponFlashActivePosition(badWeapon, worldPos));

        // Weapon with unmapped entry pointer, unmapped childNode, and unmapped vtable.
        void* badEntries[1] = {reinterpret_cast<void*>(static_cast<uintptr_t>(0x200u))};
        void** vBeg = &badEntries[0];
        void** vEnd = &badEntries[1];
        std::memcpy(badWeapon + 0xE8u, &vBeg, sizeof(vBeg));
        std::memcpy(badWeapon + 0xECu, &vEnd, sizeof(vEnd));
        EXPECT(!ExtractWeaponFlashActivePosition(badWeapon, worldPos));

        struct FakeSceneNode {
            void* const* vtable = nullptr;
            uint8_t pad[0x30]{};
            void* parent = nullptr; // +0x34
            float offset[3]{};

            static void __thiscall TransformPoint(void* self, float* pt) {
                const auto* n = static_cast<const FakeSceneNode*>(self);
                pt[0] += n->offset[0];
                pt[1] += n->offset[1];
                pt[2] += n->offset[2];
            }
        };
        struct FakeFlashEntry {
            uint32_t unused = 0u;
            void* childNode = nullptr;
            void* parentNode = nullptr;
        };

        void* fakeNodeVt[0x60 / sizeof(void*)]{};
        fakeNodeVt[0x58 / sizeof(void*)] = reinterpret_cast<void*>(&FakeSceneNode::TransformPoint);

        FakeSceneNode rootNode{};
        rootNode.vtable = fakeNodeVt;
        rootNode.parent = nullptr;
        rootNode.offset[0] = 5.0f; rootNode.offset[1] = 10.0f; rootNode.offset[2] = 1.0f;

        FakeSceneNode badVtableNode{};
        badVtableNode.vtable = reinterpret_cast<void* const*>(static_cast<uintptr_t>(0x400u));
        badVtableNode.parent = &rootNode;
        FakeFlashEntry badVtEntry{0u, &badVtableNode, &rootNode};
        badEntries[0] = &badVtEntry;
        EXPECT(!ExtractWeaponFlashActivePosition(badWeapon, worldPos));

        // Cyclic parent chain (self-parent) must fail closed instead of accepting truncated walk.
        FakeSceneNode cyclicNode{};
        cyclicNode.vtable = fakeNodeVt;
        cyclicNode.parent = &cyclicNode;
        FakeFlashEntry cyclicEntry{0u, &cyclicNode, &cyclicNode};
        badEntries[0] = &cyclicEntry;
        EXPECT(!ExtractWeaponFlashActivePosition(badWeapon, worldPos));

        // 2b. WeaponFlash FoW visibility filter (TryBuildVisibleWeaponFlashDynamicLight).
        alignas(16) uint8_t localPlayer[0x80]{};
        alignas(16) uint8_t enemyPlayer[0x80]{};
        {
            const uint32_t one = 1u;
            std::memcpy(localPlayer + kPlayerIsLocalFlagOffset, &one, sizeof(one));
        }
        const void* players[2] = {localPlayer, enemyPlayer};
        alignas(16) uint8_t playerLib[0x40]{};
        {
            const void* cached = localPlayer;
            const uintptr_t pb = reinterpret_cast<uintptr_t>(&players[0]);
            const uintptr_t pe = reinterpret_cast<uintptr_t>(&players[2]);
            std::memcpy(playerLib + kPlayerLibraryCachedLocalOffset, &cached, sizeof(cached));
            std::memcpy(playerLib + kPlayerLibraryVecBeginOffset, &pb, sizeof(pb));
            std::memcpy(playerLib + kPlayerLibraryVecEndOffset, &pe, sizeof(pe));
        }

        RetailVisibilityNode visHead{};
        RetailVisibilityNode visNode{};
        visHead.next = &visNode;
        visHead.prev = &visNode;
        visNode.prev = &visHead;
        visNode.next = &visHead;
        visNode.value = localPlayer;
        const RetailVisibilityList visibleList{&visHead, 1u};

        RetailVisibilityNode emptyHead{};
        emptyHead.next = &emptyHead;
        emptyHead.prev = &emptyHead;
        const RetailVisibilityList emptyList{&emptyHead, 0u};

        alignas(16) uint8_t renderItem[0xA0]{};
        float alpha = 1.0f;
        std::memcpy(renderItem + kVfxRenderItemFadeAlphaOffset, &alpha, sizeof(alpha));

        alignas(16) uint8_t shooterChar[0x400]{};
        const uint32_t charType = kVfxBasicObjClassTypeChar;
        const void* itemPtr = renderItem;
        std::memcpy(shooterChar + kVfxBasicObjClassTypeOffset, &charType, sizeof(charType));
        std::memcpy(shooterChar + kVfxBasicObjRenderItemOffset, &itemPtr, sizeof(itemPtr));
        shooterChar[kVfxBasicObjActiveFlagOffset] = 1u;
        shooterChar[kVfxBasicObjVisibleFlagOffset] = 1u;
        std::memcpy(shooterChar + kVfxBasicObjVisibilityListOffset, &visibleList, sizeof(visibleList));

        FakeSceneNode flashNode{};
        flashNode.vtable = fakeNodeVt;
        flashNode.parent = &rootNode;
        flashNode.offset[0] = 3.0f; flashNode.offset[1] = 4.0f; flashNode.offset[2] = 0.5f;
        FakeFlashEntry goodEntry{0u, &flashNode, &rootNode};
        void* goodEntries[1] = {&goodEntry};
        void** gBeg = &goodEntries[0];
        void** gEnd = &goodEntries[1];

        alignas(16) uint8_t weapon[0xF8]{};
        const void* ownerPtr = shooterChar;
        std::memcpy(weapon + kVfxWeaponOwnerOffset, &ownerPtr, sizeof(ownerPtr));
        std::memcpy(weapon + 0xE8u, &gBeg, sizeof(gBeg));
        std::memcpy(weapon + 0xECu, &gEnd, sizeof(gEnd));

        // Visible shooter -> builds muzzle flash dynamic light at (8, 14, 1.5).
        EXPECT(TryBuildVisibleWeaponFlashDynamicLight(weapon, playerLib, light));
        EXPECT(std::fabs(light.pos[0] - 8.0f) < 1e-4f);
        EXPECT(std::fabs(light.pos[1] - 14.0f) < 1e-4f);
        EXPECT(std::fabs(light.pos[2] - 1.5f) < 1e-4f);

        // Hidden via visibleFlag == 0 -> blocked.
        shooterChar[kVfxBasicObjVisibleFlagOffset] = 0u;
        EXPECT(!TryBuildVisibleWeaponFlashDynamicLight(weapon, playerLib, light));
        shooterChar[kVfxBasicObjVisibleFlagOffset] = 1u;

        // Hidden via visibility list not containing localPlayer -> blocked.
        std::memcpy(shooterChar + kVfxBasicObjVisibilityListOffset, &emptyList, sizeof(emptyList));
        EXPECT(!TryBuildVisibleWeaponFlashDynamicLight(weapon, playerLib, light));
        std::memcpy(shooterChar + kVfxBasicObjVisibilityListOffset, &visibleList, sizeof(visibleList));

        // Hidden via fadeAlpha <= 0.01f -> blocked.
        alpha = 0.0f;
        std::memcpy(renderItem + kVfxRenderItemFadeAlphaOffset, &alpha, sizeof(alpha));
        EXPECT(!TryBuildVisibleWeaponFlashDynamicLight(weapon, playerLib, light));
        alpha = 1.0f;
        std::memcpy(renderItem + kVfxRenderItemFadeAlphaOffset, &alpha, sizeof(alpha));

        // Boarded shooter checks vehicle FoW instead of soldier FoW.
        alignas(16) uint8_t vehicle[0x200]{};
        std::memcpy(vehicle + kVfxBasicObjRenderItemOffset, &itemPtr, sizeof(itemPtr));
        vehicle[kVfxBasicObjActiveFlagOffset] = 1u;
        vehicle[kVfxBasicObjVisibleFlagOffset] = 0u; // vehicle hidden in FoW
        std::memcpy(vehicle + kVfxBasicObjVisibilityListOffset, &emptyList, sizeof(emptyList));
        const void* vehPtr = vehicle;
        std::memcpy(shooterChar + kVfxCharBoardedVehicleOffset, &vehPtr, sizeof(vehPtr));
        EXPECT(!TryBuildVisibleWeaponFlashDynamicLight(weapon, playerLib, light));

        vehicle[kVfxBasicObjVisibleFlagOffset] = 1u;
        std::memcpy(vehicle + kVfxBasicObjVisibilityListOffset, &visibleList, sizeof(visibleList));
        EXPECT(TryBuildVisibleWeaponFlashDynamicLight(weapon, playerLib, light));

        // Fail-closed when playerLibrary is null or unmapped.
        EXPECT(!TryBuildVisibleWeaponFlashDynamicLight(weapon, nullptr, light));
        EXPECT(!TryBuildVisibleWeaponFlashDynamicLight(weapon, unmappedPtr, light));

        // Detached flash -> blocked even when owner is visible.
        flashNode.parent = nullptr;
        EXPECT(!TryBuildVisibleWeaponFlashDynamicLight(weapon, playerLib, light));
    }

    // 3. patch_grass_bridge: FoW visibility filtering for vehicles, helicopters, and infantry.
    {
        struct FakeObj { uint8_t bytes[0x500]{}; };
        struct FakeRotor { uint8_t bytes[0x80]{}; };
        struct FakeObjLib { uint8_t bytes[0x100]{}; };
        struct FakeRenderItem { uint8_t bytes[0xA0]{}; };
        struct FakePlayer { uint8_t bytes[0x80]{}; };
        struct FakePlayerLib { uint8_t bytes[0x40]{}; };

        FakePlayer localPlayer{};
        FakePlayer enemyPlayer{};
        {
            const uint32_t one = 1u;
            std::memcpy(localPlayer.bytes + kPlayerIsLocalFlagOffset, &one, sizeof(one));
        }
        const void* players[2] = {&localPlayer, &enemyPlayer};
        FakePlayerLib playerLib{};
        {
            const void* cached = &localPlayer;
            const uintptr_t pb = reinterpret_cast<uintptr_t>(&players[0]);
            const uintptr_t pe = reinterpret_cast<uintptr_t>(&players[2]);
            std::memcpy(playerLib.bytes + kPlayerLibraryCachedLocalOffset, &cached, sizeof(cached));
            std::memcpy(playerLib.bytes + kPlayerLibraryVecBeginOffset, &pb, sizeof(pb));
            std::memcpy(playerLib.bytes + kPlayerLibraryVecEndOffset, &pe, sizeof(pe));
        }

        FakeRenderItem visibleItem{};
        FakeRenderItem fadedItem{};
        FakeRenderItem nanAlphaItem{};
        {
            const float a1 = 1.0f;
            const float a0 = 0.005f;
            const float aNan = std::numeric_limits<float>::quiet_NaN();
            std::memcpy(visibleItem.bytes + kGrassRenderItemFadeAlphaOffset, &a1, sizeof(a1));
            std::memcpy(fadedItem.bytes + kGrassRenderItemFadeAlphaOffset, &a0, sizeof(a0));
            std::memcpy(nanAlphaItem.bytes + kGrassRenderItemFadeAlphaOffset, &aNan, sizeof(aNan));
        }

        RetailVisibilityNode visHead{};
        RetailVisibilityNode visNode{};
        visHead.next = &visNode;
        visHead.prev = &visNode;
        visNode.prev = &visHead;
        visNode.next = &visHead;
        visNode.value = &localPlayer;
        const RetailVisibilityList visibleList{&visHead, 1u};

        RetailVisibilityNode enemyOnlyHead{};
        RetailVisibilityNode enemyOnlyNode{};
        enemyOnlyHead.next = &enemyOnlyNode;
        enemyOnlyHead.prev = &enemyOnlyNode;
        enemyOnlyNode.prev = &enemyOnlyHead;
        enemyOnlyNode.next = &enemyOnlyHead;
        enemyOnlyNode.value = &enemyPlayer;
        const RetailVisibilityList enemyOnlyList{&enemyOnlyHead, 1u};

        const RetailVisibilityList corruptList{nullptr, 1u};

        auto makeUnit = [&](FakeObj& o, uint32_t classId, uint32_t typeId, float x, float y, float z,
                            uint8_t visibleFlag, const RetailVisibilityList& vlist, const void* itemPtr) {
            std::memset(o.bytes, 0, sizeof(o.bytes));
            std::memcpy(o.bytes + kGrassObjClassIdOffset, &classId, sizeof(classId));
            std::memcpy(o.bytes + kGrassObjTypeIdOffset, &typeId, sizeof(typeId));
            std::memcpy(o.bytes + kGrassObjPosXOffset, &x, sizeof(x));
            std::memcpy(o.bytes + kGrassObjPosYOffset, &y, sizeof(y));
            std::memcpy(o.bytes + kGrassObjPosZOffset, &z, sizeof(z));
            const float scale = 1.0f;
            std::memcpy(o.bytes + kGrassObjScaleOffset, &scale, sizeof(scale));
            std::memcpy(o.bytes + kGrassObjRenderItemOffset, &itemPtr, sizeof(itemPtr));
            o.bytes[kGrassObjActiveFlagOffset] = 1u;
            o.bytes[kGrassObjVisibleFlagOffset] = visibleFlag;
            std::memcpy(o.bytes + kGrassObjVisibilityListOffset, &vlist, sizeof(vlist));
            if (typeId == kGrassUnitTypeInfantry) {
                const int32_t moving = 1;
                std::memcpy(o.bytes + kGrassCharMovingStateOffset, &moving, sizeof(moving));
            }
        };

        FakeRotor rotor{};
        {
            const float maxRpm = 100.0f;
            const float curSpeed = 125.0f;
            std::memcpy(rotor.bytes + kGrassRotorMaxRpmOffset, &maxRpm, sizeof(maxRpm));
            std::memcpy(rotor.bytes + kGrassRotorCurrentSpeedOffset, &curSpeed, sizeof(curSpeed));
        }

        FakeObj visHummer{}, hidFlagHummer{}, hidListHummer{}, hidCorruptHummer{}, hidNullItemHummer{},
                hidFadeHummer{}, hidNanFadeHummer{}, hidHeli{};
        makeUnit(visHummer,         kGrassVehClassHummer, kGrassUnitTypeVehicle, 10.0f, 10.0f, 1.0f, 1u, visibleList,   &visibleItem);
        makeUnit(hidFlagHummer,     kGrassVehClassHummer, kGrassUnitTypeVehicle, 20.0f, 20.0f, 1.0f, 0u, visibleList,   &visibleItem);
        makeUnit(hidListHummer,     kGrassVehClassHummer, kGrassUnitTypeVehicle, 30.0f, 30.0f, 1.0f, 1u, enemyOnlyList, &visibleItem);
        makeUnit(hidCorruptHummer,  kGrassVehClassHummer, kGrassUnitTypeVehicle, 40.0f, 40.0f, 1.0f, 1u, corruptList,   &visibleItem);
        makeUnit(hidNullItemHummer, kGrassVehClassHummer, kGrassUnitTypeVehicle, 50.0f, 50.0f, 1.0f, 1u, visibleList,   nullptr);
        makeUnit(hidFadeHummer,     kGrassVehClassHummer, kGrassUnitTypeVehicle, 60.0f, 60.0f, 1.0f, 1u, visibleList,   &fadedItem);
        makeUnit(hidNanFadeHummer,  kGrassVehClassHummer, kGrassUnitTypeVehicle, 70.0f, 70.0f, 1.0f, 1u, visibleList,   &nanAlphaItem);
        makeUnit(hidHeli,           kGrassVehClassHindHeli, kGrassUnitTypeVehicle, 80.0f, 80.0f, 1.0f, 1u, enemyOnlyList, &visibleItem);
        {
            const FakeRotor* rp = &rotor;
            std::memcpy(hidHeli.bytes + kGrassHeliMainRotorOffset, &rp, sizeof(rp));
        }

        FakeObj visInf{}, hidFlagInf{}, hidListInf{}, hidFadeInf{};
        makeUnit(visInf,     0xBBCu, kGrassUnitTypeInfantry, 15.0f, 25.0f, 1.0f, 1u, visibleList,   &visibleItem);
        makeUnit(hidFlagInf, 0xBBCu, kGrassUnitTypeInfantry, 25.0f, 35.0f, 1.0f, 0u, visibleList,   &visibleItem);
        makeUnit(hidListInf, 0xBBCu, kGrassUnitTypeInfantry, 35.0f, 45.0f, 1.0f, 1u, enemyOnlyList, &visibleItem);
        makeUnit(hidFadeInf, 0xBBCu, kGrassUnitTypeInfantry, 45.0f, 55.0f, 1.0f, 1u, visibleList,   &fadedItem);

        std::vector<const void*> vehPtrs = {
            &hidFlagHummer, &hidListHummer, &hidCorruptHummer,
            &hidNullItemHummer, &hidFadeHummer, &hidNanFadeHummer,
            &hidHeli, &visHummer,
        };
        std::vector<const void*> infPtrs = {
            &hidFlagInf, &hidListInf, &hidFadeInf, &visInf,
        };

        FakeObjLib objLib{};
        {
            const uintptr_t vb = reinterpret_cast<uintptr_t>(vehPtrs.data());
            const uintptr_t ve = reinterpret_cast<uintptr_t>(vehPtrs.data() + vehPtrs.size());
            std::memcpy(objLib.bytes + kGrassObjLibVehicleVecBeginOffset, &vb, sizeof(vb));
            std::memcpy(objLib.bytes + kGrassObjLibVehicleVecEndOffset, &ve, sizeof(ve));
        }
        RetailVisibilityNode infHead{};
        std::vector<RetailVisibilityNode> infNodes(infPtrs.size());
        infHead.next = &infHead;
        infHead.prev = &infHead;
        RetailVisibilityNode* prev = &infHead;
        for (size_t i = 0u; i < infPtrs.size(); ++i) {
            infNodes[i].value = infPtrs[i];
            infNodes[i].prev = prev;
            infNodes[i].next = &infHead;
            prev->next = &infNodes[i];
            infHead.prev = &infNodes[i];
            prev = &infNodes[i];
        }
        const RetailVisibilityList infList{&infHead, static_cast<uint32_t>(infPtrs.size())};
        std::memcpy(objLib.bytes + kGrassObjLibInfantryListOffset, &infList, sizeof(infList));

        // Only visHummer (2 Push points) + visInf (1 Rustle point) = 3 benders.
        BwDx7GrassBender benders[16]{};
        const uint32_t count = CollectGrassBenders(&objLib, &playerLib, benders, 16u);
        EXPECT(count == 3u);
        if (count == 3u) {
            EXPECT(benders[0].flags == dx7_bridge::kGrassBenderFlagPush);
            EXPECT(std::fabs(benders[0].pos[0] - 10.0f) < 1e-4f);
            EXPECT(benders[1].flags == dx7_bridge::kGrassBenderFlagPush);
            EXPECT(std::fabs(benders[1].pos[0] - 10.0f) < 1e-4f);
            EXPECT(benders[2].flags == dx7_bridge::kGrassBenderFlagRustle);
            EXPECT(std::fabs(benders[2].pos[0] - 15.0f) < 1e-4f);
            EXPECT(std::fabs(benders[2].pos[1] - 25.0f) < 1e-4f);
        }

        // Fail-closed when playerLibrary has 0 local players or 2 local players.
        const uint32_t zero = 0u;
        const uint32_t one = 1u;
        std::memcpy(localPlayer.bytes + kPlayerIsLocalFlagOffset, &zero, sizeof(zero));
        EXPECT(CollectGrassBenders(&objLib, &playerLib, benders, 16u) == 0u);
        std::memcpy(localPlayer.bytes + kPlayerIsLocalFlagOffset, &one, sizeof(one));
        std::memcpy(enemyPlayer.bytes + kPlayerIsLocalFlagOffset, &one, sizeof(one));
        EXPECT(CollectGrassBenders(&objLib, &playerLib, benders, 16u) == 0u);
        std::memcpy(enemyPlayer.bytes + kPlayerIsLocalFlagOffset, &zero, sizeof(zero));
    }

    // 4. ddraw_proxy: bw_dx7_get_abi_version stays pure while bw_dx7_* bridge exports trigger EnsureDx7Initialized.
    {
        wchar_t exePath[MAX_PATH]{};
        const DWORD pathLen = GetModuleFileNameW(nullptr, exePath, MAX_PATH);
        if (pathLen > 0u && pathLen < MAX_PATH) {
            const std::filesystem::path srcDdraw = std::filesystem::path(exePath).parent_path() / L"ddraw.dll";
            if (std::filesystem::exists(srcDdraw)) {
                const auto tempDir = MakeUniqueTempDir(L"b2_ddraw_init");
                const auto tmpDdraw = tempDir / L"ddraw.dll";
                const auto tmpLog = tempDir / L"soa_bw_dx7.log";
                std::error_code copyEc;
                std::filesystem::copy_file(srcDdraw, tmpDdraw, std::filesystem::copy_options::overwrite_existing, copyEc);
                EXPECT(!copyEc);
                if (!copyEc) {
                    HMODULE mod = LoadLibraryW(tmpDdraw.c_str());
                    EXPECT(mod != nullptr);
                    if (mod) {
                        using GetAbiFn = uint32_t(WINAPI*)();
                        using IsCsmActiveFn = uint32_t(WINAPI*)();
                        const auto getAbi = reinterpret_cast<GetAbiFn>(
                            GetProcAddress(mod, dx7_bridge::kExportGetAbiVersion));
                        const auto isCsmActive = reinterpret_cast<IsCsmActiveFn>(
                            GetProcAddress(mod, dx7_bridge::kExportIsCsmActive));
                        EXPECT(getAbi != nullptr);
                        EXPECT(isCsmActive != nullptr);
                        if (getAbi && isCsmActive) {
                            EXPECT(getAbi() == dx7_bridge::kBwDx7BridgeAbiVersion);
                            // Pure ABI version check must NOT initialize DX7 runtime or create soa_bw_dx7.log.
                            EXPECT(!std::filesystem::exists(tmpLog));

                            // Calling a bridge export before DirectDrawCreate must trigger EnsureDx7Initialized().
                            EXPECT(isCsmActive() == 0u);
                            EXPECT(std::filesystem::exists(tmpLog));
                        }
                        FreeLibrary(mod);
                    }
                    if (std::filesystem::exists(tmpLog)) {
                        const std::string logText = ReadTextFile(tmpLog);
                        EXPECT(logText.find("ddraw.dll) initialized") != std::string::npos);
                    }
                }
                std::error_code rmEc;
                std::filesystem::remove_all(tempDir, rmEc);
            }
        }
    }
}

void TestAuditC3VfxPendingFlash() {
    using namespace bw::dx7_bridge;

    struct FlashMock {
        uint32_t vfxActive = 1u;
        uint32_t submitRet = 1u;
        std::vector<BwDx7VfxEvent> events;
    };
    static FlashMock s_flash;
    s_flash = FlashMock{};

    struct FlashFns {
        static HMODULE Query() noexcept {
            return reinterpret_cast<HMODULE>(static_cast<uintptr_t>(0x69C3u));
        }
        static uint32_t WINAPI IsActive() { return s_flash.vfxActive; }
        static uint32_t WINAPI SubmitEvt(const BwDx7VfxEvent* evt) {
            if (evt) {
                s_flash.events.push_back(*evt);
            }
            return s_flash.submitRet;
        }
        static bw::Dx7BridgeDispatch Resolve(HMODULE) noexcept {
            bw::Dx7BridgeDispatch d{};
            d.isVfxActive = &IsActive;
            d.submitVfxEvent = &SubmitEvt;
            return d;
        }
    };

    bw::ClearVfxBridgeRuntimeCaches();
    bw::RenderPassBridgeClient client(&FlashFns::Query, &FlashFns::Resolve);
    bw::ScopedSceneMode missionScope(client, SceneMode::Mission);

    // 1. Opaque unmapped weaponPtr must flush cleanly within TTL without dereferencing weaponPtr.
    {
        s_flash.events.clear();
        const void* opaqueUnmapped = reinterpret_cast<const void*>(static_cast<uintptr_t>(0x00001234u));
        const float pos[3] = {11.0f, 22.0f, 3.5f};
        EXPECT(bw::EnqueueValidatedWeaponFlashVfxAt(opaqueUnmapped, pos, 10000u));
        bw::FlushPendingWeaponFlashVfxEventsAt(client, 10050u);
        EXPECT(s_flash.events.size() == 1u);
        if (s_flash.events.size() == 1u) {
            EXPECT(s_flash.events[0].classIdHash == HashVfxClassIdAscii("weaponflash", 11u));
            EXPECT(std::fabs(s_flash.events[0].origin[0] - 11.0f) < 1e-4f);
            EXPECT(std::fabs(s_flash.events[0].origin[1] - 22.0f) < 1e-4f);
            EXPECT(std::fabs(s_flash.events[0].origin[2] - 3.5f) < 1e-4f);
        }
    }

    // 2. Synchronous FoW check at queue time + VirtualFree before flush:
    //    weapon memory is freed/unmapped before flush, yet flush must still submit without deref.
    {
        s_flash.events.clear();
        alignas(16) uint8_t localPlayer[0x60]{};
        const uint32_t isLocalOne = 1u;
        std::memcpy(localPlayer + bw::kPlayerIsLocalFlagOffset, &isLocalOne, sizeof(isLocalOne));
        const void* playerPtrs[1] = {localPlayer};
        alignas(16) uint8_t playerLib[0x40]{};
        const void* cachedLocal = localPlayer;
        const uintptr_t pBegin = reinterpret_cast<uintptr_t>(&playerPtrs[0]);
        const uintptr_t pEnd = reinterpret_cast<uintptr_t>(&playerPtrs[1]);
        std::memcpy(playerLib + bw::kPlayerLibraryCachedLocalOffset, &cachedLocal, sizeof(cachedLocal));
        std::memcpy(playerLib + bw::kPlayerLibraryVecBeginOffset, &pBegin, sizeof(pBegin));
        std::memcpy(playerLib + bw::kPlayerLibraryVecEndOffset, &pEnd, sizeof(pEnd));

        bw::RetailVisibilityNode sentinel{};
        bw::RetailVisibilityNode entry{};
        sentinel.next = &entry;
        sentinel.prev = &entry;
        sentinel.value = nullptr;
        entry.next = &sentinel;
        entry.prev = &sentinel;
        entry.value = localPlayer;
        bw::RetailVisibilityList visLocal{};
        visLocal.head = &sentinel;
        visLocal.size = 1u;

        alignas(16) uint8_t renderItem[0xA0]{};
        const float alphaFull = 1.0f;
        std::memcpy(renderItem + bw::kVfxRenderItemFadeAlphaOffset, &alphaFull, sizeof(alphaFull));

        alignas(16) uint8_t charOwner[0x400]{};
        const uint32_t charType = bw::kVfxBasicObjClassTypeChar;
        const void* itemPtr = renderItem;
        std::memcpy(charOwner + bw::kVfxBasicObjClassTypeOffset, &charType, sizeof(charType));
        std::memcpy(charOwner + bw::kVfxBasicObjRenderItemOffset, &itemPtr, sizeof(itemPtr));
        charOwner[bw::kVfxBasicObjActiveFlagOffset] = 1u;
        charOwner[bw::kVfxBasicObjVisibleFlagOffset] = 0u; // hidden in FoW first
        std::memcpy(charOwner + bw::kVfxBasicObjVisibilityListOffset, &visLocal, sizeof(visLocal));

        void* weaponPage = VirtualAlloc(nullptr, 4096u, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
        EXPECT(weaponPage != nullptr);
        if (weaponPage) {
            const void* ownerPtr = charOwner;
            std::memcpy(static_cast<uint8_t*>(weaponPage) + bw::kVfxWeaponOwnerOffset, &ownerPtr, sizeof(ownerPtr));
            const float pos[3] = {42.0f, -18.0f, 2.25f};

            // Hidden shooter must be rejected synchronously at queue time.
            EXPECT(!bw::QueueWeaponFlashVfxWithPlayerLibraryAt(weaponPage, playerLib, pos, 20000u));

            // Make shooter visible, queue synchronously, then unmap weaponPage before flushing.
            charOwner[bw::kVfxBasicObjVisibleFlagOffset] = 1u;
            EXPECT(bw::QueueWeaponFlashVfxWithPlayerLibraryAt(weaponPage, playerLib, pos, 20000u));
            EXPECT(VirtualFree(weaponPage, 0u, MEM_RELEASE) != 0);

            // Flush at exact live upper edge (TTL - 1 ms) must succeed without touching freed memory.
            bw::FlushPendingWeaponFlashVfxEventsAt(client, 20000u + bw::kVfxWeaponFlashTtlMs - 1u);
            EXPECT(s_flash.events.size() == 1u);
            if (s_flash.events.size() == 1u) {
                EXPECT(std::fabs(s_flash.events[0].origin[0] - 42.0f) < 1e-4f);
                EXPECT(std::fabs(s_flash.events[0].origin[1] - (-18.0f)) < 1e-4f);
                EXPECT(std::fabs(s_flash.events[0].origin[2] - 2.25f) < 1e-4f);
            }
        }
    }

    // 3. TTL expiry: exact boundary (110 ms), long stall/minimize resume, backwards clock, and mixed batch.
    {
        const void* wA = reinterpret_cast<const void*>(static_cast<uintptr_t>(0x00002001u));
        const void* wB = reinterpret_cast<const void*>(static_cast<uintptr_t>(0x00002002u));
        const float posA[3] = {1.0f, 2.0f, 3.0f};
        const float posB[3] = {7.0f, 8.0f, 9.0f};

        // Exact TTL boundary (>= 110 ms) expires.
        s_flash.events.clear();
        EXPECT(bw::EnqueueValidatedWeaponFlashVfxAt(wA, posA, 30000u));
        bw::FlushPendingWeaponFlashVfxEventsAt(client, 30000u + bw::kVfxWeaponFlashTtlMs);
        EXPECT(s_flash.events.empty());

        // Long stall / minimized resume (5000 ms later) must not burst stale flashes.
        s_flash.events.clear();
        EXPECT(bw::EnqueueValidatedWeaponFlashVfxAt(wA, posA, 40000u));
        bw::FlushPendingWeaponFlashVfxEventsAt(client, 45000u);
        EXPECT(s_flash.events.empty());

        // Backwards timestamp fails closed without underflow.
        s_flash.events.clear();
        EXPECT(bw::EnqueueValidatedWeaponFlashVfxAt(wA, posA, 50000u));
        bw::FlushPendingWeaponFlashVfxEventsAt(client, 49999u);
        EXPECT(s_flash.events.empty());

        // Mixed batch: stale flash A (age 120 ms) dropped, fresh flash B (age 40 ms) submitted.
        s_flash.events.clear();
        EXPECT(bw::EnqueueValidatedWeaponFlashVfxAt(wA, posA, 60000u));
        EXPECT(bw::EnqueueValidatedWeaponFlashVfxAt(wB, posB, 60080u));
        bw::FlushPendingWeaponFlashVfxEventsAt(client, 60120u);
        EXPECT(s_flash.events.size() == 1u);
        if (s_flash.events.size() == 1u) {
            EXPECT(std::fabs(s_flash.events[0].origin[0] - 7.0f) < 1e-4f);
            EXPECT(std::fabs(s_flash.events[0].origin[1] - 8.0f) < 1e-4f);
            EXPECT(std::fabs(s_flash.events[0].origin[2] - 9.0f) < 1e-4f);
        }

        // Inactive VFX drains queue without submitting and never replays on later activation.
        s_flash.events.clear();
        s_flash.vfxActive = 0u;
        EXPECT(bw::EnqueueValidatedWeaponFlashVfxAt(wA, posA, 70000u));
        bw::FlushPendingWeaponFlashVfxEventsAt(client, 70010u);
        EXPECT(s_flash.events.empty());
        s_flash.vfxActive = 1u;
        bw::FlushPendingWeaponFlashVfxEventsAt(client, 70020u);
        EXPECT(s_flash.events.empty());
    }

    bw::ClearVfxBridgeRuntimeCaches();
}

} // namespace

int main() {
    TestAoBScanner();
    TestConfigParser();
    TestWindowFocusLogic();
    TestDdrawFrameLogic();
    TestSkipIntroLogic();
    TestMissingSoundsLogic();
    TestMission5bVoiceLogic();
    TestCameraLogic();
    TestInputGuardLogic();
    TestModernControlsLogic();
    TestActivePauseLogic();
    TestActivePauseOverlayLogic();
    TestGameStateSinglePlayerGuard();
    TestPathfindingRouterLogic();
    TestSmartAStarCore();
    TestSmartAStarRouterIntegration();
    TestMoveScriptCoopCore();
    TestPathfindingMoveScriptHooks();
    TestRenderPassPatchLogic();
    TestDynamicLightsHarvestersLogic();
    TestLootHighlightLogic();
    TestGrassBridgeLogic();
    TestStage6PbrBridgeAndConfig();
    TestStage56BlastCutoutLogic();
#ifdef BW_ENABLE_CAPTURE_AB
    TestCaptureDevLogic();
#endif
    TestLodPatchLogic();
    TestWidescreenCoreLogic();
    TestWidescreenUiLogic();
    TestWidescreenLayoutLogic();
    TestBuildClassifier();
    TestLiveLogHelpersAndHook();
    TestStage8CharKeyHashAndBinaryLoaders();
    TestStage8CharPoseEvaluatorAndSockets();
    TestStage8SkinnedCharHooksAndHelpers();
    TestFontAtlasAndSoundVolumeLogic();
    TestStage9VfxBridgeLogic();
    TestAchievementsSystemLogic();
    TestBatchRuntimeSafety();
    TestBatchHooksFowSehLauncher();
    TestAuditC3VfxPendingFlash();
    TestOfflinePeAoBVerification();

    if (g_failures > 0) {
        std::fprintf(stderr, "%d test(s) failed.\n", g_failures);
        return 1;
    }
    std::printf("All bw_common tests passed.\n");
    return 0;
}
