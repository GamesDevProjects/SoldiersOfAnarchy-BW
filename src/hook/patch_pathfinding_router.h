#pragma once

#include "common/bw_config.h"
#include "hook/bw_smart_astar.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <unordered_map>

namespace bw {

// Verified CRouter / Job / Node offsets (identical in RU & EN v1.1.2.178).
inline constexpr size_t kRouterOpenSetOffset = 0x1Cu;
inline constexpr size_t kRouterClosedSetOffset = 0x44u;
inline constexpr size_t kRouterCurrentNodeOffset = 0x6Cu;
inline constexpr size_t kRouterStartXOffset = 0x70u;
inline constexpr size_t kRouterStartYOffset = 0x74u;
inline constexpr size_t kRouterEndXOffset = 0x78u;
inline constexpr size_t kRouterEndYOffset = 0x7Cu;
inline constexpr size_t kRouterStartDirOffset = 0x80u;
inline constexpr size_t kRouterEndDirOffset = 0x84u;
inline constexpr size_t kRouterInitialBackwardOffset = 0x88u;
inline constexpr size_t kRouterAllowInitialTurnOffset = 0x89u;
inline constexpr size_t kRouterQueueCountOffset = 0x9Cu;
inline constexpr size_t kRouterActiveJobOffset = 0xA0u;
inline constexpr size_t kRouterActiveFlagOffset = 0xA4u;
inline constexpr size_t kRouterGridWidthOffset = 0xC8u;
inline constexpr size_t kRouterGridHeightOffset = 0xCCu;
inline constexpr size_t kRouterSearchActiveOffset = 0x144u;
inline constexpr size_t kRouterSearchSucceededOffset = 0x145u;
inline constexpr size_t kRouterPartialAllowedOffset = 0x146u;
inline constexpr size_t kRouterIterCountOffset = 0x148u;
inline constexpr size_t kRouterIterLimitOffset = 0x14Cu;
inline constexpr size_t kRouterGoalNodeIdOffset = 0x150u;
inline constexpr size_t kRouterStepsPerTickOffset = 0x1FCu;

inline constexpr size_t kJobUnitPathOffset = 0x04u;
inline constexpr size_t kJobStartDirOffset = 0x1Cu;
inline constexpr size_t kJobTurnAfterStepsOffset = 0xA4u;
inline constexpr size_t kJobMaxTurnsOffset = 0xA8u;
inline constexpr size_t kJobTurnPenaltyOffset = 0xACu;
inline constexpr size_t kJobBackwardAllowedOffset = 0xB0u;
inline constexpr size_t kJobBackwardPenaltyOffset = 0xB4u;
inline constexpr size_t kJobBackwardChangePenaltyOffset = 0xB8u;
inline constexpr size_t kJobAllowDiagWithoutOrthogonalsOffset = 0xBEu;

inline constexpr size_t kNodeIdOffset = 0x30u;
inline constexpr uint32_t kNodePosMask = 0x0FFFFFFFu;

inline constexpr size_t kUnitVtableClearFootprintOffset = 0x60u;
inline constexpr size_t kUnitVtableRestoreFootprintOffset = 0x6Cu;

inline constexpr int32_t kVanillaNodesPerSlice = 25;
inline constexpr int32_t kSmartAStarExpansionsPerSlice = 128;

// Verified CRouter::Tick (0x672A20) internal byte offsets (RU == EN).
inline constexpr size_t kCRouterTickActiveCheckOffset = 0x40u;
inline constexpr size_t kCRouterTickQueueCountOffset = 0x4Au;
inline constexpr size_t kCRouterTickStartJobCallOffset = 0x56u;
inline constexpr size_t kCRouterTickStepsLoadOffset = 0x65u;
inline constexpr size_t kCRouterTickStepCallOffset = 0x7Du;
inline constexpr size_t kCRouterTickRetOffset = 0x8Fu;
inline constexpr size_t kCRouterTickMinBytes = 0x92u;

// Verified CRouter::SearchSlice (0x6761E0) internal byte offsets (RU == EN).
inline constexpr size_t kSearchSliceGetOwnerEntryCallOffset = 0x025u;
inline constexpr size_t kSearchSliceVfuncClearOffset = 0x02Eu;
inline constexpr size_t kSearchSliceLoop1IsEmptyCallOffset = 0x057u;
inline constexpr size_t kSearchSliceLoop1TopCallOffset = 0x062u;
inline constexpr size_t kSearchSliceLoop1PopCallOffset = 0x06Bu;
inline constexpr size_t kSearchSliceLoop1PushCallOffset = 0x074u;
inline constexpr size_t kSearchSliceBugSite1Offset = 0x0A6u;
inline constexpr size_t kSearchSliceExpandSimpleCallOffset = 0x0EDu;
inline constexpr size_t kSearchSliceLoop2IsEmptyCallOffset = 0x0FCu;
inline constexpr size_t kSearchSliceLoop2TopCallOffset = 0x107u;
inline constexpr size_t kSearchSliceLoop2PopCallOffset = 0x110u;
inline constexpr size_t kSearchSliceLoop2PushCallOffset = 0x119u;
inline constexpr size_t kSearchSliceBugSite2Offset = 0x143u;
inline constexpr size_t kSearchSliceExpandDirectionalCallOffset = 0x17Eu;
inline constexpr size_t kSearchSliceClosedIsEmptyCallOffset = 0x19Eu;
inline constexpr size_t kSearchSliceClosedTopCallOffset = 0x1A9u;
inline constexpr size_t kSearchSliceGetOwnerExitCallOffset = 0x1CFu;
inline constexpr size_t kSearchSliceVfuncRestoreOffset = 0x1D8u;
inline constexpr size_t kSearchSliceMinBytes = 0x1DBu;

// Verified CRouter::BeginSearch (0x6760F0) & SmartAStar helper byte offsets (RU == EN).
inline constexpr size_t kBeginSearchAdjustArgsOffset = 0x00Eu;
inline constexpr size_t kBeginSearchAdjustGoalCallOffset = 0x01Fu;
inline constexpr size_t kBeginSearchSearchInitCallOffset = 0x026u;
inline constexpr size_t kBeginSearchIterLimitStoreOffset = 0x09Au;
inline constexpr size_t kBeginSearchSearchSliceCallOffset = 0x0DBu;
inline constexpr size_t kBeginSearchRetOffset = 0x0E2u;
inline constexpr size_t kBeginSearchMinBytes = 0x0E5u;

inline constexpr size_t kAdjustGoalRetOffset = 0x232u;
inline constexpr size_t kAdjustGoalMinBytes = 0x235u;
inline constexpr size_t kSearchInitEarlyRetOffset = 0x02Bu;
inline constexpr size_t kSearchInitMinBytes = 0x02Cu;
inline constexpr size_t kExpandSimpleFootprintCall1SetupOffset = 0x1F1u;
inline constexpr size_t kExpandSimpleFootprintCall1Offset = 0x1F7u;
inline constexpr size_t kExpandSimpleFootprintCall2SetupOffset = 0x66Fu;
inline constexpr size_t kExpandSimpleFootprintCall2Offset = 0x675u;
inline constexpr size_t kExpandSimpleMinBytes = 0x67Au;
inline constexpr size_t kRouterFootprintCostRetOffset = 0x101u;
inline constexpr size_t kRouterFootprintCostMinBytes = 0x104u;
inline constexpr size_t kMoveCostRetOffset = 0x29Bu;
inline constexpr size_t kMoveCostMinBytes = 0x29Eu;

// Win32 x86 __thiscall function pointer types matching retail CRouter & NodeSet ABI.
using CRouterTickFn = void(__thiscall*)(void* router, uint32_t dt);
using CRouterVoidFn = void(__thiscall*)(void* router);
using CRouterBeginSearchFn = void(__thiscall*)(
    void* router, int32_t maxExpansions, uint8_t adjustGoal, uint8_t allowPartial);
using CRouterAdjustGoalFn = void(__thiscall*)(
    void* router, void* job, int32_t* goalX, int32_t* goalY);
using CRouterFootprintCostFn = float(__thiscall*)(
    void* router, int32_t x, int32_t y, int32_t dir);
using CRouterMoveCostFn = float(__thiscall*)(
    void* router, int32_t fromX, int32_t fromY, int32_t toX, int32_t toY, int32_t facingDir);
using UnitPathGetOwnerFn = void*(__thiscall*)(void* unitPath);
using UnitFootprintFn = void(__thiscall*)(void* unit);
using NodeSetIsEmptyFn = bool(__thiscall*)(void* nodeSet);
using NodeSetTopFn = void*(__thiscall*)(void* nodeSet);
using NodeSetPopFn = void(__thiscall*)(void* nodeSet);
using NodeSetPushFn = void(__thiscall*)(void* nodeSet, void* node);
using CRouterExpandFn = void(__thiscall*)(void* router, void* node, int32_t endX, int32_t endY);

struct CRouterTickBindings {
    uintptr_t startJobAddr = 0;
    uintptr_t stepAddr = 0;
};

struct SearchSliceBindings {
    uintptr_t getOwnerUnitAddr = 0;
    uintptr_t nodeSetIsEmptyAddr = 0;
    uintptr_t nodeSetTopAddr = 0;
    uintptr_t nodeSetPopAddr = 0;
    uintptr_t nodeSetPushAddr = 0;
    uintptr_t expandSimpleAddr = 0;
    uintptr_t expandDirectionalAddr = 0;
};

struct BeginSearchBindings {
    uintptr_t beginSearchAddr = 0;
    uintptr_t adjustGoalAddr = 0;
    uintptr_t searchInitAddr = 0;
    uintptr_t searchSliceAddr = 0;
    uintptr_t routerFootprintCostAddr = 0;
    uintptr_t moveCostAddr = 0;
};

struct SearchSliceHelpers {
    UnitPathGetOwnerFn getOwnerUnit = nullptr;
    NodeSetIsEmptyFn nodeSetIsEmpty = nullptr;
    NodeSetTopFn nodeSetTop = nullptr;
    NodeSetPopFn nodeSetPop = nullptr;
    NodeSetPushFn nodeSetPush = nullptr;
    CRouterExpandFn expandSimple = nullptr;
    CRouterExpandFn expandDirectional = nullptr;

