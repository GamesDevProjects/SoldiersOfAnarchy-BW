#pragma once

#include "common/bw_config.h"
#include "hook/bw_movescript_coop.h"

#include <cstddef>
#include <cstdint>
#include <optional>

namespace bw {

// Verified retail MoveScript / Unit / UnitPath / Segment / Y2K_LS_Path struct offsets
// (identical in RU & EN v1.1.2.178 retail builds).
inline constexpr size_t kMoveScriptOwnerOffset = 0x0Cu;
inline constexpr size_t kMoveScriptOwnerToUnitDelta = 0x14u;

inline constexpr size_t kUnitObjectIdOffset = 0x10u;
inline constexpr size_t kUnitPosXOffset = 0x54u;
inline constexpr size_t kUnitPosYOffset = 0x58u;
inline constexpr size_t kUnitPathPtrOffset = 0x2C8u;
inline constexpr size_t kUnitBackwardOffset = 0x32Du;
inline constexpr size_t kUnitVtableIsMovingOffset = 0x304u;

inline constexpr size_t kUnitPathBeginOffset = 0x04u;
inline constexpr size_t kUnitPathEndOffset = 0x08u;
inline constexpr size_t kUnitPathCurrentOffset = 0x0Cu;

inline constexpr size_t kSegmentEndXOffset = 0x18u;
inline constexpr size_t kSegmentEndYOffset = 0x1Cu;

inline constexpr size_t kMapWalkWidthOffset = 0x24u;
inline constexpr size_t kMapWalkHeightOffset = 0x28u;
inline constexpr size_t kMapWalkGridOffset = 0x2Cu;
inline constexpr uint32_t kWalkGridDynamicMask = 0x00000F00u;

inline constexpr size_t kMapObjectUnitOffset = 0x5Cu;

inline constexpr size_t kVehMoveStopStateOffset = 0x84u;
inline constexpr size_t kVehMoveWaitTimerOffset = 0x9Cu;
inline constexpr size_t kVehMoveDtAccumOffset = 0xB0u;
inline constexpr size_t kVehMovePendingPathOffset = 0xB5u;
inline constexpr size_t kVehMoveFinishedOffset = 0xBCu;
inline constexpr size_t kVehMoveCurrentSegOffset = 0xC0u;
inline constexpr uint32_t kVehMoveMinDtAccumMs = 20u;
inline constexpr int32_t kVehMoveRetailTimeoutThresholdMs = 8000;

inline constexpr size_t kCharMoveDtScaleOffset = 0xE4u;
inline constexpr size_t kCharMoveRetryTimerOffset = 0xF0u;
inline constexpr size_t kCharMoveFinishTimerOffset = 0xF4u;

// Verified instruction byte offsets inside H1..H7 & helper functions (identical RU & EN offsets).
inline constexpr size_t kVehMoveMovementMapLoad1Offset = 0x415u;
inline constexpr size_t kVehMoveMovementGridCheckOffset = 0x41Bu;
inline constexpr size_t kVehMoveMovementDynMaskTestOffset = 0x426u;
inline constexpr size_t kVehMoveMovementMapLoad2Offset = 0x42Du;
inline constexpr size_t kVehMoveMovementObjLookupCallOffset = 0x435u;
inline constexpr size_t kVehMoveMovementBlockerLoadOffset = 0x4C6u;
inline constexpr size_t kVehMoveMovementIsTypeCall1Offset = 0x4CCu;
inline constexpr size_t kVehMoveMovementIsType4SetupOffset = 0x4D5u;
inline constexpr size_t kVehMoveMovementIsTypeCall2Offset = 0x4D9u;
inline constexpr size_t kVehMoveMovementVfunc304AOffset = 0x4F6u;
inline constexpr size_t kVehMoveMovementVfunc304BOffset = 0x502u;
inline constexpr size_t kVehMoveMovementMinBytes = 0x508u;

inline constexpr size_t kObjectLookupRet1Offset = 0x49Cu;
inline constexpr size_t kObjectLookupRet2Offset = 0x4B0u;
inline constexpr size_t kObjectLookupMinBytes = 0x4B3u;

inline constexpr size_t kIsObjectTypeRet1Offset = 0x037u;
inline constexpr size_t kIsObjectTypeRet2Offset = 0x045u;
inline constexpr size_t kIsObjectTypeMinBytes = 0x048u;

inline constexpr size_t kVehMoveWaitTimerLoadOffset = 0x018u;
inline constexpr size_t kVehMoveWaitTimeoutCmpOffset = 0x027u;
inline constexpr size_t kVehMoveWaitVfunc3A8Offset = 0x082u;
inline constexpr size_t kVehMoveWaitPendingSetOffset = 0x088u;
inline constexpr size_t kVehMoveWaitTimeoutRetOffset = 0x0B0u;
inline constexpr size_t kVehMoveWaitDiv700AOffset = 0x0B1u;
inline constexpr size_t kVehMoveWaitDiv700BOffset = 0x0C4u;
inline constexpr size_t kVehMoveWaitFinalRetOffset = 0x0ECu;
inline constexpr size_t kVehMoveWaitMinBytes = 0x0EDu;

inline constexpr size_t kVehMoveTickDtAccumLoadOffset = 0x0B1u;
inline constexpr size_t kVehMoveTickDtThreshCmpOffset = 0x0BEu;
inline constexpr size_t kVehMoveTickWaitTimerCmpOffset = 0x503u;
inline constexpr size_t kVehMoveTickWaitCallOffset = 0x50Du;
inline constexpr size_t kVehMoveTickMinBytes = 0x512u;

inline constexpr size_t kVehMoveAdvanceSegLoadOffset = 0x0E2u;
inline constexpr size_t kVehMoveAdvanceBackwardCmpOffset = 0x0F3u;
inline constexpr size_t kVehMoveAdvanceMinBytes = 0x0FCu;

inline constexpr size_t kVehMoveInitSegSegStoreOffset = 0x028u;
inline constexpr size_t kVehMoveInitSegBackwardCmpOffset = 0x096u;
inline constexpr size_t kVehMoveInitSegMinBytes = 0x09Fu;

inline constexpr size_t kCharMoveTickDtScaleMulOffset = 0x05Du;
inline constexpr size_t kCharMoveTickFinishTimerLoadOffset = 0x0D6u;
inline constexpr size_t kCharMoveTickRetryTimerLoadOffset = 0x2E8u;
inline constexpr size_t kCharMoveTickTryNextCallOffset = 0x308u;
inline constexpr size_t kCharMoveTickFreePathCallOffset = 0x317u;
inline constexpr size_t kCharMoveTickMinBytes = 0x31Cu;

inline constexpr size_t kCharMoveTryNextGetCurSegCallOffset = 0x039u;
inline constexpr size_t kCharMoveTryNextSegEndCoordsOffset = 0x076u;
inline constexpr size_t kCharMoveTryNextRetryStoreOffset = 0x115u;
inline constexpr size_t kCharMoveTryNextHasMoreSegsCallOffset = 0x132u;
inline constexpr size_t kCharMoveTryNextMinBytes = 0x137u;

// Win32 x86 __thiscall function pointer types matching retail MoveScript & map helper ABI.
using VehMoveTickFn = void(__thiscall*)(void* script, uint32_t dt);
using VehMoveAdvanceFn = uint8_t(__thiscall*)(void* script, uint8_t* changed);
using VehMoveWaitFn = uint8_t(__thiscall*)(void* script);
using VehMoveInitSegFn = uint8_t(__thiscall*)(void* script);
using CharMoveTickFn = void(__thiscall*)(void* script, uint32_t dt);
using CharMoveTryNextSegFn = uint8_t(__thiscall*)(void* script);
using MapObjectLookupFn = void*(__thiscall*)(void* map, int32_t x, int32_t y);
using UnitIsObjectTypeFn = uint8_t(__thiscall*)(void* unit, int32_t type);
using UnitIsMovingVfuncFn = uint8_t(__thiscall*)(void* unit);

struct MoveScriptBindings {
    uintptr_t globalMapPtrAddr = 0;   // .data global Y2K_LS_Path* slot (0x880F88 RU / 0x880F98 EN)
    uintptr_t objectLookupAddr = 0;   // 0x688010 (RU == EN)
    uintptr_t isObjectTypeAddr = 0;   // 0x57E910 (RU == EN)
    uintptr_t vehMoveTickAddr = 0;
    uintptr_t vehMoveMovementAddr = 0;
    uintptr_t vehMoveAdvanceAddr = 0;
    uintptr_t vehMoveWaitAddr = 0;
    uintptr_t vehMoveInitSegAddr = 0;
    uintptr_t charMoveTickAddr = 0;
    uintptr_t charMoveTryNextSegAddr = 0;
};

struct MoveScriptRuntimeHelpers {
    void* const* globalMapPtrSlot = nullptr;
    MapObjectLookupFn objectLookup = nullptr;
    UnitIsObjectTypeFn isObjectType = nullptr;

