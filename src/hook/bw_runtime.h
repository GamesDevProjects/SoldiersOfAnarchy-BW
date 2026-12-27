#pragma once

#include "common/bw_config.h"
#include "hook/bw_build_info.h"

namespace bw {

// Callback invoked when the tracked active CY2KMission pointer changes
// (e.g. mission start, mission switch, or mission cleanup/destruction).
using MissionLifecycleCallback = void (*)(void* previousMission, void* currentMission);

// Shared active-mission tracker (reused by REQ-8 camera QoL and REQ-9 active pause).
// Installs lightweight MinHook observers on Mission::Tick, MissionCleanup, and MissionDestructor.
bool NeedsMissionTracker(const Config& cfg);
bool InstallMissionTracker();
void UninstallMissionTracker();

// Returns true only when WidescreenHud is enabled and WidescreenCore installed cleanly,
// preventing partial widescreen UI/layout activation if core initialization fails.
bool ShouldInstallWidescreenDependents(const Config& cfg, bool coreInstalled);

// Returns the currently active CY2KMission* (or nullptr outside a mission / after teardown).
void* GetActiveMission();

// Pure state-transition helpers (also exposed for unit tests).
void TrackMissionTick(void* mission);
void TrackMissionEnded(void* mission);
void ResetTrackedMission();

// Registers/unregisters a mission lifecycle change listener.
bool RegisterMissionLifecycleCallback(MissionLifecycleCallback callback);
void UnregisterMissionLifecycleCallback(MissionLifecycleCallback callback);

class Runtime {
public:
    // Called synchronously on the main thread right before WinMainCRTStartup finishes
    // (after the OS loader lock is released).
    static void Initialize();

    // Called during DLL_PROCESS_DETACH.
    static void Shutdown();

    static const Config& GetConfig();
    static const BuildInfo& GetBuildInfo();
};

} // namespace bw