    bool IsValid() const noexcept {
        return getOwnerUnit != nullptr &&
               nodeSetIsEmpty != nullptr &&
               nodeSetTop != nullptr &&
               nodeSetPop != nullptr &&
               nodeSetPush != nullptr &&
               expandSimple != nullptr &&
               expandDirectional != nullptr;
    }
};

struct SmartAStarHelpers {
    UnitPathGetOwnerFn getOwnerUnit = nullptr;
    CRouterAdjustGoalFn adjustGoal = nullptr;
    CRouterFootprintCostFn routerFootprintCost = nullptr;
    CRouterMoveCostFn moveCost = nullptr;

    bool IsValid() const noexcept {
        return getOwnerUnit != nullptr &&
               adjustGoal != nullptr &&
               routerFootprintCost != nullptr &&
               moveCost != nullptr;
    }
};

// DLL-owned per-router SmartAStar state keeping active searches and materialized RetailNode32
// chains alive until the next BeginSearch on that router, mission end, or shutdown.
struct SmartAStarSession {
    void* router = nullptr;
    CRouterMoveCostFn moveCost = nullptr;
    SmartAStarSolver solver;
};

class SmartAStarSessionStore final {
public:
    SmartAStarSessionStore() = default;
    ~SmartAStarSessionStore() = default;