    bool IsValid() const noexcept {
        return globalMapPtrSlot != nullptr &&
               objectLookup != nullptr &&
               isObjectType != nullptr;
    }
};

// Pure-C++ PE32/.text decoder and cross-checker for MoveScript hooks (RU + EN v1.1.2.178).
// Extracts globalMapPtrAddr, objectLookupAddr, and isObjectTypeAddr from H4 and verifies
// H6 timeout/poll constants, H1/H2 retry & UnitPath cursor contracts, and H3/H5/H7 offsets.
std::optional<MoveScriptBindings> ResolveMoveScriptBindings(
    const uint8_t* textBytes,
    size_t textSize,
    uintptr_t textBaseVa,
    uintptr_t vehMoveTickVa,
    uintptr_t vehMoveMovementVa,
    uintptr_t vehMoveAdvanceVa,
    uintptr_t vehMoveWaitVa,
    uintptr_t vehMoveInitSegVa,
    uintptr_t charMoveTickVa,
    uintptr_t charMoveTryNextSegVa
);

// Converts verified virtual addresses from ResolveMoveScriptBindings into typed runtime pointers.
MoveScriptRuntimeHelpers MakeMoveScriptRuntimeHelpers(const MoveScriptBindings& bindings) noexcept;

// Retail struct accessors (pure C++, zero struct layout mutation).
void* ResolveMoveScriptUnit(const void* script) noexcept;
bool UnitHasRemainingSegments(const void* unit) noexcept;
void* GetCurrentUnitPathSegment(const void* unit, void** outPathPtr = nullptr) noexcept;
bool IsUnitMovingVfunc(void* unit) noexcept;

// Optional blocker ID probe for Vehicle H6 Wait using H4's verified dynamic-occupancy lookup.
uint32_t ProbeSegmentBlockerUnitId(
    void* unit,
    const void* segment,
    const MoveScriptRuntimeHelpers& helpers
) noexcept;

// Transient moving-unit blocker check for Infantry H1/H2 using H4's verified dynamic-occupancy lookup.
bool IsTargetCellBlockedByMovingUnit(
    void* unit,
    const void* unitPath,
    const MoveScriptRuntimeHelpers& helpers
) noexcept;

// Pure-logic MoveScript hook execution helpers (exposed for deterministic unit tests).
uint8_t ExecuteVehMoveInitSegHook(
    void* script,
    const PathfindingConfig& cfg,
    bool isSafeSinglePlayer,
    VehMoveInitSegFn origInitSeg,
    VehicleCoopTracker& tracker
);

uint8_t ExecuteVehMoveAdvanceHook(
    void* script,
    uint8_t* changed,
    const PathfindingConfig& cfg,
    bool isSafeSinglePlayer,
    VehMoveAdvanceFn origAdvance,
    VehicleCoopTracker& tracker
);

uint8_t ExecuteVehMoveWaitHook(
    void* script,
    const PathfindingConfig& cfg,
    bool isSafeSinglePlayer,
    VehMoveWaitFn origWait,
    const MoveScriptRuntimeHelpers& helpers,
    VehicleCoopTracker& tracker
);

void ExecuteVehMoveTickHook(
    void* script,
    uint32_t dt,
    const PathfindingConfig& cfg,
    bool isSafeSinglePlayer,
    VehMoveTickFn origTick,
    VehMoveWaitFn origWait,
    VehicleCoopTracker& tracker
);

uint8_t ExecuteCharMoveTryNextSegHook(
    void* script,
    const PathfindingConfig& cfg,
    bool isSafeSinglePlayer,
    CharMoveTryNextSegFn origTryNextSeg,
    const MoveScriptRuntimeHelpers& helpers,
    InfantryYieldTracker& tracker
);

void ExecuteCharMoveTickHook(
    void* script,
    uint32_t dt,
    const PathfindingConfig& cfg,
    bool isSafeSinglePlayer,
    CharMoveTickFn origTick,
    CharMoveTryNextSegFn origTryNextSeg,
    const MoveScriptRuntimeHelpers& helpers,
    InfantryYieldTracker& tracker
);

// Installs Stage 3 Vehicle (H3/H5/H6/H7) and Infantry (H1/H2) MoveScript hooks (SP guarded).
bool InstallPathfindingMoveScriptPatch(const Config& cfg);

// Removes MoveScript hooks, unregisters mission lifecycle callback, and clears external trackers.
void UninstallPathfindingMoveScriptPatch();

} // namespace bw
