#include "hook/bw_runtime.h"

#include "common/bw_aob.h"
#include "common/bw_logger.h"
#include "common/bw_signatures.h"
#include "hook/bw_input_guard.h"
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

#include <MinHook.h>
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

namespace bw {

namespace {

using MissionTickFn = void(__thiscall*)(void* mission, uint32_t dt);
using MissionVoidFn = void(__thiscall*)(void* mission);

std::atomic<bool> g_initialized{false};
Config g_config{};
BuildInfo g_buildInfo{};

std::atomic<bool> g_missionTrackerInstalled{false};
std::atomic<void*> g_activeMission{nullptr};

void* g_missionTickTarget = nullptr;
void* g_missionCleanupTarget = nullptr;
void* g_missionDestructorTarget = nullptr;

std::atomic<MissionTickFn> g_origMissionTick{nullptr};
std::atomic<MissionVoidFn> g_origMissionCleanup{nullptr};
std::atomic<MissionVoidFn> g_origMissionDestructor{nullptr};

std::mutex g_missionCallbacksMutex;
std::vector<MissionLifecycleCallback> g_missionCallbacks;

void NotifyMissionLifecycle(void* previousMission, void* currentMission) {
    std::vector<MissionLifecycleCallback> snapshot;
    {
        std::lock_guard<std::mutex> lock(g_missionCallbacksMutex);
        snapshot = g_missionCallbacks;
    }
    for (MissionLifecycleCallback cb : snapshot) {
        if (cb) {
            cb(previousMission, currentMission);
        }
    }
}

void __fastcall HookedMissionTick(void* mission, void* /*edx*/, uint32_t dt) {
    TrackMissionTick(mission);
#ifdef BW_ENABLE_CAPTURE_AB
    TickCaptureDev(mission);
#endif
    MissionTickFn orig = g_origMissionTick.load(std::memory_order_acquire);
    if (orig) {
        orig(mission, dt);
    }
}

void __fastcall HookedMissionCleanup(void* mission, void* /*edx*/) {
    TrackMissionEnded(mission);
    MissionVoidFn orig = g_origMissionCleanup.load(std::memory_order_acquire);
    if (orig) {
        orig(mission);
    }
}

void __fastcall HookedMissionDestructor(void* mission, void* /*edx*/) {
    TrackMissionEnded(mission);
    MissionVoidFn orig = g_origMissionDestructor.load(std::memory_order_acquire);
    if (orig) {
        orig(mission);
    }
}

std::wstring GetExecutableDirectory() {
    wchar_t path[MAX_PATH]{};
    const DWORD len = GetModuleFileNameW(nullptr, path, MAX_PATH);
    if (len == 0 || len >= MAX_PATH) return L".";
    std::wstring s(path, len);
    const auto slash = s.find_last_of(L"\\/");
    return (slash != std::wstring::npos) ? s.substr(0, slash) : L".";
}

} // namespace

void* GetActiveMission() {
    return g_activeMission.load(std::memory_order_acquire);
}

void TrackMissionTick(void* mission) {
    if (!mission) {
        return;
    }
    void* const prev = g_activeMission.load(std::memory_order_acquire);
    if (prev == mission) {
        return;
    }
    g_activeMission.store(mission, std::memory_order_release);
    NotifyMissionLifecycle(prev, mission);
}

void TrackMissionEnded(void* mission) {
    if (!mission) {
        return;
    }
    void* expected = mission;
    if (g_activeMission.compare_exchange_strong(expected, nullptr, std::memory_order_acq_rel)) {
        NotifyMissionLifecycle(mission, nullptr);
    }
}

void ResetTrackedMission() {
    void* const prev = g_activeMission.exchange(nullptr, std::memory_order_acq_rel);
    if (prev != nullptr) {
        NotifyMissionLifecycle(prev, nullptr);
    }
}

bool RegisterMissionLifecycleCallback(MissionLifecycleCallback callback) {
    if (!callback) {
        return false;
    }
    std::lock_guard<std::mutex> lock(g_missionCallbacksMutex);
    if (std::find(g_missionCallbacks.begin(), g_missionCallbacks.end(), callback) != g_missionCallbacks.end()) {
        return true;
    }
    g_missionCallbacks.push_back(callback);
    return true;
}

void UnregisterMissionLifecycleCallback(MissionLifecycleCallback callback) {
    if (!callback) {
        return;
    }
    std::lock_guard<std::mutex> lock(g_missionCallbacksMutex);
    g_missionCallbacks.erase(
        std::remove(g_missionCallbacks.begin(), g_missionCallbacks.end(), callback),
        g_missionCallbacks.end()
    );
}

bool NeedsMissionTracker(const Config& cfg) {
    const bool cameraNeeds =
        cfg.cameraExpandLimits ||
        cfg.cameraFixZoomDrift ||
        (std::isfinite(cfg.cameraFastMultiplier) && cfg.cameraFastMultiplier > 1.0f);
    bool captureNeeds = false;
#ifdef BW_ENABLE_CAPTURE_AB
    captureNeeds = cfg.captureEnabled;
#endif
    return cameraNeeds ||
           cfg.activePause ||
           cfg.pathfinding.enabled ||
           cfg.graphics.dynamicLights ||
           cfg.controls.lootHighlight ||
           captureNeeds;
}

bool ShouldInstallWidescreenDependents(const Config& cfg, bool coreInstalled) {
    return cfg.widescreenHud && coreInstalled;
}

bool InstallMissionTracker() {
    bool expected = false;
    if (!g_missionTrackerInstalled.compare_exchange_strong(expected, true)) {
        return true;
    }

    void* const exeBase = GetModuleHandleW(nullptr);
    const auto tickAddr =
        ScanModuleSectionUnique(exeBase, sig::kMissionTick.section, sig::kMissionTick.pattern);
    const auto cleanupAddr =
        ScanModuleSectionUnique(exeBase, sig::kMissionCleanup.section, sig::kMissionCleanup.pattern);
    const auto dtorAddr =
        ScanModuleSectionUnique(exeBase, sig::kMissionDestructor.section, sig::kMissionDestructor.pattern);

    if (!tickAddr || !cleanupAddr || !dtorAddr) {
        BW_LOG_WARN(
            "MissionTracker: failed to resolve required signatures (TICK=%d, CLEANUP=%d, DTOR=%d).",
            tickAddr.has_value() ? 1 : 0,
            cleanupAddr.has_value() ? 1 : 0,
            dtorAddr.has_value() ? 1 : 0
        );
        g_missionTrackerInstalled.store(false, std::memory_order_release);
        return false;
    }

    auto installOne = [](uintptr_t addr, void* detour, void*& targetSlot, auto& origAtomic, const char* label) -> bool {
        void* const target = reinterpret_cast<void*>(addr);
        void* orig = nullptr;
        const MH_STATUS createSt = MH_CreateHook(target, detour, &orig);
        if (createSt != MH_OK) {
            BW_LOG_ERROR("MissionTracker: MH_CreateHook(%s) failed: %d", label, static_cast<int>(createSt));
            return false;
        }
        targetSlot = target;
        using FnType = decltype(origAtomic.load());
        origAtomic.store(reinterpret_cast<FnType>(orig), std::memory_order_release);

        const MH_STATUS enableSt = MH_EnableHook(target);
        if (enableSt != MH_OK) {
            BW_LOG_ERROR("MissionTracker: MH_EnableHook(%s) failed: %d", label, static_cast<int>(enableSt));
            return false;
        }
        return true;
    };

    if (!installOne(*tickAddr, reinterpret_cast<void*>(&HookedMissionTick), g_missionTickTarget, g_origMissionTick, "Mission::Tick") ||
        !installOne(*cleanupAddr, reinterpret_cast<void*>(&HookedMissionCleanup), g_missionCleanupTarget, g_origMissionCleanup, "MissionCleanup") ||
        !installOne(*dtorAddr, reinterpret_cast<void*>(&HookedMissionDestructor), g_missionDestructorTarget, g_origMissionDestructor, "MissionDestructor")) {
        UninstallMissionTracker();
        return false;
    }

    BW_LOG_INFO(
        "MissionTracker: hooks installed (Tick=0x%08X, Cleanup=0x%08X, Dtor=0x%08X).",
        static_cast<unsigned>(*tickAddr),
        static_cast<unsigned>(*cleanupAddr),
        static_cast<unsigned>(*dtorAddr)
    );
    return true;
}

void UninstallMissionTracker() {
    if (!g_missionTrackerInstalled.exchange(false)) {
        return;
    }

    auto removeOne = [](void*& targetSlot, auto& origAtomic) {
        if (targetSlot) {
            MH_DisableHook(targetSlot);
            MH_RemoveHook(targetSlot);
            targetSlot = nullptr;
        }
        origAtomic.store(nullptr, std::memory_order_release);
    };

    removeOne(g_missionDestructorTarget, g_origMissionDestructor);
    removeOne(g_missionCleanupTarget, g_origMissionCleanup);
    removeOne(g_missionTickTarget, g_origMissionTick);
    ResetTrackedMission();
}

void Runtime::Initialize() {
    bool expected = false;
    if (!g_initialized.compare_exchange_strong(expected, true)) {
        return;
    }

    // Check host executable build BEFORE opening/truncating soa_bw.log or creating soa_bw.ini,
    // so unrecognized x86 processes exit cleanly with zero filesystem side effects.
    g_buildInfo = DetectCurrentBuild();
    if (g_buildInfo.build == GameBuild::Unknown) {
        g_initialized.store(false, std::memory_order_release);
        return;
    }

    const std::wstring exeDir = GetExecutableDirectory();
    Logger::Init(exeDir + L"\\soa_bw.log");
    g_config = LoadConfig(exeDir + L"\\soa_bw.ini");

    BW_LOG_INFO("Soldiers of Anarchy: Basov Works v1.0.0 initialized");
    BW_LOG_INFO(
        "Detected build: %s (ImageBase=0x%08X, EntryRVA=0x%08X, ImageSize=0x%08X, TimeStamp=0x%08X)",
        BuildName(g_buildInfo.build),
        static_cast<unsigned>(g_buildInfo.imageBase),
        g_buildInfo.entryPointRva,
        g_buildInfo.imageSize,
        g_buildInfo.timeDateStamp
    );

    if (!g_config.enabled) {
        BW_LOG_INFO("Disabled via soa_bw.ini ([General] Enabled=0); no hooks installed.");
        return;
    }

    const MH_STATUS mh = MH_Initialize();
    if (mh != MH_OK) {
        BW_LOG_ERROR("MH_Initialize failed: %d", static_cast<int>(mh));
        return;
    }

    if (NeedsMissionTracker(g_config)) {
        InstallMissionTracker();
    }
    InstallLiveLogPatch(g_config);
    SyncRegistryDisplayResolution(g_config);
    InstallWindowFocusPatch(g_config);
    InstallDdrawFramePatch(g_config);
    InstallSkipIntroPatch(g_config);
    InstallMissingSoundsPatch(g_config);
    InstallSoundVolumePatch(g_config);
    InstallMission5bVoicePatch(g_config);
    InstallInputGuardPatch(g_config);
    InstallModernControlsPatch(g_config);
    InstallCameraPatch(g_config);
    InstallActivePausePatch(g_config);
    InstallRenderPassPatch(g_config);
    InstallDynamicLightsPatch(g_config);
    InstallVfxBridgePatch(g_config);
    InstallLootHighlightPatch(g_config);
    InstallGrassBridgePatch(g_config);
    InstallBlastCutoutPatch(g_config);
    InstallAchievementsPatch(g_config);
    InstallPbrBridgePatch(g_config);
    InstallSkinnedCharPatch(g_config);
    InstallLodPatch(g_config);
    InstallPathfindingRouterPatch(g_config);
    InstallPathfindingMoveScriptPatch(g_config);
    InstallFontGlyphSpacingFix();
    const bool widescreenCoreInstalled = InstallWidescreenCorePatch(g_config);
    if (ShouldInstallWidescreenDependents(g_config, widescreenCoreInstalled)) {
        InstallWidescreenUiPatch(g_config);
        InstallWidescreenLayoutPatch(g_config);
    } else if (g_config.widescreenHud) {
        BW_LOG_WARN(
            "Runtime: skipping WidescreenUi and WidescreenLayout because WidescreenCore failed to install."
        );
    } else {
        BW_LOG_INFO(
            "Runtime: skipping WidescreenUi and WidescreenLayout because WidescreenHud=0."
        );
    }
    // MUST install strictly AFTER WidescreenCore/Ui/Layout so their AoB scans see intact
    // CUICaption prologues before FontAtlasFix installs MinHook detours on them.
    InstallFontAtlasFix();
#ifdef BW_ENABLE_CAPTURE_AB
    // MUST install strictly AFTER InstallWindowFocusPatch and InstallWidescreenCorePatch,
    // both of which AoB-scan sig::kMessageHandlerMinimize1 starting at 0x628520+0x00.
    InstallCaptureDevPatch(g_config);
#endif

    BW_LOG_INFO("MinHook ready; runtime patch modules active.");
}

void Runtime::Shutdown() {
    if (!g_initialized.exchange(false)) {
        return;
    }
#ifdef BW_ENABLE_CAPTURE_AB
    UninstallCaptureDevPatch();
#endif
    UninstallFontAtlasFix();
    UninstallWidescreenLayoutPatch();
    UninstallWidescreenUiPatch();
    UninstallWidescreenCorePatch();
    UninstallFontGlyphSpacingFix();
    UninstallPathfindingMoveScriptPatch();
    UninstallPathfindingRouterPatch();
    UninstallLodPatch();
    UninstallSkinnedCharPatch();
    UninstallPbrBridgePatch();
    const bool achievementsDrained = UninstallAchievementsPatch();
    UninstallBlastCutoutPatch();
    UninstallGrassBridgePatch();
    UninstallLootHighlightPatch();
    UninstallVfxBridgePatch();
    UninstallDynamicLightsPatch();
    UninstallRenderPassPatch();
    UninstallActivePausePatch();
    UninstallCameraPatch();
    UninstallModernControlsPatch();
    UninstallInputGuardPatch();
    UninstallMission5bVoicePatch();
    UninstallSoundVolumePatch();
    UninstallMissingSoundsPatch();
    UninstallSkipIntroPatch();
    UninstallDdrawFramePatch();
    UninstallWindowFocusPatch();
    UninstallLiveLogPatch();
    UninstallMissionTracker();
    MH_DisableHook(MH_ALL_HOOKS);
    if (achievementsDrained) {
        MH_Uninitialize();
    } else {
        BW_LOG_WARN("Skipping MH_Uninitialize() during shutdown because an achievement hook is still in flight.");
    }
    BW_LOG_INFO("Soldiers of Anarchy: Basov Works shutdown complete.");
    Logger::Shutdown();
}

const Config& Runtime::GetConfig() {
    return g_config;
}

const BuildInfo& Runtime::GetBuildInfo() {
    return g_buildInfo;
}

} // namespace bw