    SmartAStarSessionStore(const SmartAStarSessionStore&) = delete;
    SmartAStarSessionStore& operator=(const SmartAStarSessionStore&) = delete;

    SmartAStarSession* CreateFresh(void* router, CRouterMoveCostFn moveCost);
    SmartAStarSession* Find(void* router) noexcept;
    void Erase(void* router) noexcept;
    void Clear() noexcept;
    size_t Size() const noexcept;

private:
    mutable std::mutex mutex_;
    std::unordered_map<void*, std::unique_ptr<SmartAStarSession>> sessions_;
};

// Verifies CRouter::Tick (0x672A20) machine-code layout and decodes StartJob + Step targets.
std::optional<CRouterTickBindings> ResolveCRouterTickBindings(
    const uint8_t* tickBytes,
    size_t availableBytes,
    uintptr_t tickVa
);

// Verifies CRouter::SearchSlice (0x6761E0) exact 26th-node-drop bug sites, vtable calls,
// and decodes + cross-checks all 7 internal helper targets across both loops.
std::optional<SearchSliceBindings> ResolveSearchSliceBindings(
    const uint8_t* sliceBytes,
    size_t availableBytes,
    uintptr_t sliceVa
);

// Verifies CRouter::BeginSearch (0x6760F0), AdjustGoal (0x67BD40), SearchInit (0x67A180),
// RouterFootprintCost (0x678C10, decoded & cross-checked from ExpandSimple), and MoveCost
// (0x678D20) across the executable .text section (identical ABI on RU & EN v1.1.2.178).
std::optional<BeginSearchBindings> ResolveBeginSearchBindings(
    const uint8_t* textBytes,
    size_t textSize,
    uintptr_t textBaseVa,
    uintptr_t beginSearchVa,
    uintptr_t searchSliceVa,
    uintptr_t expandSimpleVa,
    uintptr_t moveCostVa
);

// Converts verified virtual addresses from ResolveSearchSliceBindings into typed __thiscall pointers.
SearchSliceHelpers MakeSearchSliceHelpers(const SearchSliceBindings& bindings) noexcept;

// Converts verified virtual addresses into typed __thiscall pointers for SmartAStar integration.
SmartAStarHelpers MakeSmartAStarHelpers(
    const SearchSliceBindings& sliceBindings,
    const BeginSearchBindings& beginBindings
) noexcept;

// RAII guard saving [router+0x1FC], temporarily raising it during fast tick execution,
// and restoring the exact original value unconditionally on scope exit.
class ScopedRouterStepsPerTick final {
public:
    ScopedRouterStepsPerTick(void* router, int32_t temporarySteps) noexcept;
    ~ScopedRouterStepsPerTick() noexcept;

