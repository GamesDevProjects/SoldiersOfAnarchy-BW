#pragma once

#include "common/bw_config.h"
#include "common/bw_dx7_bridge_abi.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <optional>
#include <unordered_map>
#include <vector>

namespace bw {

// Verified CY2KMission / CY2KKIMission constants (identical in RU & EN v1.1.2.178).
inline constexpr uint32_t kPauseBreakCommandId = 0x0Du;
inline constexpr size_t kMissionSelectorUiOffset = 0x24C;
inline constexpr size_t kMissionKiMissionOffset = 0x250;
inline constexpr size_t kKiMissionPartialPauseOffset = 0x11;

// Verified read-only pause route visualization offsets (identical in RU & EN v1.1.2.178).
inline constexpr size_t kPauseSelectorUiListOffset = 0x24;       // RetailVisibilityList {head +0x24, size +0x28}
inline constexpr size_t kPauseObjLibTickListOffset = 0x98;       // RetailVisibilityList {head +0x98, size +0x9C}
inline constexpr size_t kPauseUnitTypeIdOffset = 0x08;           // 0 = infantry, 4 = vehicle, 13 = special/heli
inline constexpr size_t kPauseUnitDeadFlagOffset = 0x50;         // 0 = alive
inline constexpr size_t kPauseUnitPosXOffset = 0x54;
inline constexpr size_t kPauseUnitPosYOffset = 0x58;
inline constexpr size_t kPauseUnitPosZOffset = 0x5C;
inline constexpr size_t kPauseUnitActiveFlagOffset = 0xB4;       // != 0 = active
inline constexpr size_t kPauseUnitOwnerPlayerOffset = 0x198;     // Player*
inline constexpr size_t kPauseUnitPathPtrOffset = 0x2C8;         // UnitPath*
inline constexpr size_t kPauseUnitPathBeginOffset = 0x04;        // Segment* begin
inline constexpr size_t kPauseUnitPathEndOffset = 0x08;          // Segment* end
inline constexpr size_t kPauseUnitPathCurrentOffset = 0x0C;      // Segment* current
inline constexpr size_t kPauseUnitPathSegmentStride = 0x2C;      // sizeof(Segment)
inline constexpr size_t kPauseSegEndXOffset = 0x18;
inline constexpr size_t kPauseSegEndYOffset = 0x1C;

inline constexpr size_t kPauseWorldHmWidthOffset = 0x18;         // uint32_t (W + 1)
inline constexpr size_t kPauseWorldHmHeightOffset = 0x1C;        // uint32_t (H + 1)
inline constexpr size_t kPauseWorldHmDataOffset = 0x20;          // int16_t* (height = raw / 256.0f)
inline constexpr size_t kPauseWorldWalkWidthOffset = 0x24;       // uint32_t fine walk grid W
inline constexpr size_t kPauseWorldWalkHeightOffset = 0x28;      // uint32_t fine walk grid H

inline constexpr size_t kPauseRouterActiveJobOffset = 0xA0;      // Job*
inline constexpr size_t kPauseJobEndXOffset = 0x20;              // int32_t
inline constexpr size_t kPauseJobEndYOffset = 0x24;              // int32_t
inline constexpr size_t kPauseJobOrigTargetXOffset = 0x2C;       // int32_t
inline constexpr size_t kPauseJobOrigTargetYOffset = 0x30;       // int32_t
inline constexpr size_t kPauseJobWaypointsBeginOffset = 0xC4;    // Waypoint*
inline constexpr size_t kPauseJobWaypointsEndOffset = 0xC8;      // Waypoint*

inline constexpr uint32_t kPauseUnitTypeInfantry = 0u;
inline constexpr uint32_t kPauseUnitTypeVehicle = 4u;
inline constexpr uint32_t kPauseUnitTypeSpecial = 13u;
inline constexpr float kPauseOverlayTerrainLift = 0.24f;
inline constexpr uint32_t kPauseFailedMarkerDurationMs = 1800u;
inline constexpr uint32_t kPauseFailedMarkerHoldMs = 900u;

enum class PauseCommandDecision {
    ForwardToStock,
    ToggledOn,
    ToggledOff,
};

struct PauseSpMpTargets {
    uintptr_t networkGlobalPtrAddr = 0; // Address of g_network pointer slot (void**)
    uintptr_t isMultiplayerAddr = 0;    // Virtual address of Network::IsMultiplayer
};

struct MissionTimerPauseTargets {
    uintptr_t isPartialPausedAddr = 0; // Virtual address of Mission::IsPartialPaused
    uintptr_t timerReturnAddr = 0;     // MISSION_TIMER_PARTIAL_PAUSE + 0x0B
};

// Decodes a 5-byte x86 E8 rel32 CALL instruction target.
std::optional<uintptr_t> DecodeRel32CallTarget(
    const uint8_t* callInstrBytes,
    size_t availableBytes,
    uintptr_t callInstrVa
);

// Decodes a 6-byte x86 "mov ecx, dword ptr [imm32]" (8B 0D <imm32>) operand address.
std::optional<uintptr_t> DecodeMovEcxIndirectGlobal(
    const uint8_t* instrBytes,
    size_t availableBytes
);

// Resolves g_network global pointer slot (+0x0A) and Network::IsMultiplayer (+0x0E)
// dynamically from PAUSE_SP_MP_BRANCH machine code bytes.
std::optional<PauseSpMpTargets> ResolvePauseSpMpTargets(
    const uint8_t* branchBytes,
    size_t availableBytes,
    uintptr_t branchVa
);

// Resolves Mission::IsPartialPaused dynamically from the E8 rel32 call at
// MISSION_TIMER_PARTIAL_PAUSE + 0x06 and computes the expected return address (+0x0B).
std::optional<MissionTimerPauseTargets> ResolveMissionTimerPauseTargets(
    const uint8_t* timerSiteBytes,
    size_t availableBytes,
    uintptr_t timerSiteVa
);

// Pure predicate: Mission::IsPartialPaused should report true for our active pause
// ONLY when called by CMissionTimerPanel (MISSION_TIMER_PARTIAL_PAUSE + 0x0B).
bool ShouldFreezePartialPauseQuery(
    bool activePauseEngaged,
    uintptr_t returnAddress,
    uintptr_t expectedTimerReturnAddress
);

// Pure helper: Landscape::Tick receives dt=0 while active paused (keeping CRouter::Tick alive).
uint32_t EffectiveLandscapeDeltaMs(uint32_t dt, bool activePauseEngaged);

// Returns true iff Tactical Active Pause is currently engaged for the active SP mission.
// Safe to call when ActivePause=0 (returns false immediately).
bool IsActivePauseEngaged() noexcept;

// Notifies ActivePause of a retail OnMissionStartFinal event (owned by patch_grass_bridge
// so kMissionStartFinal is always hooked once with zero double-hook when ActivePause=1).
// Safe no-op when ActivePause=0.
void NotifyActivePauseMissionStartFinal(void* mission) noexcept;

// Thread-safe state machine owning single-player active pause state for a single mission.
class ActivePauseController {
public:
    // Evaluates a MissionCommandForward invocation. Only toggles when featureEnabled is true,
    // cmd == 0x0D, returnAddress == expectedSpPauseReturnAddress, !isMultiplayer, and mission != nullptr.
    // Always resets any active pause if isMultiplayer is true.
    PauseCommandDecision HandlePauseCommand(
        bool featureEnabled,
        uint32_t cmd,
        uintptr_t returnAddress,
        uintptr_t expectedSpPauseReturnAddress,
        bool isMultiplayer,
        void* mission
    );

