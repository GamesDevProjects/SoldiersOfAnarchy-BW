#include "hook/patch_active_pause.h"

#include "common/bw_aob.h"
#include "common/bw_logger.h"
#include "common/bw_signatures.h"
#include "hook/bw_runtime.h"

#include <MinHook.h>
#include <intrin.h>
#include <windows.h>

#include <atomic>
#include <cstring>
#include <limits>

#pragma intrinsic(_ReturnAddress)

namespace bw {

namespace {

using MissionCommandForwardFn = void(__thiscall*)(void* mission, uint32_t cmd, uint32_t a1, uint32_t a2);
using MissionIsPartialPausedFn = bool(__thiscall*)(void* mission);
using NetworkIsMultiplayerFn = bool(__thiscall*)(void* network);
using KiMissionTickFn = void(__thiscall*)(void* kiMission, uint32_t dt);
using LandscapeTickFn = void(__thiscall*)(void* landscape, uint32_t dt);
using WeatherTickFn = void(__thiscall*)(void* weather, uint32_t dt);
using GlobalEffectsTickFn = void(__thiscall*)(void* effects, uint32_t dt);
using MissionStartFinalFn = void(__thiscall*)(void* mission);

thread_local void* t_activeGuardedKiMission = nullptr;

std::atomic<bool> g_installed{false};
std::atomic<bool> g_enabled{false};
ActivePauseController g_controller{};

std::atomic<uintptr_t> g_pauseSpReturnAddr{0};
std::atomic<uintptr_t> g_missionTimerPartialPauseReturnAddr{0};
std::atomic<void* const*> g_networkGlobalPtrSlot{nullptr};
std::atomic<NetworkIsMultiplayerFn> g_networkIsMultiplayer{nullptr};

void* g_missionCommandForwardTarget = nullptr;
void* g_missionIsPartialPausedTarget = nullptr;
void* g_kiMissionTickTarget = nullptr;
void* g_landscapeTickTarget = nullptr;
void* g_weatherTickTarget = nullptr;
void* g_globalEffectsTickTarget = nullptr;
void* g_missionStartFinalTarget = nullptr;

std::atomic<MissionCommandForwardFn> g_origMissionCommandForward{nullptr};
std::atomic<MissionIsPartialPausedFn> g_origMissionIsPartialPaused{nullptr};
std::atomic<KiMissionTickFn> g_origKiMissionTick{nullptr};
std::atomic<LandscapeTickFn> g_origLandscapeTick{nullptr};
std::atomic<WeatherTickFn> g_origWeatherTick{nullptr};
std::atomic<GlobalEffectsTickFn> g_origGlobalEffectsTick{nullptr};
std::atomic<MissionStartFinalFn> g_origMissionStartFinal{nullptr};

void* ReadMissionKiMission(const void* mission) {
    if (!mission) {
        return nullptr;
    }
    void* kiMission = nullptr;
    std::memcpy(
        &kiMission,
        static_cast<const uint8_t*>(mission) + kMissionKiMissionOffset,
        sizeof(kiMission)
    );
    return kiMission;
}

bool QueryIsMultiplayer() {
    void* const* const netSlot = g_networkGlobalPtrSlot.load(std::memory_order_acquire);
    NetworkIsMultiplayerFn isMpFn = g_networkIsMultiplayer.load(std::memory_order_acquire);
    if (!netSlot || !isMpFn) {
        return false;
    }
    void* const netObj = *netSlot;
    if (!netObj) {
        return false;
    }
    return isMpFn(netObj);
}

void* GetEngagedActiveMission() {
    if (!g_enabled.load(std::memory_order_acquire)) {
        return nullptr;
    }
    if (!g_controller.IsPaused()) {
        return nullptr;
    }
    void* const activeMission = GetActiveMission();
    const bool isMp = QueryIsMultiplayer();
    return g_controller.EvaluateEngaged(activeMission, isMp) ? activeMission : nullptr;
}

void OnMissionLifecycleChanged(void* previousMission, void* currentMission) {
    if (g_controller.OnMissionLifecycleChanged(previousMission, currentMission)) {
        BW_LOG_INFO(
            "ActivePause: reset on mission lifecycle change (prev=0x%08X, curr=0x%08X).",
            static_cast<unsigned>(reinterpret_cast<uintptr_t>(previousMission)),
            static_cast<unsigned>(reinterpret_cast<uintptr_t>(currentMission))
        );
    }
}

void __fastcall HookedMissionCommandForward(
    void* mission,
    void* /*edx*/,
    uint32_t cmd,
    uint32_t a1,
    uint32_t a2
) {
    const uintptr_t retAddr = reinterpret_cast<uintptr_t>(_ReturnAddress());
    const bool isMp = QueryIsMultiplayer();
    void* const activeMission = GetActiveMission();
    const PauseCommandDecision decision = g_controller.HandlePauseCommand(
        g_enabled.load(std::memory_order_acquire) && (activeMission == mission),
        cmd,
        retAddr,
        g_pauseSpReturnAddr.load(std::memory_order_acquire),
        isMp,
        mission
    );

    if (decision == PauseCommandDecision::ToggledOn) {
        BW_LOG_INFO(
            "ActivePause: engaged (mission=0x%08X).",
            static_cast<unsigned>(reinterpret_cast<uintptr_t>(mission))
        );
        return;
    }
    if (decision == PauseCommandDecision::ToggledOff) {
        BW_LOG_INFO(
            "ActivePause: resumed (mission=0x%08X).",
            static_cast<unsigned>(reinterpret_cast<uintptr_t>(mission))
        );
        return;
    }

    MissionCommandForwardFn orig = g_origMissionCommandForward.load(std::memory_order_acquire);
    if (orig) {
        orig(mission, cmd, a1, a2);
    }
}

bool __fastcall HookedMissionIsPartialPaused(void* mission, void* /*edx*/) {
    const uintptr_t retAddr = reinterpret_cast<uintptr_t>(_ReturnAddress());

    if (g_enabled.load(std::memory_order_acquire) && mission != nullptr) {
        void* const activeMission = GetEngagedActiveMission();
        const bool engaged = (activeMission != nullptr && mission == activeMission);
        if (ShouldFreezePartialPauseQuery(
                engaged,
                retAddr,
                g_missionTimerPartialPauseReturnAddr.load(std::memory_order_acquire))) {
            return true;
        }

        // Hide our temporary KIMission::Tick +0x11 override from any non-timer caller
        // (such as KIPlayerLibrary::Tick) that queries Mission::IsPartialPaused mid-tick.
        void* const guardedKiMission = ScopedKiMissionPartialPause::ActiveGuardedKiMissionOnCurrentThread();
        if (guardedKiMission != nullptr && ReadMissionKiMission(mission) == guardedKiMission) {
            return false;
        }
    }

    MissionIsPartialPausedFn orig = g_origMissionIsPartialPaused.load(std::memory_order_acquire);
    if (!orig) {
        return false;
    }
    return orig(mission);
}

void __fastcall HookedKiMissionTick(void* kiMission, void* /*edx*/, uint32_t dt) {
    void* const activeMission = GetEngagedActiveMission();
    const bool shouldPause =
        (activeMission != nullptr && kiMission != nullptr &&
         ReadMissionKiMission(activeMission) == kiMission);

    ScopedKiMissionPartialPause guard(kiMission, shouldPause);
    KiMissionTickFn orig = g_origKiMissionTick.load(std::memory_order_acquire);
    if (orig) {
        orig(kiMission, dt);
    }
}

void __fastcall HookedLandscapeTick(void* landscape, void* /*edx*/, uint32_t dt) {
    const uint32_t effectiveDt =
        EffectiveLandscapeDeltaMs(dt, GetEngagedActiveMission() != nullptr);
    LandscapeTickFn orig = g_origLandscapeTick.load(std::memory_order_acquire);
    if (orig) {
        orig(landscape, effectiveDt);
    }
}

void __fastcall HookedWeatherTick(void* weather, void* /*edx*/, uint32_t dt) {
    if (GetEngagedActiveMission() != nullptr) {
        return;
    }
    WeatherTickFn orig = g_origWeatherTick.load(std::memory_order_acquire);
    if (orig) {
        orig(weather, dt);
    }
}

void __fastcall HookedGlobalEffectsTick(void* effects, void* /*edx*/, uint32_t dt) {
    if (GetEngagedActiveMission() != nullptr) {
        return;
    }
    GlobalEffectsTickFn orig = g_origGlobalEffectsTick.load(std::memory_order_acquire);
    if (orig) {
        orig(effects, dt);
    }
}

void __fastcall HookedOnMissionStartFinal(void* mission, void* /*edx*/) {
    if (g_controller.OnMissionStartFinal(mission)) {
        BW_LOG_INFO(
            "ActivePause: reset on OnMissionStartFinal (mission=0x%08X).",
            static_cast<unsigned>(reinterpret_cast<uintptr_t>(mission))
        );
    }
    MissionStartFinalFn orig = g_origMissionStartFinal.load(std::memory_order_acquire);
    if (orig) {
        orig(mission);
    }
}

} // namespace

std::optional<uintptr_t> DecodeRel32CallTarget(
    const uint8_t* callInstrBytes,
    size_t availableBytes,
    uintptr_t callInstrVa
) {
    if (!callInstrBytes || availableBytes < 5 || callInstrBytes[0] != 0xE8) {
        return std::nullopt;
    }

    int32_t rel32 = 0;
    std::memcpy(&rel32, callInstrBytes + 1, sizeof(rel32));

    const int64_t nextVa = static_cast<int64_t>(callInstrVa) + 5;
    const int64_t target = nextVa + static_cast<int64_t>(rel32);
    if (target <= 0 || target > static_cast<int64_t>(std::numeric_limits<uint32_t>::max())) {
        return std::nullopt;
    }
    return static_cast<uintptr_t>(target);
}

std::optional<uintptr_t> DecodeMovEcxIndirectGlobal(
    const uint8_t* instrBytes,
    size_t availableBytes
) {
    if (!instrBytes || availableBytes < 6) {
        return std::nullopt;
    }
    if (instrBytes[0] != 0x8B || instrBytes[1] != 0x0D) {
        return std::nullopt;
    }

    uint32_t addr = 0;
    std::memcpy(&addr, instrBytes + 2, sizeof(addr));
    if (addr == 0) {
        return std::nullopt;
    }
    return static_cast<uintptr_t>(addr);
}

std::optional<PauseSpMpTargets> ResolvePauseSpMpTargets(
    const uint8_t* branchBytes,
    size_t availableBytes,
    uintptr_t branchVa
) {
    if (!branchBytes || availableBytes < sig::kPauseSpMpIsMultiplayerNextOffset) {
        return std::nullopt;
    }

    const auto netGlobal = DecodeMovEcxIndirectGlobal(
        branchBytes + sig::kPauseSpMpNetworkMovOffset,
        availableBytes - sig::kPauseSpMpNetworkMovOffset
    );
    const auto isMultiplayer = DecodeRel32CallTarget(
        branchBytes + sig::kPauseSpMpIsMultiplayerCallOffset,
        availableBytes - sig::kPauseSpMpIsMultiplayerCallOffset,
        branchVa + sig::kPauseSpMpIsMultiplayerCallOffset
    );
    if (!netGlobal || !isMultiplayer) {
        return std::nullopt;
    }

    return PauseSpMpTargets{*netGlobal, *isMultiplayer};
}

std::optional<MissionTimerPauseTargets> ResolveMissionTimerPauseTargets(
    const uint8_t* timerSiteBytes,
    size_t availableBytes,
    uintptr_t timerSiteVa
) {
    if (!timerSiteBytes || availableBytes < sig::kMissionTimerPartialPauseReturnOffset) {
        return std::nullopt;
    }

    const auto isPartialPaused = DecodeRel32CallTarget(
        timerSiteBytes + sig::kMissionTimerPartialPauseCallOffset,
        availableBytes - sig::kMissionTimerPartialPauseCallOffset,
        timerSiteVa + sig::kMissionTimerPartialPauseCallOffset
    );
    if (!isPartialPaused) {
        return std::nullopt;
    }

    const uintptr_t timerReturnVa = timerSiteVa + sig::kMissionTimerPartialPauseReturnOffset;
    return MissionTimerPauseTargets{*isPartialPaused, timerReturnVa};
}

bool ShouldFreezePartialPauseQuery(
    bool activePauseEngaged,
    uintptr_t returnAddress,
    uintptr_t expectedTimerReturnAddress
) {
    if (!activePauseEngaged || expectedTimerReturnAddress == 0) {
        return false;
    }
    return returnAddress == expectedTimerReturnAddress;
}

uint32_t EffectiveLandscapeDeltaMs(uint32_t dt, bool activePauseEngaged) {
    return activePauseEngaged ? 0u : dt;
}

PauseCommandDecision ActivePauseController::HandlePauseCommand(
    bool featureEnabled,
    uint32_t cmd,
    uintptr_t returnAddress,
    uintptr_t expectedSpPauseReturnAddress,
    bool isMultiplayer,
    void* mission
) {
    if (isMultiplayer) {
        Reset();
        return PauseCommandDecision::ForwardToStock;
    }

    if (!featureEnabled ||
        cmd != kPauseBreakCommandId ||
        expectedSpPauseReturnAddress == 0 ||
        returnAddress != expectedSpPauseReturnAddress ||
        mission == nullptr) {
        return PauseCommandDecision::ForwardToStock;
    }

    void* expected = mission;
    if (pausedMission_.compare_exchange_strong(expected, nullptr, std::memory_order_acq_rel)) {
        return PauseCommandDecision::ToggledOff;
    }

    pausedMission_.store(mission, std::memory_order_release);
    return PauseCommandDecision::ToggledOn;
}

bool ActivePauseController::EvaluateEngaged(void* activeMission, bool isMultiplayer) {
    void* pm = pausedMission_.load(std::memory_order_acquire);
    if (pm == nullptr) {
        return false;
    }

    if (isMultiplayer || activeMission == nullptr || activeMission != pm) {
        pausedMission_.compare_exchange_strong(pm, nullptr, std::memory_order_acq_rel);
        return false;
    }

    return true;
}

bool ActivePauseController::Reset() {
    return pausedMission_.exchange(nullptr, std::memory_order_acq_rel) != nullptr;
}

bool ActivePauseController::OnMissionStartFinal(void* /*mission*/) {
    return Reset();
}

bool ActivePauseController::OnMissionLifecycleChanged(void* /*previousMission*/, void* /*currentMission*/) {
    return Reset();
}

bool ActivePauseController::IsPaused() const {
    return pausedMission_.load(std::memory_order_acquire) != nullptr;
}

void* ActivePauseController::PausedMission() const {
    return pausedMission_.load(std::memory_order_acquire);
}

ScopedKiMissionPartialPause::ScopedKiMissionPartialPause(void* kiMission, bool engage) noexcept
    : kiMission_(kiMission), previousThreadGuard_(t_activeGuardedKiMission) {
    if (!engage || !kiMission_) {
        return;
    }
    auto* const flag = static_cast<uint8_t*>(kiMission_) + kKiMissionPartialPauseOffset;
    if (*flag == 0) {
        *flag = 1;
        modified_ = true;
        t_activeGuardedKiMission = kiMission_;
    }
}

ScopedKiMissionPartialPause::~ScopedKiMissionPartialPause() noexcept {
    if (modified_ && kiMission_) {
        auto* const flag = static_cast<uint8_t*>(kiMission_) + kKiMissionPartialPauseOffset;
        *flag = 0;
    }
    t_activeGuardedKiMission = previousThreadGuard_;
}

void* ScopedKiMissionPartialPause::ActiveGuardedKiMissionOnCurrentThread() noexcept {
    return t_activeGuardedKiMission;
}

bool InstallActivePausePatch(const Config& cfg) {
    if (!cfg.activePause) {
        BW_LOG_INFO("ActivePause: disabled via soa_bw.ini ([QoL] ActivePause=0).");
        return false;
    }

    bool expected = false;
    if (!g_installed.compare_exchange_strong(expected, true)) {
        return true;
    }

    void* const exeBase = GetModuleHandleW(nullptr);
    const auto pauseSpCallBlockAddr = ScanModuleSectionUnique(
        exeBase, sig::kPauseSpCallBlock.section, sig::kPauseSpCallBlock.pattern);
    const auto pauseSpMpBranchAddr = ScanModuleSectionUnique(
        exeBase, sig::kPauseSpMpBranch.section, sig::kPauseSpMpBranch.pattern);
    const auto missionCommandForwardAddr = ScanModuleSectionUnique(
        exeBase, sig::kMissionCommandForward.section, sig::kMissionCommandForward.pattern);
    const auto missionTimerPartialPauseAddr = ScanModuleSectionUnique(
        exeBase, sig::kMissionTimerPartialPause.section, sig::kMissionTimerPartialPause.pattern);
    const auto kiMissionTickAddr = ScanModuleSectionUnique(
        exeBase, sig::kKiMissionTick.section, sig::kKiMissionTick.pattern);
    const auto landscapeTickAddr = ScanModuleSectionUnique(
        exeBase, sig::kLandscapeTick.section, sig::kLandscapeTick.pattern);
    const auto weatherTickAddr = ScanModuleSectionUnique(
        exeBase, sig::kWeatherTick.section, sig::kWeatherTick.pattern);
    const auto globalEffectsTickAddr = ScanModuleSectionUnique(
        exeBase, sig::kGlobalEffectsTick.section, sig::kGlobalEffectsTick.pattern);
    const auto missionStartFinalAddr = ScanModuleSectionUnique(
        exeBase, sig::kMissionStartFinal.section, sig::kMissionStartFinal.pattern);

    if (!pauseSpCallBlockAddr || !pauseSpMpBranchAddr || !missionCommandForwardAddr ||
        !missionTimerPartialPauseAddr || !kiMissionTickAddr || !landscapeTickAddr ||
        !weatherTickAddr || !globalEffectsTickAddr || !missionStartFinalAddr) {
        BW_LOG_WARN(
            "ActivePause: failed to resolve required signatures (SP_CALL=%d, SP_MP=%d, CMD_FWD=%d, TIMER=%d, KI=%d, LAND=%d, WTH=%d, GFX=%d, START=%d).",
            pauseSpCallBlockAddr.has_value() ? 1 : 0,
            pauseSpMpBranchAddr.has_value() ? 1 : 0,
            missionCommandForwardAddr.has_value() ? 1 : 0,
            missionTimerPartialPauseAddr.has_value() ? 1 : 0,
            kiMissionTickAddr.has_value() ? 1 : 0,
            landscapeTickAddr.has_value() ? 1 : 0,
            weatherTickAddr.has_value() ? 1 : 0,
            globalEffectsTickAddr.has_value() ? 1 : 0,
            missionStartFinalAddr.has_value() ? 1 : 0
        );
        g_installed.store(false, std::memory_order_release);
        return false;
    }

    // Dynamically decode g_network + Network::IsMultiplayer from PAUSE_SP_MP_BRANCH,
    // and Mission::IsPartialPaused from MISSION_TIMER_PARTIAL_PAUSE + 0x06.
    const auto spMpTargets = ResolvePauseSpMpTargets(
        reinterpret_cast<const uint8_t*>(*pauseSpMpBranchAddr),
        sig::kPauseSpMpIsMultiplayerNextOffset,
        *pauseSpMpBranchAddr
    );
    const auto timerTargets = ResolveMissionTimerPauseTargets(
        reinterpret_cast<const uint8_t*>(*missionTimerPartialPauseAddr),
        sig::kMissionTimerPartialPauseReturnOffset,
        *missionTimerPartialPauseAddr
    );
    const auto decodedSpForwardTarget = DecodeRel32CallTarget(
        reinterpret_cast<const uint8_t*>(*pauseSpCallBlockAddr + sig::kPauseSpCallOffset),
        5,
        *pauseSpCallBlockAddr + sig::kPauseSpCallOffset
    );

    if (!spMpTargets || !timerTargets || !decodedSpForwardTarget ||
        *decodedSpForwardTarget != *missionCommandForwardAddr ||
        *pauseSpCallBlockAddr != *pauseSpMpBranchAddr + sig::kPauseSpMpSpBlockOffset) {
        BW_LOG_WARN(
            "ActivePause: dynamic operand verification failed (spMp=%d, timer=%d, fwdMatch=%d, blockAlign=%d).",
            spMpTargets.has_value() ? 1 : 0,
            timerTargets.has_value() ? 1 : 0,
            (decodedSpForwardTarget && *decodedSpForwardTarget == *missionCommandForwardAddr) ? 1 : 0,
            (*pauseSpCallBlockAddr == *pauseSpMpBranchAddr + sig::kPauseSpMpSpBlockOffset) ? 1 : 0
        );
        g_installed.store(false, std::memory_order_release);
        return false;
    }

    g_controller.Reset();
    g_enabled.store(true, std::memory_order_release);
    g_pauseSpReturnAddr.store(*pauseSpCallBlockAddr + sig::kPauseSpReturnOffset, std::memory_order_release);
    g_missionTimerPartialPauseReturnAddr.store(timerTargets->timerReturnAddr, std::memory_order_release);
    g_networkGlobalPtrSlot.store(
        reinterpret_cast<void* const*>(spMpTargets->networkGlobalPtrAddr),
        std::memory_order_release
    );
    g_networkIsMultiplayer.store(
        reinterpret_cast<NetworkIsMultiplayerFn>(spMpTargets->isMultiplayerAddr),
        std::memory_order_release
    );

    RegisterMissionLifecycleCallback(&OnMissionLifecycleChanged);

    auto installOne = [](uintptr_t addr, void* detour, void*& targetSlot, auto& origAtomic, const char* label) -> bool {
        void* const target = reinterpret_cast<void*>(addr);
        void* orig = nullptr;
        const MH_STATUS createSt = MH_CreateHook(target, detour, &orig);
        if (createSt != MH_OK) {
            BW_LOG_ERROR("ActivePause: MH_CreateHook(%s) failed: %d", label, static_cast<int>(createSt));
            return false;
        }
        targetSlot = target;
        using FnType = decltype(origAtomic.load());
        origAtomic.store(reinterpret_cast<FnType>(orig), std::memory_order_release);

        const MH_STATUS enableSt = MH_EnableHook(target);
        if (enableSt != MH_OK) {
            BW_LOG_ERROR("ActivePause: MH_EnableHook(%s) failed: %d", label, static_cast<int>(enableSt));
            return false;
        }
        return true;
    };

    if (!installOne(*missionCommandForwardAddr, reinterpret_cast<void*>(&HookedMissionCommandForward),
                    g_missionCommandForwardTarget, g_origMissionCommandForward, "MissionCommandForward") ||
        !installOne(timerTargets->isPartialPausedAddr, reinterpret_cast<void*>(&HookedMissionIsPartialPaused),
                    g_missionIsPartialPausedTarget, g_origMissionIsPartialPaused, "Mission::IsPartialPaused") ||
        !installOne(*kiMissionTickAddr, reinterpret_cast<void*>(&HookedKiMissionTick),
                    g_kiMissionTickTarget, g_origKiMissionTick, "KIMission::Tick") ||
        !installOne(*landscapeTickAddr, reinterpret_cast<void*>(&HookedLandscapeTick),
                    g_landscapeTickTarget, g_origLandscapeTick, "Landscape::Tick") ||
        !installOne(*weatherTickAddr, reinterpret_cast<void*>(&HookedWeatherTick),
                    g_weatherTickTarget, g_origWeatherTick, "Weather::Tick") ||
        !installOne(*globalEffectsTickAddr, reinterpret_cast<void*>(&HookedGlobalEffectsTick),
                    g_globalEffectsTickTarget, g_origGlobalEffectsTick, "GlobalEffects::Tick") ||
        !installOne(*missionStartFinalAddr, reinterpret_cast<void*>(&HookedOnMissionStartFinal),
                    g_missionStartFinalTarget, g_origMissionStartFinal, "OnMissionStartFinal")) {
        UninstallActivePausePatch();
        return false;
    }

    BW_LOG_INFO(
        "ActivePause: hooks installed (CmdFwd=0x%08X, SpRet=0x%08X, IsMP=0x%08X, gNet=0x%08X, IsPP=0x%08X, TimerRet=0x%08X).",
        static_cast<unsigned>(*missionCommandForwardAddr),
        static_cast<unsigned>(*pauseSpCallBlockAddr + sig::kPauseSpReturnOffset),
        static_cast<unsigned>(spMpTargets->isMultiplayerAddr),
        static_cast<unsigned>(spMpTargets->networkGlobalPtrAddr),
        static_cast<unsigned>(timerTargets->isPartialPausedAddr),
        static_cast<unsigned>(timerTargets->timerReturnAddr)
    );
    return true;
}

void UninstallActivePausePatch() {
    if (!g_installed.exchange(false)) {
        return;
    }

    g_enabled.store(false, std::memory_order_release);
    g_controller.Reset();

    auto removeOne = [](void*& targetSlot, auto& origAtomic) {
        if (targetSlot) {
            MH_DisableHook(targetSlot);
            MH_RemoveHook(targetSlot);
            targetSlot = nullptr;
        }
        origAtomic.store(nullptr, std::memory_order_release);
    };

    removeOne(g_missionStartFinalTarget, g_origMissionStartFinal);
    removeOne(g_globalEffectsTickTarget, g_origGlobalEffectsTick);
    removeOne(g_weatherTickTarget, g_origWeatherTick);
    removeOne(g_landscapeTickTarget, g_origLandscapeTick);
    removeOne(g_kiMissionTickTarget, g_origKiMissionTick);
    removeOne(g_missionIsPartialPausedTarget, g_origMissionIsPartialPaused);
    removeOne(g_missionCommandForwardTarget, g_origMissionCommandForward);

    UnregisterMissionLifecycleCallback(&OnMissionLifecycleChanged);

    g_pauseSpReturnAddr.store(0, std::memory_order_release);
    g_missionTimerPartialPauseReturnAddr.store(0, std::memory_order_release);
    g_networkGlobalPtrSlot.store(nullptr, std::memory_order_release);
    g_networkIsMultiplayer.store(nullptr, std::memory_order_release);
}

} // namespace bw