    ScopedRouterStepsPerTick(const ScopedRouterStepsPerTick&) = delete;
    ScopedRouterStepsPerTick& operator=(const ScopedRouterStepsPerTick&) = delete;

    void Set(int32_t steps) noexcept;
    int32_t Original() const noexcept { return savedSteps_; }

private:
    int32_t* slot_ = nullptr;
    int32_t savedSteps_ = 0;
};

// Pure-logic CRouter::Tick execution helper (exposed for unit tests).
// When cfg.enabled && isSafeSinglePlayer, drains up to cfg.maxJobsPerTick consecutive jobs
// within a total step budget of cfg.routerStepsPerTick while keeping [router+0x1FC] raised
// and unconditionally restoring it via RAII on exit.
// Otherwise bypasses 100% cleanly to origTick(router, dt) with zero side effects.
void ExecuteCRouterFastTick(
    void* router,
    uint32_t dt,
    const PathfindingConfig& cfg,
    bool isSafeSinglePlayer,
    CRouterTickFn origTick,
    CRouterVoidFn startJob,
    CRouterVoidFn step
);

// Pure-logic CRouter::SearchSlice execution helper (exposed for unit tests).
// When cfg.enabled && cfg.fixNodeDropBug && isSafeSinglePlayer, checks the 25-node slice
// budget BEFORE popping the next OPEN node so no popped node is ever discarded unexpanded.
// Otherwise bypasses 100% cleanly to origSearchSlice(router) with zero side effects.
void ExecuteFixedSearchSlice(
    void* router,
    const PathfindingConfig& cfg,
    bool isSafeSinglePlayer,
    CRouterVoidFn origSearchSlice,
    const SearchSliceHelpers& helpers
);

// Pure-logic CRouter::BeginSearch execution helper for SmartAStar (exposed for unit tests).
// Strictly gated by cfg.enabled && cfg.smartAStar && isSafeSinglePlayer; clears stale session
// state and bypasses 100% to origBeginSearch otherwise.
void ExecuteSmartAStarBeginSearch(
    void* router,
    int32_t maxExpansions,
    uint8_t adjustGoal,
    uint8_t allowPartial,
    const PathfindingConfig& cfg,
    bool isSafeSinglePlayer,
    CRouterBeginSearchFn origBeginSearch,
    const SmartAStarHelpers& smartHelpers,
    SmartAStarSessionStore& sessionStore,
    int32_t expansionsPerSlice = kSmartAStarExpansionsPerSlice
);

// Pure-logic CRouter::SearchSlice execution helper dispatching SmartAStar -> FixNodeDropBug -> vanilla.
// Strictly gated by cfg.enabled && isSafeSinglePlayer; clears stale session state and bypasses
// 100% to origSearchSlice when MP or disabled.
void ExecuteSmartAStarSearchSlice(
    void* router,
    const PathfindingConfig& cfg,
    bool isSafeSinglePlayer,
    CRouterVoidFn origSearchSlice,
    const SearchSliceHelpers& sliceHelpers,
    const SmartAStarHelpers& smartHelpers,
    SmartAStarSessionStore& sessionStore,
    int32_t expansionsPerSlice = kSmartAStarExpansionsPerSlice
);

// Installs Stage 3 CRouter::Tick, CRouter::BeginSearch, and CRouter::SearchSlice hooks (SP guarded).
bool InstallPathfindingRouterPatch(const Config& cfg);

// Removes CRouter hooks and clears DLL-owned SmartAStar session state cleanly.
void UninstallPathfindingRouterPatch();

} // namespace bw