    // Checks whether active pause is currently engaged for activeMission in single-player.
    // Automatically resets state on MP transition, null mission, or mission pointer mismatch.
    bool EvaluateEngaged(void* activeMission, bool isMultiplayer);

    // Unconditionally resets pause state (used on OnMissionStartFinal, MissionCleanup,
    // MissionDestructor, mission pointer change, MP transition, and uninstall).
    // Returns true if pause had been engaged before the reset.
    bool Reset();

    // Lifecycle convenience wrappers.
    bool OnMissionStartFinal(void* mission);
    bool OnMissionLifecycleChanged(void* previousMission, void* currentMission);

    bool IsPaused() const;
    void* PausedMission() const;

private:
    std::atomic<void*> pausedMission_{nullptr};
};

// RAII guard that temporarily sets *(uint8_t*)(kiMission + 0x11) = 1 only when
// active pause is engaged and stock partialPause is currently 0, restoring 0 on scope exit.
class ScopedKiMissionPartialPause {
public:
    ScopedKiMissionPartialPause(void* kiMission, bool engage) noexcept;
    ~ScopedKiMissionPartialPause() noexcept;

    ScopedKiMissionPartialPause(const ScopedKiMissionPartialPause&) = delete;
    ScopedKiMissionPartialPause& operator=(const ScopedKiMissionPartialPause&) = delete;

