#include "hook/patch_active_pause.h"

#include "common/bw_aob.h"
#include "common/bw_logger.h"
#include "common/bw_signatures.h"
#include "hook/bw_build_info.h"
#include "hook/bw_game_state.h"
#include "hook/bw_input_guard.h"
#include "hook/bw_runtime.h"
#include "hook/patch_loot_highlight.h"
#include "hook/patch_render_pass.h"

#include <MinHook.h>
#include <intrin.h>
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <limits>
#include <unordered_set>

#pragma intrinsic(_ReturnAddress)

namespace bw {

namespace {

using MissionCommandForwardFn = void(__thiscall*)(void* mission, uint32_t cmd, uint32_t a1, uint32_t a2);
using MissionIsPartialPausedFn = bool(__thiscall*)(void* mission);
using KiMissionTickFn = void(__thiscall*)(void* kiMission, uint32_t dt);
using LandscapeTickFn = void(__thiscall*)(void* landscape, uint32_t dt);
using WeatherTickFn = void(__thiscall*)(void* weather, uint32_t dt);
using GlobalEffectsTickFn = void(__thiscall*)(void* effects, uint32_t dt);
using MissionStartFinalFn = void(__thiscall*)(void* mission);
using CRouterDeliverPathFn = void(__thiscall*)(void* router);
using CommandoMoveToFn = void(__thiscall*)(
    void* unit,
    float x,
    float y,
    uint32_t moveMode,
    uint32_t a3,
    uint32_t source,
    uint32_t stacking
);
using CommandoStopMoveFn = void(__thiscall*)(void* unit, uint32_t source, uint32_t stacking);

thread_local void* t_activeGuardedKiMission = nullptr;

std::atomic<bool> g_installed{false};
std::atomic<bool> g_enabled{false};
std::atomic<bool> g_showRoutes{false};
ActivePauseController g_controller{};
FailedPauseClickTracker g_failedClickTracker{};
PausePendingOrderTracker g_pendingOrderTracker{};

std::atomic<uintptr_t> g_pauseSpReturnAddr{0};
std::atomic<uintptr_t> g_missionTimerPartialPauseReturnAddr{0};
std::atomic<uintptr_t> g_objectLibrarySlotAddr{0};
std::atomic<uintptr_t> g_playerLibrarySlotAddr{0};
std::atomic<void*> g_lastLandscapeWorld{nullptr};
std::atomic<uint32_t> g_bannerLanguage{dx7_bridge::kPauseBannerLangEn};

void* g_missionCommandForwardTarget = nullptr;
void* g_missionIsPartialPausedTarget = nullptr;
void* g_kiMissionTickTarget = nullptr;
void* g_landscapeTickTarget = nullptr;
void* g_weatherTickTarget = nullptr;
void* g_globalEffectsTickTarget = nullptr;
void* g_missionStartFinalTarget = nullptr;
void* g_routerDeliverPathTarget = nullptr;
void* g_commandoMoveToTarget = nullptr;
void* g_commandoStopMoveTarget = nullptr;

std::atomic<MissionCommandForwardFn> g_origMissionCommandForward{nullptr};
std::atomic<MissionIsPartialPausedFn> g_origMissionIsPartialPaused{nullptr};
std::atomic<KiMissionTickFn> g_origKiMissionTick{nullptr};
std::atomic<LandscapeTickFn> g_origLandscapeTick{nullptr};
std::atomic<WeatherTickFn> g_origWeatherTick{nullptr};
std::atomic<GlobalEffectsTickFn> g_origGlobalEffectsTick{nullptr};
std::atomic<MissionStartFinalFn> g_origMissionStartFinal{nullptr};
std::atomic<CRouterDeliverPathFn> g_origRouterDeliverPath{nullptr};
std::atomic<CommandoMoveToFn> g_origCommandoMoveTo{nullptr};
std::atomic<CommandoStopMoveFn> g_origCommandoStopMove{nullptr};

template <typename T>
T ReadPod(const void* base, size_t offset) noexcept {
    T value{};
    std::memcpy(&value, static_cast<const uint8_t*>(base) + offset, sizeof(T));
    return value;
}

uint64_t QueryMonotonicMs() noexcept {
    return GetTickCount64();
}

void PushPauseBannerState(bool active) noexcept {
    BwDx7PauseBannerState state{};
    state.active = active ? 1u : 0u;
    state.language = g_bannerLanguage.load(std::memory_order_acquire);
    GetRenderPassBridgeClient().SetPauseBanner(&state);
}

void ClearPauseVisuals() noexcept {
    g_failedClickTracker.Clear();
    g_pendingOrderTracker.Clear();
    PushPauseBannerState(false);
    GetRenderPassBridgeClient().SubmitPauseOverlay(nullptr, 0u, nullptr, 0u);
}

bool SafeIsLocalPlayerUnit(const void* unit) noexcept {
    if (!unit) {
        return false;
    }
    __try {
        const void* const owner = ReadPod<const void*>(unit, kPauseUnitOwnerPlayerOffset);
        if (!owner) {
            return false;
        }
        return ReadPod<uint32_t>(owner, kPlayerIsLocalFlagOffset) == 1u;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool SafeCheckPlayableMapBounds(const void* world, float x, float y) noexcept {
    __try {
        return IsWithinPlayableMapBounds(world, x, y);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return true;
    }
}

// SEH-isolated read-only collector guarding against transient teardown pointers in retail globals.
void SafeCollectPauseOverlayFromSlots(
    const void* mission,
    uintptr_t objectLibrarySlotAddr,
    uintptr_t playerLibrarySlotAddr,
    const void* world,
    bool includeSegments,
    std::vector<BwDx7PauseSegment>& outSegments,
    std::vector<BwDx7PauseMarker>& outMarkers
) noexcept {
    outSegments.clear();
    outMarkers.clear();
    if (!mission || objectLibrarySlotAddr == 0u || playerLibrarySlotAddr == 0u) {
        return;
    }
    __try {
        const void* const objectLibrary = *reinterpret_cast<const void* const*>(objectLibrarySlotAddr);
        const void* const playerLibrary = *reinterpret_cast<const void* const*>(playerLibrarySlotAddr);
        if (!objectLibrary || !playerLibrary) {
            return;
        }
        CollectPauseOverlayRoutes(
            mission,
            objectLibrary,
            playerLibrary,
            world,
            outSegments,
            outMarkers,
            &g_pendingOrderTracker,
            includeSegments
        );
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        outSegments.clear();
        outMarkers.clear();
    }
}

void SafeInspectDeliveredPathForFailure(void* router) noexcept {
    if (!router) {
        return;
    }
    bool failed = false;
    float targetX = 0.0f;
    float targetY = 0.0f;
    float targetZ = 0.0f;

    __try {
        const void* const job = ReadPod<const void*>(router, kPauseRouterActiveJobOffset);
        if (!job) {
            return;
        }
        const uintptr_t wpBegin = ReadPod<uintptr_t>(job, kPauseJobWaypointsBeginOffset);
        const uintptr_t wpEnd = ReadPod<uintptr_t>(job, kPauseJobWaypointsEndOffset);
        if (wpBegin != 0u && wpEnd > wpBegin) {
            return; // Path succeeded.
        }
        int32_t tx = ReadPod<int32_t>(job, kPauseJobOrigTargetXOffset);
        int32_t ty = ReadPod<int32_t>(job, kPauseJobOrigTargetYOffset);
        if (tx <= 0 && ty <= 0) {
            tx = ReadPod<int32_t>(job, kPauseJobEndXOffset);
            ty = ReadPod<int32_t>(job, kPauseJobEndYOffset);
        }
        if (tx < 0 || ty < 0) {
            return;
        }
        targetX = static_cast<float>(tx) + 0.5f;
        targetY = static_cast<float>(ty) + 0.5f;
        const void* const world = g_lastLandscapeWorld.load(std::memory_order_acquire);
        targetZ = SamplePauseTerrainHeight(world, targetX, targetY, 0.0f) + kPauseOverlayTerrainLift;
        failed = true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        failed = false;
    }

    if (failed) {
        g_failedClickTracker.RecordFailure(targetX, targetY, targetZ, QueryMonotonicMs());
    }
}

void* GetEngagedActiveMission();

void OnPreWorldEndPause(dx7_bridge::SceneMode mode) noexcept {
    RenderPassBridgeClient& bridge = GetRenderPassBridgeClient();

    if (!g_installed.load(std::memory_order_acquire) || mode != dx7_bridge::SceneMode::Mission) {
        PushPauseBannerState(false);
        bridge.SubmitPauseOverlay(nullptr, 0u, nullptr, 0u);
        return;
    }

    void* const engagedMission = GetEngagedActiveMission();
    if (!engagedMission) {
        PushPauseBannerState(false);
        bridge.SubmitPauseOverlay(nullptr, 0u, nullptr, 0u);
        return;
    }

    const bool modalOpen = IsMissionModalUiOpen(engagedMission);
    PushPauseBannerState(!modalOpen);

    try {
        std::vector<BwDx7PauseSegment> segments;
        std::vector<BwDx7PauseMarker> markers;

        const uintptr_t objSlot = g_objectLibrarySlotAddr.load(std::memory_order_acquire);
        const uintptr_t playerSlot = g_playerLibrarySlotAddr.load(std::memory_order_acquire);
        const void* const world = g_lastLandscapeWorld.load(std::memory_order_acquire);

        if (objSlot != 0u && playerSlot != 0u) {
            SafeCollectPauseOverlayFromSlots(
                engagedMission,
                objSlot,
                playerSlot,
                world,
                g_showRoutes.load(std::memory_order_acquire),
                segments,
                markers
            );
        }

        g_failedClickTracker.CollectActive(QueryMonotonicMs(), markers);

        if (!segments.empty() || !markers.empty()) {
            bridge.SubmitPauseOverlay(
                segments.empty() ? nullptr : segments.data(),
                static_cast<uint32_t>(segments.size()),
                markers.empty() ? nullptr : markers.data(),
                static_cast<uint32_t>(markers.size())
            );
        } else {
            bridge.SubmitPauseOverlay(nullptr, 0u, nullptr, 0u);
        }
    } catch (...) {
        bridge.SubmitPauseOverlay(nullptr, 0u, nullptr, 0u);
    }
}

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
    return QueryIsMultiplayerSession();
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
    g_lastLandscapeWorld.store(nullptr, std::memory_order_release);
    if (g_controller.OnMissionLifecycleChanged(previousMission, currentMission)) {
        BW_LOG_INFO(
            "ActivePause: reset on mission lifecycle change (prev=0x%08X, curr=0x%08X).",
            static_cast<unsigned>(reinterpret_cast<uintptr_t>(previousMission)),
            static_cast<unsigned>(reinterpret_cast<uintptr_t>(currentMission))
        );
    }
    ClearPauseVisuals();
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
        g_failedClickTracker.Clear();
        g_pendingOrderTracker.Clear();
        PushPauseBannerState(!IsMissionModalUiOpen(mission));
        BW_LOG_INFO(
            "ActivePause: engaged (mission=0x%08X).",
            static_cast<unsigned>(reinterpret_cast<uintptr_t>(mission))
        );
        return;
    }
    if (decision == PauseCommandDecision::ToggledOff) {
        ClearPauseVisuals();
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
    if (landscape != nullptr) {
        g_lastLandscapeWorld.store(landscape, std::memory_order_release);
    }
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
    ClearPauseVisuals();
    MissionStartFinalFn orig = g_origMissionStartFinal.load(std::memory_order_acquire);
    if (orig) {
        orig(mission);
    }
}

void __fastcall HookedCRouterDeliverPath(void* router, void* /*edx*/) {
    // Passive read-only observer: let retail CRouter::DeliverPath run completely unmodified first.
    CRouterDeliverPathFn orig = g_origRouterDeliverPath.load(std::memory_order_acquire);
    if (orig) {
        orig(router);
    }
    if (GetEngagedActiveMission() != nullptr) {
        SafeInspectDeliveredPathForFailure(router);
    }
}

void __fastcall HookedCommandoMoveTo(
    void* unit,
    void* /*edx*/,
    float x,
    float y,
    uint32_t moveMode,
    uint32_t a3,
    uint32_t source,
    uint32_t stacking
) {
    // Passive read-only observer: let retail Commando_MoveTo execute completely unmodified first.
    CommandoMoveToFn orig = g_origCommandoMoveTo.load(std::memory_order_acquire);
    if (orig) {
        orig(unit, x, y, moveMode, a3, source, stacking);
    }
    if (GetEngagedActiveMission() != nullptr && SafeIsLocalPlayerUnit(unit)) {
        const void* const world = g_lastLandscapeWorld.load(std::memory_order_acquire);
        const bool isPlayerSource = (source == 6u || source == 7u);
        if (isPlayerSource && !SafeCheckPlayableMapBounds(world, x, y)) {
            const float z = SamplePauseTerrainHeight(world, x, y, 0.0f) + kPauseOverlayTerrainLift;
            g_failedClickTracker.RecordFailure(x, y, z, QueryMonotonicMs());
            return;
        }
        g_pendingOrderTracker.RecordMoveTo(unit, x, y, (stacking & 0xFFu) != 0u);
    }
}

void __fastcall HookedCommandoStopMove(
    void* unit,
    void* /*edx*/,
    uint32_t source,
    uint32_t stacking
) {
    // Passive read-only observer: let retail Commando_StopMove execute completely unmodified first.
    CommandoStopMoveFn orig = g_origCommandoStopMove.load(std::memory_order_acquire);
    if (orig) {
        orig(unit, source, stacking);
    }
    if (GetEngagedActiveMission() != nullptr && SafeIsLocalPlayerUnit(unit)) {
        g_pendingOrderTracker.RecordStop(unit, (stacking & 0xFFu) != 0u);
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

float SamplePauseTerrainHeight(
    const void* world,
    float x,
    float y,
    float fallbackZ
) noexcept {
    if (!world || !std::isfinite(x) || !std::isfinite(y)) {
        return fallbackZ;
    }

    const uint32_t hmW = ReadPod<uint32_t>(world, kPauseWorldHmWidthOffset);
    const uint32_t hmH = ReadPod<uint32_t>(world, kPauseWorldHmHeightOffset);
    const auto* const hmData = ReadPod<const int16_t*>(world, kPauseWorldHmDataOffset);
    if (!hmData || hmW < 2u || hmH < 2u || hmW > 8193u || hmH > 8193u) {
        return fallbackZ;
    }

    const float fx = std::clamp(x, 0.0f, static_cast<float>(hmW - 1u));
    const float fy = std::clamp(y, 0.0f, static_cast<float>(hmH - 1u));
    const uint32_t x0 = std::min(static_cast<uint32_t>(std::floor(fx)), hmW - 2u);
    const uint32_t y0 = std::min(static_cast<uint32_t>(std::floor(fy)), hmH - 2u);
    const uint32_t x1 = x0 + 1u;
    const uint32_t y1 = y0 + 1u;
    const float tx = std::clamp(fx - static_cast<float>(x0), 0.0f, 1.0f);
    const float ty = std::clamp(fy - static_cast<float>(y0), 0.0f, 1.0f);

    const float h00 = static_cast<float>(hmData[static_cast<size_t>(y0) * hmW + x0]) * (1.0f / 256.0f);
    const float h10 = static_cast<float>(hmData[static_cast<size_t>(y0) * hmW + x1]) * (1.0f / 256.0f);
    const float h01 = static_cast<float>(hmData[static_cast<size_t>(y1) * hmW + x0]) * (1.0f / 256.0f);
    const float h11 = static_cast<float>(hmData[static_cast<size_t>(y1) * hmW + x1]) * (1.0f / 256.0f);

    const float hx0 = h00 + (h10 - h00) * tx;
    const float hx1 = h01 + (h11 - h01) * tx;
    const float h = hx0 + (hx1 - hx0) * ty;
    return std::isfinite(h) ? h : fallbackZ;
}

bool IsWithinPlayableMapBounds(const void* world, float x, float y) noexcept {
    if (!std::isfinite(x) || !std::isfinite(y)) {
        return false;
    }
    if (!world) {
        return x >= 0.0f && y >= 0.0f;
    }
    const uint32_t walkW = ReadPod<uint32_t>(world, kPauseWorldWalkWidthOffset);
    const uint32_t walkH = ReadPod<uint32_t>(world, kPauseWorldWalkHeightOffset);
    if (walkW <= 200u || walkH <= 200u || walkW > 16384u || walkH > 16384u) {
        return x >= 0.0f && y >= 0.0f;
    }
    return x >= 100.0f &&
           y >= 100.0f &&
           x <= static_cast<float>(walkW - 100u) &&
           y <= static_cast<float>(walkH - 100u);
}

void PausePendingOrderTracker::RecordMoveTo(const void* unit, float x, float y, bool stacking) {
    if (!unit || !std::isfinite(x) || !std::isfinite(y)) {
        return;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    UnitOrderState& state = orders_[unit];
    if (!stacking) {
        state.replaceExistingPath = true;
        state.waypoints.clear();
    }
    constexpr size_t kMaxQueuedWaypointsPerUnit = 32u;
    if (state.waypoints.size() >= kMaxQueuedWaypointsPerUnit) {
        state.waypoints.back() = Waypoint2D{x, y};
    } else {
        state.waypoints.push_back(Waypoint2D{x, y});
    }
}

void PausePendingOrderTracker::RecordStop(const void* unit, bool stacking) {
    if (!unit || stacking) {
        return;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    UnitOrderState& state = orders_[unit];
    state.replaceExistingPath = true;
    state.waypoints.clear();
}

std::unordered_map<const void*, PausePendingOrderTracker::UnitOrderState>
PausePendingOrderTracker::Snapshot() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return orders_;
}

void PausePendingOrderTracker::Clear() {
    std::lock_guard<std::mutex> lock(mutex_);
    orders_.clear();
}

void CollectPauseOverlayRoutes(
    const void* mission,
    const void* objectLibrary,
    const void* playerLibrary,
    const void* world,
    std::vector<BwDx7PauseSegment>& outSegments,
    std::vector<BwDx7PauseMarker>& outMarkers,
    const PausePendingOrderTracker* pendingOrders,
    bool includeSegments
) {
    outSegments.clear();
    outMarkers.clear();
    if (!mission || !objectLibrary || !playerLibrary) {
        return;
    }

    const void* const localPlayer = ResolveLocalPlayer(playerLibrary);
    if (!localPlayer) {
        return;
    }

    const auto pendingMap = pendingOrders
        ? pendingOrders->Snapshot()
        : std::unordered_map<const void*, PausePendingOrderTracker::UnitOrderState>{};

    // 1. Collect currently selected unit pointers from SelectorUI (+0x24C -> std::list at +0x24).
    std::unordered_set<const void*> selectedUnits;
    const void* const selectorUi = ReadPod<const void*>(mission, kMissionSelectorUiOffset);
    if (selectorUi) {
        const RetailVisibilityList selList = ReadPod<RetailVisibilityList>(selectorUi, kPauseSelectorUiListOffset);
        if (selList.head && selList.size > 0u && selList.size <= kMaxVisibilityListNodes) {
            const RetailVisibilityNode* prev = selList.head;
            const RetailVisibilityNode* cur = selList.head->next;
            bool valid = true;
            std::vector<const void*> tmp;
            tmp.reserve(selList.size);
            for (uint32_t i = 0u; i < selList.size; ++i) {
                if (!cur || cur == selList.head || cur->prev != prev) {
                    valid = false;
                    break;
                }
                if (cur->value) {
                    tmp.push_back(cur->value);
                }
                prev = cur;
                cur = cur->next;
            }
            if (valid && cur == selList.head && selList.head->prev == prev) {
                for (const void* u : tmp) {
                    selectedUnits.insert(u);
                }
            }
        }
    }

    // 2. Walk ObjectLibrary tickable list (+0x98) strictly read-only for local player's live units.
    const RetailVisibilityList tickList = ReadPod<RetailVisibilityList>(objectLibrary, kPauseObjLibTickListOffset);
    if (!tickList.head || tickList.size == 0u || tickList.size > kMaxObjectLibraryEntries) {
        return;
    }

    const RetailVisibilityNode* prev = tickList.head;
    const RetailVisibilityNode* cur = tickList.head->next;
    constexpr size_t kMaxRemainingSegmentsPerUnit = 2048u;
    constexpr size_t kMaxEmittedSegmentsPerUnit = 48u;

    for (uint32_t i = 0u; i < tickList.size; ++i) {
        if (!cur || cur == tickList.head || cur->prev != prev) {
            break;
        }
        const void* const obj = cur->value;
        prev = cur;
        cur = cur->next;
        if (!obj) {
            continue;
        }

        const uint8_t active = ReadPod<uint8_t>(obj, kPauseUnitActiveFlagOffset);
        const uint8_t dead = ReadPod<uint8_t>(obj, kPauseUnitDeadFlagOffset);
        if (active == 0u || dead != 0u) {
            continue;
        }

        const uint32_t typeId = ReadPod<uint32_t>(obj, kPauseUnitTypeIdOffset);
        if (typeId != kPauseUnitTypeInfantry &&
            typeId != kPauseUnitTypeVehicle &&
            typeId != kPauseUnitTypeSpecial) {
            continue;
        }

        const void* const owner = ReadPod<const void*>(obj, kPauseUnitOwnerPlayerOffset);
        if (owner != localPlayer) {
            continue;
        }

        const float ux = ReadPod<float>(obj, kPauseUnitPosXOffset);
        const float uy = ReadPod<float>(obj, kPauseUnitPosYOffset);
        const float uz = ReadPod<float>(obj, kPauseUnitPosZOffset);
        if (!std::isfinite(ux) || !std::isfinite(uy) || !std::isfinite(uz)) {
            continue;
        }

        const auto pendingIt = pendingMap.find(obj);
        const bool hasPending = (pendingIt != pendingMap.end());
        const bool skipExistingPath = hasPending && pendingIt->second.replaceExistingPath;

        const bool isSelected = (selectedUnits.find(obj) != selectedUnits.end());
        const uint32_t segFlags = isSelected ? dx7_bridge::kPauseSegmentFlagSelected : 0u;

        float prevX = ux;
        float prevY = uy;
        float prevZ = SamplePauseTerrainHeight(world, ux, uy, uz) + kPauseOverlayTerrainLift;

        float finalX = prevX;
        float finalY = prevY;
        float finalZ = prevZ;
        bool hasFinal = false;

        // 2a. Pre-pause active UnitPath (drawn unless replaced/stopped by a new order during pause).
        if (!skipExistingPath) {
            const void* const unitPath = ReadPod<const void*>(obj, kPauseUnitPathPtrOffset);
            if (unitPath) {
                const uintptr_t segBegin = ReadPod<uintptr_t>(unitPath, kPauseUnitPathBeginOffset);
                const uintptr_t segEnd = ReadPod<uintptr_t>(unitPath, kPauseUnitPathEndOffset);
                const uintptr_t segCur = ReadPod<uintptr_t>(unitPath, kPauseUnitPathCurrentOffset);
                if (segBegin != 0u && segBegin != static_cast<uintptr_t>(-1) &&
                    segEnd > segBegin && segCur >= segBegin && segCur < segEnd) {
                    const uintptr_t remBytes = segEnd - segCur;
                    if ((remBytes % kPauseUnitPathSegmentStride) == 0u) {
                        const size_t remCount = remBytes / kPauseUnitPathSegmentStride;
                        if (remCount > 0u && remCount <= kMaxRemainingSegmentsPerUnit) {
                            const size_t step = (remCount > kMaxEmittedSegmentsPerUnit)
                                ? ((remCount + kMaxEmittedSegmentsPerUnit - 1u) / kMaxEmittedSegmentsPerUnit)
                                : 1u;

                            for (size_t s = 0u; s < remCount; s += step) {
                                const size_t segIndex = std::min(s, remCount - 1u);
                                const auto* const segPtr = reinterpret_cast<const uint8_t*>(
                                    segCur + segIndex * kPauseUnitPathSegmentStride
                                );
                                const float ex = ReadPod<float>(segPtr, kPauseSegEndXOffset);
                                const float ey = ReadPod<float>(segPtr, kPauseSegEndYOffset);
                                if (!std::isfinite(ex) || !std::isfinite(ey)) {
                                    continue;
                                }
                                const float ez = SamplePauseTerrainHeight(world, ex, ey, uz) + kPauseOverlayTerrainLift;

                                if (includeSegments && outSegments.size() < dx7_bridge::kMaxSubmittedPauseSegments) {
                                    BwDx7PauseSegment seg{};
                                    seg.p0[0] = prevX; seg.p0[1] = prevY; seg.p0[2] = prevZ;
                                    seg.p1[0] = ex;    seg.p1[1] = ey;    seg.p1[2] = ez;
                                    seg.flags = segFlags;
                                    outSegments.push_back(seg);
                                }

                                prevX = ex;
                                prevY = ey;
                                prevZ = ez;
                                finalX = ex;
                                finalY = ey;
                                finalZ = ez;
                                hasFinal = true;

                                if (segIndex == remCount - 1u) {
                                    break;
                                }
                            }

                            if (remCount > 1u && ((remCount - 1u) % step) != 0u) {
                                const auto* const lastSeg = reinterpret_cast<const uint8_t*>(
                                    segCur + (remCount - 1u) * kPauseUnitPathSegmentStride
                                );
                                const float ex = ReadPod<float>(lastSeg, kPauseSegEndXOffset);
                                const float ey = ReadPod<float>(lastSeg, kPauseSegEndYOffset);
                                if (std::isfinite(ex) && std::isfinite(ey)) {
                                    const float ez = SamplePauseTerrainHeight(world, ex, ey, uz) + kPauseOverlayTerrainLift;
                                    if (includeSegments && outSegments.size() < dx7_bridge::kMaxSubmittedPauseSegments) {
                                        BwDx7PauseSegment seg{};
                                        seg.p0[0] = prevX; seg.p0[1] = prevY; seg.p0[2] = prevZ;
                                        seg.p1[0] = ex;    seg.p1[1] = ey;    seg.p1[2] = ez;
                                        seg.flags = segFlags;
                                        outSegments.push_back(seg);
                                    }
                                    prevX = ex;
                                    prevY = ey;
                                    prevZ = ez;
                                    finalX = ex;
                                    finalY = ey;
                                    finalZ = ez;
                                    hasFinal = true;
                                }
                            }
                        }
                    }
                }
            }
        }

        // 2b. Orders newly issued during pause (normal move or Shift+Click waypoint chains).
        if (hasPending && !pendingIt->second.waypoints.empty()) {
            const auto& wps = pendingIt->second.waypoints;
            for (size_t w = 0u; w < wps.size(); ++w) {
                const float wx = wps[w].x;
                const float wy = wps[w].y;
                if (!std::isfinite(wx) || !std::isfinite(wy)) {
                    continue;
                }
                const float wz = SamplePauseTerrainHeight(world, wx, wy, uz) + kPauseOverlayTerrainLift;

                // Subdivide long straight legs across terrain so lines hug hills cleanly.
                if (includeSegments) {
                    const float dx = wx - prevX;
                    const float dy = wy - prevY;
                    const float dist = std::sqrt(dx * dx + dy * dy);
                    const size_t subSteps = std::clamp(
                        static_cast<size_t>(std::ceil(dist / 6.0f)),
                        size_t{1u},
                        size_t{16u}
                    );
                    float sx = prevX;
                    float sy = prevY;
                    float sz = prevZ;
                    for (size_t stepIdx = 1u; stepIdx <= subSteps; ++stepIdx) {
                        const float t = static_cast<float>(stepIdx) / static_cast<float>(subSteps);
                        const float nx = (stepIdx == subSteps) ? wx : (prevX + dx * t);
                        const float ny = (stepIdx == subSteps) ? wy : (prevY + dy * t);
                        const float nz = SamplePauseTerrainHeight(world, nx, ny, uz) + kPauseOverlayTerrainLift;
                        if (outSegments.size() < dx7_bridge::kMaxSubmittedPauseSegments) {
                            BwDx7PauseSegment seg{};
                            seg.p0[0] = sx; seg.p0[1] = sy; seg.p0[2] = sz;
                            seg.p1[0] = nx; seg.p1[1] = ny; seg.p1[2] = nz;
                            seg.flags = segFlags;
                            outSegments.push_back(seg);
                        }
                        sx = nx;
                        sy = ny;
                        sz = nz;
                    }
                }

                // Draw compact waypoint joint markers for intermediate Shift+Click stops.
                if (w + 1u < wps.size() && outMarkers.size() < dx7_bridge::kMaxSubmittedPauseMarkers) {
                    BwDx7PauseMarker wpDot{};
                    wpDot.pos[0] = wx;
                    wpDot.pos[1] = wy;
                    wpDot.pos[2] = wz;
                    wpDot.kind = dx7_bridge::kPauseMarkerKindAllyDest;
                    wpDot.alpha = isSelected ? 0.90f : 0.65f;
                    outMarkers.push_back(wpDot);
                }

                prevX = wx;
                prevY = wy;
                prevZ = wz;
                finalX = wx;
                finalY = wy;
                finalZ = wz;
                hasFinal = true;
            }
        }

        if (hasFinal && outMarkers.size() < dx7_bridge::kMaxSubmittedPauseMarkers) {
            BwDx7PauseMarker dest{};
            dest.pos[0] = finalX;
            dest.pos[1] = finalY;
            dest.pos[2] = finalZ;
            dest.kind = isSelected
                ? dx7_bridge::kPauseMarkerKindSelectedDest
                : dx7_bridge::kPauseMarkerKindAllyDest;
            dest.alpha = 1.0f;
            outMarkers.push_back(dest);
        }
    }
}

void FailedPauseClickTracker::RecordFailure(float worldX, float worldY, float worldZ, uint64_t nowMs) {
    if (!std::isfinite(worldX) || !std::isfinite(worldY) || !std::isfinite(worldZ)) {
        return;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    // Deduplicate clicks within ~1.0 world unit so a whole squad failing on the same rock
    // refreshes one clean red X rather than stacking duplicates.
    for (Entry& e : entries_) {
        const float dx = e.pos[0] - worldX;
        const float dy = e.pos[1] - worldY;
        if (dx * dx + dy * dy <= 1.0f) {
            e.pos[0] = worldX;
            e.pos[1] = worldY;
            e.pos[2] = worldZ;
            e.createdMs = nowMs;
            return;
        }
    }
    constexpr size_t kMaxTrackedFailures = 32u;
    if (entries_.size() >= kMaxTrackedFailures) {
        entries_.erase(entries_.begin());
    }
    Entry e{};
    e.pos[0] = worldX;
    e.pos[1] = worldY;
    e.pos[2] = worldZ;
    e.createdMs = nowMs;
    entries_.push_back(e);
}

void FailedPauseClickTracker::CollectActive(uint64_t nowMs, std::vector<BwDx7PauseMarker>& outMarkers) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = entries_.begin();
    while (it != entries_.end()) {
        if (nowMs < it->createdMs) {
            it = entries_.erase(it);
            continue;
        }
        const uint64_t ageMs = nowMs - it->createdMs;
        if (ageMs >= kPauseFailedMarkerDurationMs) {
            it = entries_.erase(it);
            continue;
        }
        float alpha = 1.0f;
        if (ageMs > kPauseFailedMarkerHoldMs) {
            const uint64_t fadeSpan = kPauseFailedMarkerDurationMs - kPauseFailedMarkerHoldMs;
            alpha = 1.0f - static_cast<float>(ageMs - kPauseFailedMarkerHoldMs) /
                           static_cast<float>(fadeSpan);
        }
        if (outMarkers.size() < dx7_bridge::kMaxSubmittedPauseMarkers && alpha > 0.01f) {
            BwDx7PauseMarker m{};
            m.pos[0] = it->pos[0];
            m.pos[1] = it->pos[1];
            m.pos[2] = it->pos[2];
            m.kind = dx7_bridge::kPauseMarkerKindFailed;
            m.alpha = std::clamp(alpha, 0.0f, 1.0f);
            outMarkers.push_back(m);
        }
        ++it;
    }
}

void FailedPauseClickTracker::Clear() {
    std::lock_guard<std::mutex> lock(mutex_);
    entries_.clear();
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
    const GameNetworkBindings netBindings = ResolveGameNetworkBindings();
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

    if (!pauseSpCallBlockAddr || !netBindings.IsResolved() || netBindings.pauseSpMpBranchAddr == 0 ||
        !missionCommandForwardAddr || !missionTimerPartialPauseAddr || !kiMissionTickAddr ||
        !landscapeTickAddr || !weatherTickAddr || !globalEffectsTickAddr || !missionStartFinalAddr) {
        BW_LOG_WARN(
            "ActivePause: failed to resolve required signatures (SP_CALL=%d, SP_MP=%d, CMD_FWD=%d, TIMER=%d, KI=%d, LAND=%d, WTH=%d, GFX=%d, START=%d).",
            pauseSpCallBlockAddr.has_value() ? 1 : 0,
            (netBindings.IsResolved() && netBindings.pauseSpMpBranchAddr != 0) ? 1 : 0,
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

    // Reuse shared g_network + Network::IsMultiplayer resolution from bw_game_state,
    // and dynamically decode Mission::IsPartialPaused from MISSION_TIMER_PARTIAL_PAUSE + 0x06.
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

    if (!timerTargets || !decodedSpForwardTarget ||
        *decodedSpForwardTarget != *missionCommandForwardAddr ||
        *pauseSpCallBlockAddr != netBindings.pauseSpMpBranchAddr + sig::kPauseSpMpSpBlockOffset) {
        BW_LOG_WARN(
            "ActivePause: dynamic operand verification failed (spMp=%d, timer=%d, fwdMatch=%d, blockAlign=%d).",
            netBindings.IsResolved() ? 1 : 0,
            timerTargets.has_value() ? 1 : 0,
            (decodedSpForwardTarget && *decodedSpForwardTarget == *missionCommandForwardAddr) ? 1 : 0,
            (*pauseSpCallBlockAddr == netBindings.pauseSpMpBranchAddr + sig::kPauseSpMpSpBlockOffset) ? 1 : 0
        );
        g_installed.store(false, std::memory_order_release);
        return false;
    }

    g_controller.Reset();
    g_failedClickTracker.Clear();
    g_pendingOrderTracker.Clear();
    g_lastLandscapeWorld.store(nullptr, std::memory_order_release);
    g_enabled.store(true, std::memory_order_release);
    g_showRoutes.store(cfg.activePauseShowRoutes, std::memory_order_release);
    g_pauseSpReturnAddr.store(*pauseSpCallBlockAddr + sig::kPauseSpReturnOffset, std::memory_order_release);
    g_missionTimerPartialPauseReturnAddr.store(timerTargets->timerReturnAddr, std::memory_order_release);

    const BuildInfo buildInfo = DetectCurrentBuild();
    g_bannerLanguage.store(
        (buildInfo.build == GameBuild::Retail_112178_RU)
            ? dx7_bridge::kPauseBannerLangRu
            : dx7_bridge::kPauseBannerLangEn,
        std::memory_order_release
    );

    // Optional read-only tactical pause overlay data sources (never block core pause if absent).
    uintptr_t resolvedObjSlot = 0u;
    uintptr_t resolvedPlayerSlot = 0u;
    const auto dataSection = FindModuleSection(exeBase, ".data");
    const auto objLibMatch = ScanModuleSectionUnique(
        exeBase, sig::kObjectLibrarySlot.section, sig::kObjectLibrarySlot.pattern);
    const auto playerLibMatch = ScanModuleSectionUnique(
        exeBase, sig::kPlayerLibrarySlot.section, sig::kPlayerLibrarySlot.pattern);
    if (dataSection && dataSection->size >= sizeof(void*) && objLibMatch && playerLibMatch) {
        const auto objSlotVa = sig::DecodeObjectLibrarySlotVa(
            reinterpret_cast<const uint8_t*>(*objLibMatch), 16u);
        const auto playerSlotVa = sig::DecodePlayerLibrarySlotVa(
            reinterpret_cast<const uint8_t*>(*playerLibMatch), 16u);
        const uintptr_t dataStart = reinterpret_cast<uintptr_t>(dataSection->start);
        const uintptr_t maxSlotAddr = dataStart + dataSection->size - sizeof(void*);
        if (objSlotVa && playerSlotVa &&
            *objSlotVa >= dataStart && *objSlotVa <= maxSlotAddr &&
            *playerSlotVa >= dataStart && *playerSlotVa <= maxSlotAddr) {
            resolvedObjSlot = static_cast<uintptr_t>(*objSlotVa);
            resolvedPlayerSlot = static_cast<uintptr_t>(*playerSlotVa);
        }
    }
    g_objectLibrarySlotAddr.store(resolvedObjSlot, std::memory_order_release);
    g_playerLibrarySlotAddr.store(resolvedPlayerSlot, std::memory_order_release);

    RegisterMissionLifecycleCallback(&OnMissionLifecycleChanged);
    SetPreWorldEndPauseCallback(&OnPreWorldEndPause);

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

    // Optional passive read-only observers for pause-issued move/stop commands and failed paths.
    const auto routerDeliverPathAddr = ScanModuleSectionUnique(
        exeBase, sig::kCRouterDeliverPath.section, sig::kCRouterDeliverPath.pattern);
    if (routerDeliverPathAddr) {
        if (!installOne(*routerDeliverPathAddr, reinterpret_cast<void*>(&HookedCRouterDeliverPath),
                        g_routerDeliverPathTarget, g_origRouterDeliverPath, "CRouter::DeliverPath")) {
            BW_LOG_WARN("ActivePause: optional CRouter::DeliverPath observer hook failed.");
        }
    }

    const auto commandoMoveToAddr = ScanModuleSectionUnique(
        exeBase, sig::kCommandoMoveTo.section, sig::kCommandoMoveTo.pattern);
    if (commandoMoveToAddr) {
        if (!installOne(*commandoMoveToAddr, reinterpret_cast<void*>(&HookedCommandoMoveTo),
                        g_commandoMoveToTarget, g_origCommandoMoveTo, "Commando_MoveTo")) {
            BW_LOG_WARN("ActivePause: optional Commando_MoveTo observer hook failed.");
        }
    }

    const auto commandoStopMoveAddr = ScanModuleSectionUnique(
        exeBase, sig::kCommandoStopMove.section, sig::kCommandoStopMove.pattern);
    if (commandoStopMoveAddr) {
        if (!installOne(*commandoStopMoveAddr, reinterpret_cast<void*>(&HookedCommandoStopMove),
                        g_commandoStopMoveTarget, g_origCommandoStopMove, "Commando_StopMove")) {
            BW_LOG_WARN("ActivePause: optional Commando_StopMove observer hook failed.");
        }
    }

    BW_LOG_INFO(
        "ActivePause: hooks installed (CmdFwd=0x%08X, SpRet=0x%08X, IsMP=0x%08X, gNet=0x%08X, IsPP=0x%08X, TimerRet=0x%08X, ObjSlot=0x%08X, PlayerSlot=0x%08X, MoveTo=0x%08X, StopMove=0x%08X, ShowRoutes=%d, BannerLang=%s).",
        static_cast<unsigned>(*missionCommandForwardAddr),
        static_cast<unsigned>(*pauseSpCallBlockAddr + sig::kPauseSpReturnOffset),
        static_cast<unsigned>(reinterpret_cast<uintptr_t>(netBindings.isMultiplayerFn)),
        static_cast<unsigned>(reinterpret_cast<uintptr_t>(netBindings.networkGlobalPtrSlot)),
        static_cast<unsigned>(timerTargets->isPartialPausedAddr),
        static_cast<unsigned>(timerTargets->timerReturnAddr),
        static_cast<unsigned>(resolvedObjSlot),
        static_cast<unsigned>(resolvedPlayerSlot),
        commandoMoveToAddr ? static_cast<unsigned>(*commandoMoveToAddr) : 0u,
        commandoStopMoveAddr ? static_cast<unsigned>(*commandoStopMoveAddr) : 0u,
        cfg.activePauseShowRoutes ? 1 : 0,
        (buildInfo.build == GameBuild::Retail_112178_RU) ? "RU" : "EN"
    );
    return true;
}

void UninstallActivePausePatch() {
    if (!g_installed.exchange(false)) {
        return;
    }

    g_enabled.store(false, std::memory_order_release);
    g_showRoutes.store(false, std::memory_order_release);
    g_controller.Reset();
    SetPreWorldEndPauseCallback(nullptr);
    ClearPauseVisuals();

    auto removeOne = [](void*& targetSlot, auto& origAtomic) {
        if (targetSlot) {
            MH_DisableHook(targetSlot);
            MH_RemoveHook(targetSlot);
            targetSlot = nullptr;
        }
        origAtomic.store(nullptr, std::memory_order_release);
    };

    removeOne(g_commandoStopMoveTarget, g_origCommandoStopMove);
    removeOne(g_commandoMoveToTarget, g_origCommandoMoveTo);
    removeOne(g_routerDeliverPathTarget, g_origRouterDeliverPath);
    removeOne(g_missionStartFinalTarget, g_origMissionStartFinal);
    removeOne(g_globalEffectsTickTarget, g_origGlobalEffectsTick);
    removeOne(g_weatherTickTarget, g_origWeatherTick);
    removeOne(g_landscapeTickTarget, g_origLandscapeTick);
    removeOne(g_kiMissionTickTarget, g_origKiMissionTick);
    removeOne(g_missionIsPartialPausedTarget, g_origMissionIsPartialPaused);
    removeOne(g_missionCommandForwardTarget, g_origMissionCommandForward);

    UnregisterMissionLifecycleCallback(&OnMissionLifecycleChanged);

    g_lastLandscapeWorld.store(nullptr, std::memory_order_release);
    g_objectLibrarySlotAddr.store(0u, std::memory_order_release);
    g_playerLibrarySlotAddr.store(0u, std::memory_order_release);
    g_pauseSpReturnAddr.store(0, std::memory_order_release);
    g_missionTimerPartialPauseReturnAddr.store(0, std::memory_order_release);
}

} // namespace bw
