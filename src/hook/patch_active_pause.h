#pragma once

#include "common/bw_config.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <optional>

namespace bw {

// Verified CY2KMission / CY2KKIMission constants (identical in RU & EN v1.1.2.178).
inline constexpr uint32_t kPauseBreakCommandId = 0x0Du;
inline constexpr size_t kMissionKiMissionOffset = 0x250;
inline constexpr size_t kKiMissionPartialPauseOffset = 0x11;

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

// Installs REQ-9 single-player tactical active pause hooks when cfg.activePause is true.
// Reuses bw::GetActiveMission() and bw::RegisterMissionLifecycleCallback() without duplicating
// Mission::Tick, MissionCleanup, or MissionDestructor hooks.
bool InstallActivePausePatch(const Config& cfg);

// Resets active pause state, unregisters mission lifecycle observer, and removes all hooks.
void UninstallActivePausePatch();

} // namespace bw