    bool Modified() const noexcept { return modified_; }

    // Returns the kiMission pointer currently overridden by an active guard on this thread.
    static void* ActiveGuardedKiMissionOnCurrentThread() noexcept;

private:
    void* kiMission_ = nullptr;
    void* previousThreadGuard_ = nullptr;
    bool modified_ = false;
};

// Pure helper: bilinearly samples retail int16_t terrain heightmap (raw / 256.0f) with
// strict bounds checks, returning fallbackZ when world or heightmap is unavailable.
float SamplePauseTerrainHeight(
    const void* world,
    float x,
    float y,
    float fallbackZ
) noexcept;

// Pure helper: checks retail playable-map bounds (matching 0x688900: [100, W-100] x [100, H-100]).
bool IsWithinPlayableMapBounds(const void* world, float x, float y) noexcept;

// Thread-safe passive tracker for move/stop orders issued WHILE tactical active pause is engaged
// (before Unit::Tick -> MoveScript::OnStart has run). Completely DLL-owned; never mutates retail memory.
class PausePendingOrderTracker {
public:
    struct Waypoint2D {
        float x = 0.0f;
        float y = 0.0f;
    };

    struct UnitOrderState {
        bool replaceExistingPath = false;
        std::vector<Waypoint2D> waypoints;
    };

    void RecordMoveTo(const void* unit, float x, float y, bool stacking);
    void RecordStop(const void* unit, bool stacking);
    std::unordered_map<const void*, UnitOrderState> Snapshot() const;
    void Clear();

private:
    mutable std::mutex mutex_;
    std::unordered_map<const void*, UnitOrderState> orders_;
};

// Pure read-only collector reading local-player units' active UnitPath routes, pending
// pause-issued move waypoints, and selected unit membership (zero mutation of retail memory).
// Appends world-space segments & destination markers into outSegments / outMarkers (clearing them first).
void CollectPauseOverlayRoutes(
    const void* mission,
    const void* objectLibrary,
    const void* playerLibrary,
    const void* world,
    std::vector<BwDx7PauseSegment>& outSegments,
    std::vector<BwDx7PauseMarker>& outMarkers,
    const PausePendingOrderTracker* pendingOrders = nullptr,
    bool includeSegments = true
);

// Thread-safe short-lived tracker for failed CRouter::DeliverPath clicks during active pause
// so players immediately see a fading red X on unreachable clicks without mutating MoveScript.
class FailedPauseClickTracker {
public:
    void RecordFailure(float worldX, float worldY, float worldZ, uint64_t nowMs);
    void CollectActive(uint64_t nowMs, std::vector<BwDx7PauseMarker>& outMarkers);
    void Clear();

private:
    struct Entry {
        float pos[3]{};
        uint64_t createdMs = 0u;
    };

    std::mutex mutex_;
    std::vector<Entry> entries_;
};

// Installs REQ-9 single-player tactical active pause hooks when cfg.activePause is true.
// Reuses bw::GetActiveMission() and bw::RegisterMissionLifecycleCallback() without duplicating
// Mission::Tick, MissionCleanup, or MissionDestructor hooks.
bool InstallActivePausePatch(const Config& cfg);

// Resets active pause state, unregisters mission lifecycle observer, and removes all hooks.
void UninstallActivePausePatch();

} // namespace bw
