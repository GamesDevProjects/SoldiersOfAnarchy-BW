#include "hook/patch_pathfinding_movescript.h"

#include "common/bw_aob.h"
#include "common/bw_logger.h"
#include "common/bw_signatures.h"
#include "hook/bw_game_state.h"
#include "hook/bw_runtime.h"
#include "hook/patch_active_pause.h"

#include <MinHook.h>
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <limits>

namespace bw {

namespace {

inline uint8_t ReadU8(const void* base, size_t offset) noexcept {
    uint8_t value = 0;
    std::memcpy(&value, static_cast<const uint8_t*>(base) + offset, sizeof(value));
    return value;
}

inline int32_t ReadI32(const void* base, size_t offset) noexcept {
    int32_t value = 0;
    std::memcpy(&value, static_cast<const uint8_t*>(base) + offset, sizeof(value));
    return value;
}

inline void WriteI32(void* base, size_t offset, int32_t value) noexcept {
    std::memcpy(static_cast<uint8_t*>(base) + offset, &value, sizeof(value));
}

inline uint32_t ReadU32(const void* base, size_t offset) noexcept {
    uint32_t value = 0;
    std::memcpy(&value, static_cast<const uint8_t*>(base) + offset, sizeof(value));
    return value;
}

inline void WriteU32(void* base, size_t offset, uint32_t value) noexcept {
    std::memcpy(static_cast<uint8_t*>(base) + offset, &value, sizeof(value));
}

inline float ReadF32(const void* base, size_t offset) noexcept {
    float value = 0.0f;
    std::memcpy(&value, static_cast<const uint8_t*>(base) + offset, sizeof(value));
    return value;
}

inline uintptr_t ReadUptr(const void* base, size_t offset) noexcept {
    uintptr_t value = 0;
    std::memcpy(&value, static_cast<const uint8_t*>(base) + offset, sizeof(value));
    return value;
}

inline void* ReadPtr(const void* base, size_t offset) noexcept {
    void* value = nullptr;
    std::memcpy(&value, static_cast<const uint8_t*>(base) + offset, sizeof(value));
    return value;
}

inline bool MatchBytesAt(
    const uint8_t* buf,
    size_t bufSize,
    size_t offset,
    const uint8_t* expected,
    size_t expectedSize
) noexcept {
    if (!buf || offset > bufSize || expectedSize > (bufSize - offset)) {
        return false;
    }
    return std::memcmp(buf + offset, expected, expectedSize) == 0;
}

inline std::optional<uintptr_t> DecodeMovEcxFromAbs32(
    const uint8_t* buf,
    size_t bufSize,
    size_t offset
) noexcept {
    if (!buf || offset > bufSize || 6u > (bufSize - offset)) {
        return std::nullopt;
    }
    if (buf[offset] != 0x8Bu || buf[offset + 1u] != 0x0Du) {
        return std::nullopt;
    }
    uint32_t absAddr = 0;
    std::memcpy(&absAddr, buf + offset + 2u, sizeof(absAddr));
    if (absAddr == 0u) {
        return std::nullopt;
    }
    return static_cast<uintptr_t>(absAddr);
}

inline int32_t ClampU32ToI32(uint32_t value) noexcept {
    constexpr uint32_t kMaxI32 = static_cast<uint32_t>(std::numeric_limits<int32_t>::max());
    return static_cast<int32_t>(std::min(value, kMaxI32));
}

inline int32_t ComputeScaledDtMs(uint32_t dt, float dtScale) noexcept {
    if (dt == 0u || !std::isfinite(dtScale) || dtScale <= 0.0f) {
        return 0;
    }
    const double raw = static_cast<double>(dt) * static_cast<double>(dtScale);
    if (!std::isfinite(raw) || raw <= 0.0) {
        return 0;
    }
    constexpr double kMaxI32 = static_cast<double>(std::numeric_limits<int32_t>::max());
    return static_cast<int32_t>(std::min(raw, kMaxI32));
}

class ScopedBoolFlag final {
public:
    explicit ScopedBoolFlag(bool& slot) noexcept : slot_(slot), prev_(slot) {
        slot_ = true;
    }
    ~ScopedBoolFlag() noexcept {
        slot_ = prev_;
    }

    ScopedBoolFlag(const ScopedBoolFlag&) = delete;
    ScopedBoolFlag& operator=(const ScopedBoolFlag&) = delete;

private:
    bool& slot_;
    bool prev_;
};

void* LookupDynamicBlockerUnit(
    void* unit,
    const void* segment,
    const MoveScriptRuntimeHelpers& helpers
) noexcept {
    if (!unit || !segment || !helpers.IsValid()) {
        return nullptr;
    }

    const float endX = ReadF32(segment, kSegmentEndXOffset);
    const float endY = ReadF32(segment, kSegmentEndYOffset);
    if (!std::isfinite(endX) || !std::isfinite(endY)) {
        return nullptr;
    }
    constexpr float kMaxCoord = 1000000.0f;
    if (endX < 0.0f || endY < 0.0f || endX >= kMaxCoord || endY >= kMaxCoord) {
        return nullptr;
    }

    const int32_t gx = static_cast<int32_t>(endX);
    const int32_t gy = static_cast<int32_t>(endY);

    void* const map = *helpers.globalMapPtrSlot;
    if (!map) {
        return nullptr;
    }

    const int32_t mapW = ReadI32(map, kMapWalkWidthOffset);
    const int32_t mapH = ReadI32(map, kMapWalkHeightOffset);
    const auto* const grid = static_cast<const uint32_t*>(ReadPtr(map, kMapWalkGridOffset));
    if (!grid || mapW <= 0 || mapH <= 0 || gx < 0 || gx >= mapW || gy < 0 || gy >= mapH) {
        return nullptr;
    }

    const size_t cellIdx =
        static_cast<size_t>(gy) * static_cast<size_t>(mapW) + static_cast<size_t>(gx);
    if ((grid[cellIdx] & kWalkGridDynamicMask) == 0u) {
        return nullptr;
    }

    void* const mapObj = helpers.objectLookup(map, gx, gy);
    if (!mapObj) {
        return nullptr;
    }

    void* const blocker = ReadPtr(mapObj, kMapObjectUnitOffset);
    if (!blocker || blocker == unit) {
        return nullptr;
    }
    return blocker;
}

thread_local bool t_inManagedInfantryProbe = false;
thread_local bool t_inVanillaInfantryReroute = false;

std::atomic<bool> g_installed{false};
PathfindingConfig g_pathConfig{};
MoveScriptRuntimeHelpers g_runtimeHelpers{};
VehicleCoopTracker g_vehicleTracker{};
InfantryYieldTracker g_infantryTracker{};
bool g_missionCallbackRegistered = false;

void* g_vehTickTarget = nullptr;
void* g_vehAdvanceTarget = nullptr;
void* g_vehWaitTarget = nullptr;
void* g_vehInitSegTarget = nullptr;
void* g_charTickTarget = nullptr;
void* g_charTryNextSegTarget = nullptr;

std::atomic<VehMoveTickFn> g_origVehTick{nullptr};
std::atomic<VehMoveAdvanceFn> g_origVehAdvance{nullptr};
std::atomic<VehMoveWaitFn> g_origVehWait{nullptr};
std::atomic<VehMoveInitSegFn> g_origVehInitSeg{nullptr};
std::atomic<CharMoveTickFn> g_origCharTick{nullptr};
std::atomic<CharMoveTryNextSegFn> g_origCharTryNextSeg{nullptr};

void OnMoveScriptMissionLifecycle(void* previousMission, void* currentMission) {
    if (previousMission != nullptr && previousMission != currentMission) {
        g_vehicleTracker.Clear();
        g_infantryTracker.Clear();
    }
}

void __fastcall HookedVehMoveTick(void* script, void* /*edx*/, uint32_t dt) {
    ExecuteVehMoveTickHook(
        script,
        dt,
        g_pathConfig,
        IsSafeSinglePlayerSession(),
        g_origVehTick.load(std::memory_order_acquire),
        g_origVehWait.load(std::memory_order_acquire),
        g_vehicleTracker
    );
}

uint8_t __fastcall HookedVehMoveAdvance(void* script, void* /*edx*/, uint8_t* changed) {
    return ExecuteVehMoveAdvanceHook(
        script,
        changed,
        g_pathConfig,
        IsSafeSinglePlayerSession(),
        g_origVehAdvance.load(std::memory_order_acquire),
        g_vehicleTracker
    );
}

uint8_t __fastcall HookedVehMoveWait(void* script, void* /*edx*/) {
    return ExecuteVehMoveWaitHook(
        script,
        g_pathConfig,
        IsSafeSinglePlayerSession(),
        g_origVehWait.load(std::memory_order_acquire),
        g_runtimeHelpers,
        g_vehicleTracker
    );
}

uint8_t __fastcall HookedVehMoveInitSeg(void* script, void* /*edx*/) {
    return ExecuteVehMoveInitSegHook(
        script,
        g_pathConfig,
        IsSafeSinglePlayerSession(),
        g_origVehInitSeg.load(std::memory_order_acquire),
        g_vehicleTracker
    );
}

void __fastcall HookedCharMoveTick(void* script, void* /*edx*/, uint32_t dt) {
    ExecuteCharMoveTickHook(
        script,
        dt,
        g_pathConfig,
        IsSafeSinglePlayerSession(),
        g_origCharTick.load(std::memory_order_acquire),
        g_origCharTryNextSeg.load(std::memory_order_acquire),
        g_runtimeHelpers,
        g_infantryTracker
    );
}

uint8_t __fastcall HookedCharMoveTryNextSeg(void* script, void* /*edx*/) {
    return ExecuteCharMoveTryNextSegHook(
        script,
        g_pathConfig,
        IsSafeSinglePlayerSession(),
        g_origCharTryNextSeg.load(std::memory_order_acquire),
        g_runtimeHelpers,
        g_infantryTracker
    );
}

} // namespace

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
) {
    if (!textBytes || textSize == 0) {
        return std::nullopt;
    }

    auto viewAtVa = [&](uintptr_t va, size_t minBytes, const uint8_t*& outPtr, size_t& outAvail) -> bool {
        if (va < textBaseVa) {
            return false;
        }
        const size_t offset = static_cast<size_t>(va - textBaseVa);
        if (offset > textSize || minBytes > (textSize - offset)) {
            return false;
        }
        outPtr = textBytes + offset;
        outAvail = textSize - offset;
        return true;
    };

    // 1. Verify H4 (VehMove::Movement) and decode globalMapPtrAddr, objectLookupAddr, isObjectTypeAddr.
    const uint8_t* h4Ptr = nullptr;
    size_t h4Avail = 0;
    if (!viewAtVa(vehMoveMovementVa, kVehMoveMovementMinBytes, h4Ptr, h4Avail)) {
        return std::nullopt;
    }

    static constexpr uint8_t kH4GridLoads[6] = {0x8B, 0x79, 0x24, 0x8B, 0x49, 0x2C};
    static constexpr uint8_t kH4DynMaskTest[5] = {0xF6, 0x44, 0xB9, 0x01, 0x0F}; // dynamic mask 0x00000F00
    static constexpr uint8_t kH4BlockerLoad[3] = {0x8B, 0x70, 0x5C};             // mov esi, [eax+0x5C]
    static constexpr uint8_t kH4Type4Setup[4] = {0x6A, 0x04, 0x8B, 0xCE};        // push 4; mov ecx, esi
    static constexpr uint8_t kH4Vfunc304A[6] = {0xFF, 0x90, 0x04, 0x03, 0x00, 0x00};
    static constexpr uint8_t kH4Vfunc304B[6] = {0xFF, 0x92, 0x04, 0x03, 0x00, 0x00};

    const auto mapPtr1 = DecodeMovEcxFromAbs32(h4Ptr, h4Avail, kVehMoveMovementMapLoad1Offset);
    const auto mapPtr2 = DecodeMovEcxFromAbs32(h4Ptr, h4Avail, kVehMoveMovementMapLoad2Offset);
    if (!mapPtr1 || !mapPtr2 || *mapPtr1 != *mapPtr2) {
        return std::nullopt;
    }

    if (!MatchBytesAt(h4Ptr, h4Avail, kVehMoveMovementGridCheckOffset, kH4GridLoads, sizeof(kH4GridLoads)) ||
        !MatchBytesAt(h4Ptr, h4Avail, kVehMoveMovementDynMaskTestOffset, kH4DynMaskTest, sizeof(kH4DynMaskTest)) ||
        !MatchBytesAt(h4Ptr, h4Avail, kVehMoveMovementBlockerLoadOffset, kH4BlockerLoad, sizeof(kH4BlockerLoad)) ||
        !MatchBytesAt(h4Ptr, h4Avail, kVehMoveMovementIsType4SetupOffset, kH4Type4Setup, sizeof(kH4Type4Setup)) ||
        !MatchBytesAt(h4Ptr, h4Avail, kVehMoveMovementVfunc304AOffset, kH4Vfunc304A, sizeof(kH4Vfunc304A)) ||
        !MatchBytesAt(h4Ptr, h4Avail, kVehMoveMovementVfunc304BOffset, kH4Vfunc304B, sizeof(kH4Vfunc304B))) {
        return std::nullopt;
    }

    const auto objLookupAddr = DecodeRel32CallTarget(
        h4Ptr + kVehMoveMovementObjLookupCallOffset,
        h4Avail - kVehMoveMovementObjLookupCallOffset,
        vehMoveMovementVa + kVehMoveMovementObjLookupCallOffset
    );
    const auto isType1 = DecodeRel32CallTarget(
        h4Ptr + kVehMoveMovementIsTypeCall1Offset,
        h4Avail - kVehMoveMovementIsTypeCall1Offset,
        vehMoveMovementVa + kVehMoveMovementIsTypeCall1Offset
    );
    const auto isType2 = DecodeRel32CallTarget(
        h4Ptr + kVehMoveMovementIsTypeCall2Offset,
        h4Avail - kVehMoveMovementIsTypeCall2Offset,
        vehMoveMovementVa + kVehMoveMovementIsTypeCall2Offset
    );
    if (!objLookupAddr || !isType1 || !isType2 || *isType1 != *isType2) {
        return std::nullopt;
    }

    // 2. Verify decoded objectLookupFn (0x688010, __thiscall(int32_t x, int32_t y), ret 8).
    const uint8_t* objLookupPtr = nullptr;
    size_t objLookupAvail = 0;
    if (!viewAtVa(*objLookupAddr, kObjectLookupMinBytes, objLookupPtr, objLookupAvail)) {
        return std::nullopt;
    }
    static constexpr uint8_t kObjLookupPrologue[12] = {
        0x83, 0xEC, 0x10, 0x8B, 0x44, 0x24, 0x18, 0x53, 0x99, 0x83, 0xE2, 0x0F
    };
    static constexpr uint8_t kRet8[3] = {0xC2, 0x08, 0x00};
    if (!MatchBytesAt(objLookupPtr, objLookupAvail, 0x000u, kObjLookupPrologue, sizeof(kObjLookupPrologue)) ||
        !MatchBytesAt(objLookupPtr, objLookupAvail, kObjectLookupRet1Offset, kRet8, sizeof(kRet8)) ||
        !MatchBytesAt(objLookupPtr, objLookupAvail, kObjectLookupRet2Offset, kRet8, sizeof(kRet8))) {
        return std::nullopt;
    }

    // 3. Verify decoded isObjectTypeFn (0x57E910, __thiscall(int32_t type), ret 4).
    const uint8_t* isTypePtr = nullptr;
    size_t isTypeAvail = 0;
    if (!viewAtVa(*isType1, kIsObjectTypeMinBytes, isTypePtr, isTypeAvail)) {
        return std::nullopt;
    }
    static constexpr uint8_t kIsTypePrologue[8] = {
        0x56, 0x8B, 0x74, 0x24, 0x08, 0x83, 0xFE, 0x05
    };
    static constexpr uint8_t kRet4[3] = {0xC2, 0x04, 0x00};
    if (!MatchBytesAt(isTypePtr, isTypeAvail, 0x000u, kIsTypePrologue, sizeof(kIsTypePrologue)) ||
        !MatchBytesAt(isTypePtr, isTypeAvail, kIsObjectTypeRet1Offset, kRet4, sizeof(kRet4)) ||
        !MatchBytesAt(isTypePtr, isTypeAvail, kIsObjectTypeRet2Offset, kRet4, sizeof(kRet4))) {
        return std::nullopt;
    }

    // 4. Verify H6 (VehMove::Wait): cmp ecx, 0x1F40 (8000ms), /700 magic 0x5D9F7391,
    //    stock timeout vfunc_3A8 + pendingPath=1, and 0-arg ret.
    const uint8_t* h6Ptr = nullptr;
    size_t h6Avail = 0;
    if (!viewAtVa(vehMoveWaitVa, kVehMoveWaitMinBytes, h6Ptr, h6Avail)) {
        return std::nullopt;
    }
    static constexpr uint8_t kH6TimersLoad[12] = {
        0x8B, 0xBE, 0x9C, 0x00, 0x00, 0x00,
        0x8B, 0x86, 0xB0, 0x00, 0x00, 0x00
    };
    static constexpr uint8_t kH6TimeoutCmp[6] = {0x81, 0xF9, 0x40, 0x1F, 0x00, 0x00}; // cmp ecx, 8000
    static constexpr uint8_t kH6Vfunc3A8[6] = {0xFF, 0x92, 0xA8, 0x03, 0x00, 0x00};
    static constexpr uint8_t kH6PendingSet[7] = {0xC6, 0x86, 0xB5, 0x00, 0x00, 0x00, 0x01};
    static constexpr uint8_t kH6Div700Magic[5] = {0xB8, 0x91, 0x73, 0x9F, 0x5D};     // mov eax, 0x5D9F7391
    static constexpr uint8_t kRet0[1] = {0xC3};

    if (!MatchBytesAt(h6Ptr, h6Avail, kVehMoveWaitTimerLoadOffset, kH6TimersLoad, sizeof(kH6TimersLoad)) ||
        !MatchBytesAt(h6Ptr, h6Avail, kVehMoveWaitTimeoutCmpOffset, kH6TimeoutCmp, sizeof(kH6TimeoutCmp)) ||
        !MatchBytesAt(h6Ptr, h6Avail, kVehMoveWaitVfunc3A8Offset, kH6Vfunc3A8, sizeof(kH6Vfunc3A8)) ||
        !MatchBytesAt(h6Ptr, h6Avail, kVehMoveWaitPendingSetOffset, kH6PendingSet, sizeof(kH6PendingSet)) ||
        !MatchBytesAt(h6Ptr, h6Avail, kVehMoveWaitTimeoutRetOffset, kRet0, sizeof(kRet0)) ||
        !MatchBytesAt(h6Ptr, h6Avail, kVehMoveWaitDiv700AOffset, kH6Div700Magic, sizeof(kH6Div700Magic)) ||
        !MatchBytesAt(h6Ptr, h6Avail, kVehMoveWaitDiv700BOffset, kH6Div700Magic, sizeof(kH6Div700Magic)) ||
        !MatchBytesAt(h6Ptr, h6Avail, kVehMoveWaitFinalRetOffset, kRet0, sizeof(kRet0))) {
        return std::nullopt;
    }

    // 5. Verify H3 (VehMove::Tick): dtAccum >= 20, waitTimer check, and direct call to H6.
    const uint8_t* h3Ptr = nullptr;
    size_t h3Avail = 0;
    if (!viewAtVa(vehMoveTickVa, kVehMoveTickMinBytes, h3Ptr, h3Avail)) {
        return std::nullopt;
    }
    static constexpr uint8_t kH3DtAccumLoad[6] = {0x8B, 0x8E, 0xB0, 0x00, 0x00, 0x00};
    static constexpr uint8_t kH3DtThreshCmp[3] = {0x83, 0xF8, 0x14};
    static constexpr uint8_t kH3WaitTimerCmp[6] = {0x39, 0x9E, 0x9C, 0x00, 0x00, 0x00};
    const auto h3WaitTarget = DecodeRel32CallTarget(
        h3Ptr + kVehMoveTickWaitCallOffset,
        h3Avail - kVehMoveTickWaitCallOffset,
        vehMoveTickVa + kVehMoveTickWaitCallOffset
    );
    if (!MatchBytesAt(h3Ptr, h3Avail, kVehMoveTickDtAccumLoadOffset, kH3DtAccumLoad, sizeof(kH3DtAccumLoad)) ||
        !MatchBytesAt(h3Ptr, h3Avail, kVehMoveTickDtThreshCmpOffset, kH3DtThreshCmp, sizeof(kH3DtThreshCmp)) ||
        !MatchBytesAt(h3Ptr, h3Avail, kVehMoveTickWaitTimerCmpOffset, kH3WaitTimerCmp, sizeof(kH3WaitTimerCmp)) ||
        !h3WaitTarget || *h3WaitTarget != vehMoveWaitVa) {
        return std::nullopt;
    }

    // 6. Verify H5 (VehMove::Advance) & H7 (VehMove::InitSeg) segment + backward field offsets.
    const uint8_t* h5Ptr = nullptr;
    size_t h5Avail = 0;
    if (!viewAtVa(vehMoveAdvanceVa, kVehMoveAdvanceMinBytes, h5Ptr, h5Avail)) {
        return std::nullopt;
    }
    static constexpr uint8_t kH5SegLoad[6] = {0x8B, 0x86, 0xC0, 0x00, 0x00, 0x00};
    static constexpr uint8_t kH5BackwardCmp[9] = {0x8A, 0x97, 0x2D, 0x03, 0x00, 0x00, 0x3A, 0x50, 0x24};
    if (!MatchBytesAt(h5Ptr, h5Avail, kVehMoveAdvanceSegLoadOffset, kH5SegLoad, sizeof(kH5SegLoad)) ||
        !MatchBytesAt(h5Ptr, h5Avail, kVehMoveAdvanceBackwardCmpOffset, kH5BackwardCmp, sizeof(kH5BackwardCmp))) {
        return std::nullopt;
    }

    const uint8_t* h7Ptr = nullptr;
    size_t h7Avail = 0;
    if (!viewAtVa(vehMoveInitSegVa, kVehMoveInitSegMinBytes, h7Ptr, h7Avail)) {
        return std::nullopt;
    }
    static constexpr uint8_t kH7SegStore[6] = {0x89, 0x86, 0xC0, 0x00, 0x00, 0x00};
    static constexpr uint8_t kH7BackwardCmp[9] = {0x8A, 0x97, 0x2D, 0x03, 0x00, 0x00, 0x3A, 0x51, 0x24};
    if (!MatchBytesAt(h7Ptr, h7Avail, kVehMoveInitSegSegStoreOffset, kH7SegStore, sizeof(kH7SegStore)) ||
        !MatchBytesAt(h7Ptr, h7Avail, kVehMoveInitSegBackwardCmpOffset, kH7BackwardCmp, sizeof(kH7BackwardCmp))) {
        return std::nullopt;
    }

    // 7. Verify H1 (CharMove::Tick): +0xE4 dtScale, +0xF4 finishTimer, +0xF0 retryTimer,
    //    direct call to H2 (CharMove::TryNextSeg), and valid free-path call target.
    const uint8_t* h1Ptr = nullptr;
    size_t h1Avail = 0;
    if (!viewAtVa(charMoveTickVa, kCharMoveTickMinBytes, h1Ptr, h1Avail)) {
        return std::nullopt;
    }
    static constexpr uint8_t kH1DtScaleMul[6] = {0xD8, 0x8E, 0xE4, 0x00, 0x00, 0x00};
    static constexpr uint8_t kH1FinishLoad[6] = {0x8B, 0x86, 0xF4, 0x00, 0x00, 0x00};
    static constexpr uint8_t kH1RetryLoad[8] = {0x8B, 0x86, 0xF0, 0x00, 0x00, 0x00, 0x85, 0xC0};
    const auto h1TryNextTarget = DecodeRel32CallTarget(
        h1Ptr + kCharMoveTickTryNextCallOffset,
        h1Avail - kCharMoveTickTryNextCallOffset,
        charMoveTickVa + kCharMoveTickTryNextCallOffset
    );
    const auto h1FreePathTarget = DecodeRel32CallTarget(
        h1Ptr + kCharMoveTickFreePathCallOffset,
        h1Avail - kCharMoveTickFreePathCallOffset,
        charMoveTickVa + kCharMoveTickFreePathCallOffset
    );
    const uint8_t* freePathPtr = nullptr;
    size_t freePathAvail = 0;
    if (!MatchBytesAt(h1Ptr, h1Avail, kCharMoveTickDtScaleMulOffset, kH1DtScaleMul, sizeof(kH1DtScaleMul)) ||
        !MatchBytesAt(h1Ptr, h1Avail, kCharMoveTickFinishTimerLoadOffset, kH1FinishLoad, sizeof(kH1FinishLoad)) ||
        !MatchBytesAt(h1Ptr, h1Avail, kCharMoveTickRetryTimerLoadOffset, kH1RetryLoad, sizeof(kH1RetryLoad)) ||
        !h1TryNextTarget || *h1TryNextTarget != charMoveTryNextSegVa ||
        !h1FreePathTarget || !viewAtVa(*h1FreePathTarget, 1u, freePathPtr, freePathAvail)) {
        return std::nullopt;
    }

    // 8. Verify H2 (CharMove::TryNextSeg): UnitPath cursor (+0x0C current, +0x08 end),
    //    Segment endX/endY (+0x18/+0x1C), and +0xF0 retry countdown write.
    const uint8_t* h2Ptr = nullptr;
    size_t h2Avail = 0;
    if (!viewAtVa(charMoveTryNextSegVa, kCharMoveTryNextMinBytes, h2Ptr, h2Avail)) {
        return std::nullopt;
    }
    static constexpr uint8_t kH2SegEndCoords[12] = {
        0xD9, 0x45, 0x18, 0xD9, 0x5E, 0x54,
        0xD9, 0x45, 0x1C, 0xD9, 0x5E, 0x58
    };
    static constexpr uint8_t kH2RetryStore[6] = {0x89, 0x8F, 0xF0, 0x00, 0x00, 0x00};
    const auto h2GetCurSegTarget = DecodeRel32CallTarget(
        h2Ptr + kCharMoveTryNextGetCurSegCallOffset,
        h2Avail - kCharMoveTryNextGetCurSegCallOffset,
        charMoveTryNextSegVa + kCharMoveTryNextGetCurSegCallOffset
    );
    const auto h2HasMoreSegsTarget = DecodeRel32CallTarget(
        h2Ptr + kCharMoveTryNextHasMoreSegsCallOffset,
        h2Avail - kCharMoveTryNextHasMoreSegsCallOffset,
        charMoveTryNextSegVa + kCharMoveTryNextHasMoreSegsCallOffset
    );
    if (!MatchBytesAt(h2Ptr, h2Avail, kCharMoveTryNextSegEndCoordsOffset, kH2SegEndCoords, sizeof(kH2SegEndCoords)) ||
        !MatchBytesAt(h2Ptr, h2Avail, kCharMoveTryNextRetryStoreOffset, kH2RetryStore, sizeof(kH2RetryStore)) ||
        !h2GetCurSegTarget || !h2HasMoreSegsTarget) {
        return std::nullopt;
    }

    const uint8_t* getCurSegPtr = nullptr;
    size_t getCurSegAvail = 0;
    const uint8_t* hasMoreSegsPtr = nullptr;
    size_t hasMoreSegsAvail = 0;
    static constexpr uint8_t kGetCurSegBytes[4] = {0x8B, 0x41, 0x0C, 0xC3};
    static constexpr uint8_t kHasMoreSegsBytes[6] = {0x8B, 0x41, 0x0C, 0x8B, 0x51, 0x08};
    if (!viewAtVa(*h2GetCurSegTarget, sizeof(kGetCurSegBytes), getCurSegPtr, getCurSegAvail) ||
        !MatchBytesAt(getCurSegPtr, getCurSegAvail, 0x000u, kGetCurSegBytes, sizeof(kGetCurSegBytes)) ||
        !viewAtVa(*h2HasMoreSegsTarget, sizeof(kHasMoreSegsBytes), hasMoreSegsPtr, hasMoreSegsAvail) ||
        !MatchBytesAt(hasMoreSegsPtr, hasMoreSegsAvail, 0x000u, kHasMoreSegsBytes, sizeof(kHasMoreSegsBytes))) {
        return std::nullopt;
    }

    MoveScriptBindings bindings{};
    bindings.globalMapPtrAddr = *mapPtr1;
    bindings.objectLookupAddr = *objLookupAddr;
    bindings.isObjectTypeAddr = *isType1;
    bindings.vehMoveTickAddr = vehMoveTickVa;
    bindings.vehMoveMovementAddr = vehMoveMovementVa;
    bindings.vehMoveAdvanceAddr = vehMoveAdvanceVa;
    bindings.vehMoveWaitAddr = vehMoveWaitVa;
    bindings.vehMoveInitSegAddr = vehMoveInitSegVa;
    bindings.charMoveTickAddr = charMoveTickVa;
    bindings.charMoveTryNextSegAddr = charMoveTryNextSegVa;
    return bindings;
}

MoveScriptRuntimeHelpers MakeMoveScriptRuntimeHelpers(const MoveScriptBindings& bindings) noexcept {
    MoveScriptRuntimeHelpers helpers{};
    helpers.globalMapPtrSlot = reinterpret_cast<void* const*>(bindings.globalMapPtrAddr);
    helpers.objectLookup = reinterpret_cast<MapObjectLookupFn>(bindings.objectLookupAddr);
    helpers.isObjectType = reinterpret_cast<UnitIsObjectTypeFn>(bindings.isObjectTypeAddr);
    return helpers;
}

void* ResolveMoveScriptUnit(const void* script) noexcept {
    if (!script) {
        return nullptr;
    }
    const uintptr_t owner = ReadUptr(script, kMoveScriptOwnerOffset);
    if (owner <= kMoveScriptOwnerToUnitDelta) {
        return nullptr;
    }
    return reinterpret_cast<void*>(owner - kMoveScriptOwnerToUnitDelta);
}

void* GetCurrentUnitPathSegment(const void* unit, void** outPathPtr) noexcept {
    if (outPathPtr) {
        *outPathPtr = nullptr;
    }
    if (!unit) {
        return nullptr;
    }
    void* const path = ReadPtr(unit, kUnitPathPtrOffset);
    if (!path) {
        return nullptr;
    }
    if (outPathPtr) {
        *outPathPtr = path;
    }
    const uintptr_t begin = ReadUptr(path, kUnitPathBeginOffset);
    const uintptr_t end = ReadUptr(path, kUnitPathEndOffset);
    const uintptr_t current = ReadUptr(path, kUnitPathCurrentOffset);
    constexpr uintptr_t kFailedSentinel = static_cast<uintptr_t>(-1);
    if (begin == 0u || begin == kFailedSentinel || current == 0u || current == kFailedSentinel || current >= end) {
        return nullptr;
    }
    return reinterpret_cast<void*>(current);
}

bool UnitHasRemainingSegments(const void* unit) noexcept {
    return GetCurrentUnitPathSegment(unit, nullptr) != nullptr;
}

bool IsUnitMovingVfunc(void* unit) noexcept {
    if (!unit) {
        return false;
    }
    const auto* const vtable = *reinterpret_cast<const uintptr_t* const*>(unit);
    if (!vtable) {
        return false;
    }
    const auto fn =
        reinterpret_cast<UnitIsMovingVfuncFn>(vtable[kUnitVtableIsMovingOffset / sizeof(uintptr_t)]);
    return fn != nullptr && fn(unit) != 0u;
}

uint32_t ProbeSegmentBlockerUnitId(
    void* unit,
    const void* segment,
    const MoveScriptRuntimeHelpers& helpers
) noexcept {
    void* const blocker = LookupDynamicBlockerUnit(unit, segment, helpers);
    if (!blocker) {
        return 0u;
    }
    return ReadU32(blocker, kUnitObjectIdOffset);
}

bool IsTargetCellBlockedByMovingUnit(
    void* unit,
    const void* unitPath,
    const MoveScriptRuntimeHelpers& helpers
) noexcept {
    if (!unit || !unitPath || !helpers.IsValid()) {
        return false;
    }

    const uintptr_t begin = ReadUptr(unitPath, kUnitPathBeginOffset);
    const uintptr_t end = ReadUptr(unitPath, kUnitPathEndOffset);
    const uintptr_t current = ReadUptr(unitPath, kUnitPathCurrentOffset);
    constexpr uintptr_t kFailedSentinel = static_cast<uintptr_t>(-1);
    if (begin == 0u || begin == kFailedSentinel || current == 0u || current == kFailedSentinel || current >= end) {
        return false;
    }

    void* const blocker =
        LookupDynamicBlockerUnit(unit, reinterpret_cast<const void*>(current), helpers);
    if (!blocker) {
        return false;
    }

    const bool isUnitType =
        (helpers.isObjectType(blocker, 0) != 0u) || (helpers.isObjectType(blocker, 4) != 0u);
    if (!isUnitType) {
        return false;
    }

    return IsUnitMovingVfunc(blocker);
}

uint8_t ExecuteVehMoveInitSegHook(
    void* script,
    const PathfindingConfig& cfg,
    bool isSafeSinglePlayer,
    VehMoveInitSegFn origInitSeg,
    VehicleCoopTracker& tracker
) {
    if (!script || !isSafeSinglePlayer || !cfg.enabled) {
        return origInitSeg ? origInitSeg(script) : 0u;
    }

    void* const unitBefore = ResolveMoveScriptUnit(script);
    const bool prevBackward =
        unitBefore != nullptr && (ReadU8(unitBefore, kUnitBackwardOffset) != 0u);

    const uint8_t ret = origInitSeg ? origInitSeg(script) : 0u;

    void* const unitAfter = ResolveMoveScriptUnit(script);
    if (unitAfter != nullptr) {
        const uint32_t unitId = ReadU32(unitAfter, kUnitObjectIdOffset);
        const bool newBackward = ReadU8(unitAfter, kUnitBackwardOffset) != 0u;
        const uintptr_t segPtr = ReadUptr(script, kVehMoveCurrentSegOffset);
        tracker.OnSegmentTransition(
            reinterpret_cast<uintptr_t>(script),
            unitId,
            prevBackward,
            newBackward,
            segPtr
        );
    }

    return ret;
}

uint8_t ExecuteVehMoveAdvanceHook(
    void* script,
    uint8_t* changed,
    const PathfindingConfig& cfg,
    bool isSafeSinglePlayer,
    VehMoveAdvanceFn origAdvance,
    VehicleCoopTracker& tracker
) {
    if (!script || !isSafeSinglePlayer || !cfg.enabled) {
        return origAdvance ? origAdvance(script, changed) : 0u;
    }

    void* const unitBefore = ResolveMoveScriptUnit(script);
    const bool prevBackward =
        unitBefore != nullptr && (ReadU8(unitBefore, kUnitBackwardOffset) != 0u);

    const uint8_t ret = origAdvance ? origAdvance(script, changed) : 0u;

    void* const unitAfter = ResolveMoveScriptUnit(script);
    if (unitAfter != nullptr) {
        const uint32_t unitId = ReadU32(unitAfter, kUnitObjectIdOffset);
        const bool newBackward = ReadU8(unitAfter, kUnitBackwardOffset) != 0u;
        const uintptr_t segPtr = ReadUptr(script, kVehMoveCurrentSegOffset);
        tracker.OnSegmentTransition(
            reinterpret_cast<uintptr_t>(script),
            unitId,
            prevBackward,
            newBackward,
            segPtr
        );
    }

    return ret;
}

uint8_t ExecuteVehMoveWaitHook(
    void* script,
    const PathfindingConfig& cfg,
    bool isSafeSinglePlayer,
    VehMoveWaitFn origWait,
    const MoveScriptRuntimeHelpers& helpers,
    VehicleCoopTracker& tracker
) {
    if (!script || !isSafeSinglePlayer || !cfg.enabled) {
        return origWait ? origWait(script) : 0u;
    }

    void* const unit = ResolveMoveScriptUnit(script);
    if (!unit) {
        return origWait ? origWait(script) : 0u;
    }

    const uint32_t unitId = ReadU32(unit, kUnitObjectIdOffset);
    const int32_t waitTimer = ReadI32(script, kVehMoveWaitTimerOffset);
    const uint32_t dtAccum = ReadU32(script, kVehMoveDtAccumOffset);

    const void* seg = GetCurrentUnitPathSegment(unit, nullptr);
    const uint32_t blockerUnitId = seg ? ProbeSegmentBlockerUnitId(unit, seg, helpers) : 0u;

    const WaitStepDecision decision = tracker.EvaluateWaitStep(
        reinterpret_cast<uintptr_t>(script),
        unitId,
        waitTimer,
        ClampU32ToI32(dtAccum),
        cfg.vehicleWaitTimeoutMs,
        cfg.deadlockStagger,
        blockerUnitId
    );

    switch (decision.action) {
        case WaitStepAction::TriggerTimeout: {
            // Delegate cleanly to retail H6 stock timeout branch (newTimer > 8000 ->
            // RequestPath + balanced vfunc_3A8(false) + full field reset).
            const int32_t forcedTimer = (dtAccum == 0u)
                ? (kVehMoveRetailTimeoutThresholdMs + 1)
                : kVehMoveRetailTimeoutThresholdMs;
            WriteI32(script, kVehMoveWaitTimerOffset, forcedTimer);
            return origWait ? origWait(script) : 0u;
        }
        case WaitStepAction::ProbeNow: {
            WriteI32(script, kVehMoveWaitTimerOffset, decision.newWaitTimerMs);
            return 1u;
        }
        case WaitStepAction::SkipProbe:
        default: {
            WriteI32(script, kVehMoveWaitTimerOffset, decision.newWaitTimerMs);
            WriteU32(script, kVehMoveDtAccumOffset, 0u);
            return 0u;
        }
    }
}

void ExecuteVehMoveTickHook(
    void* script,
    uint32_t dt,
    const PathfindingConfig& cfg,
    bool isSafeSinglePlayer,
    VehMoveTickFn origTick,
    VehMoveWaitFn origWait,
    VehicleCoopTracker& tracker
) {
    if (!script || !isSafeSinglePlayer || !cfg.enabled) {
        if (origTick) {
            origTick(script, dt);
        }
        return;
    }

    void* const unit = ResolveMoveScriptUnit(script);
    if (!unit) {
        if (origTick) {
            origTick(script, dt);
        }
        return;
    }

    const uint32_t unitId = ReadU32(unit, kUnitObjectIdOffset);
    const float posX = ReadF32(unit, kUnitPosXOffset);
    const float posY = ReadF32(unit, kUnitPosYOffset);
    const bool backward = ReadU8(unit, kUnitBackwardOffset) != 0u;
    const int32_t stopState = ReadI32(script, kVehMoveStopStateOffset);
    const int32_t waitTimer = ReadI32(script, kVehMoveWaitTimerOffset);
    const uint32_t dtAccum = ReadU32(script, kVehMoveDtAccumOffset);
    const uint8_t pendingPath = ReadU8(script, kVehMovePendingPathOffset);
    const uint8_t finished = ReadU8(script, kVehMoveFinishedOffset);

    const bool hasActiveMove =
        (pendingPath == 0u) &&
        (finished == 0u) &&
        UnitHasRemainingSegments(unit);
    const bool isPausedForWaitOrStop = (waitTimer != 0) || (stopState != 0);
    const uint64_t combinedDtAccum =
        static_cast<uint64_t>(dtAccum) + static_cast<uint64_t>(dt);
    const bool canTriggerRecovery =
        cfg.antiOscillation &&
        hasActiveMove &&
        !isPausedForWaitOrStop &&
        (combinedDtAccum >= static_cast<uint64_t>(kVehMoveMinDtAccumMs)) &&
        (origWait != nullptr) &&
        IsUnitMovingVfunc(unit);

    const bool needRecovery = tracker.OnTick(
        reinterpret_cast<uintptr_t>(script),
        unitId,
        posX,
        posY,
        backward,
        ClampU32ToI32(dt),
        hasActiveMove,
        isPausedForWaitOrStop,
        pendingPath != 0u,
        finished != 0u,
        canTriggerRecovery
    );

    if (needRecovery && canTriggerRecovery) {
        const uint32_t newDtAccum = static_cast<uint32_t>(
            std::min<uint64_t>(combinedDtAccum, static_cast<uint64_t>(std::numeric_limits<uint32_t>::max()))
        );
        WriteU32(script, kVehMoveDtAccumOffset, newDtAccum);
        WriteI32(script, kVehMoveWaitTimerOffset, kVehMoveRetailTimeoutThresholdMs);
        origWait(script);
        return;
    }

    if (origTick) {
        origTick(script, dt);
    }
}

uint8_t ExecuteCharMoveTryNextSegHook(
    void* script,
    const PathfindingConfig& cfg,
    bool isSafeSinglePlayer,
    CharMoveTryNextSegFn origTryNextSeg,
    const MoveScriptRuntimeHelpers& helpers,
    InfantryYieldTracker& tracker
) {
    if (!script || !isSafeSinglePlayer || !cfg.enabled) {
        return origTryNextSeg ? origTryNextSeg(script) : 0u;
    }

    const uint8_t ok = origTryNextSeg ? origTryNextSeg(script) : 0u;

    if (!t_inManagedInfantryProbe &&
        !t_inVanillaInfantryReroute &&
        cfg.infantryYieldRetries > 0) {
        const uintptr_t scriptKey = reinterpret_cast<uintptr_t>(script);
        if (ok != 0u) {
            tracker.OnSegmentSuccess(scriptKey);
        } else {
            void* const unit = ResolveMoveScriptUnit(script);
            if (unit != nullptr) {
                void* pathPtr = nullptr;
                void* const segPtr = GetCurrentUnitPathSegment(unit, &pathPtr);
                const uint32_t unitId = ReadU32(unit, kUnitObjectIdOffset);
                const bool isMovingBlocker =
                    (pathPtr != nullptr) && IsTargetCellBlockedByMovingUnit(unit, pathPtr, helpers);
                const InfantryYieldDecision decision = tracker.EvaluateBlockedSegment(
                    scriptKey,
                    unitId,
                    reinterpret_cast<uintptr_t>(pathPtr),
                    reinterpret_cast<uintptr_t>(segPtr),
                    isMovingBlocker,
                    cfg.infantryYieldRetries,
                    false
                );
                if (decision.action == InfantryYieldAction::ShortYield150ms) {
                    WriteI32(script, kCharMoveRetryTimerOffset, decision.yieldDelayMs);
                }
            }
        }
    }

    return ok;
}

void ExecuteCharMoveTickHook(
    void* script,
    uint32_t dt,
    const PathfindingConfig& cfg,
    bool isSafeSinglePlayer,
    CharMoveTickFn origTick,
    CharMoveTryNextSegFn origTryNextSeg,
    const MoveScriptRuntimeHelpers& helpers,
    InfantryYieldTracker& tracker
) {
    if (!script || !isSafeSinglePlayer || !cfg.enabled) {
        if (origTick) {
            origTick(script, dt);
        }
        return;
    }

    if (cfg.infantryYieldRetries > 0) {
        const uintptr_t scriptKey = reinterpret_cast<uintptr_t>(script);
        tracker.OnTick(scriptKey, ClampU32ToI32(dt));

        const int32_t finishTimer = ReadI32(script, kCharMoveFinishTimerOffset);
        const int32_t retryTimer = ReadI32(script, kCharMoveRetryTimerOffset);
        const float dtScale = ReadF32(script, kCharMoveDtScaleOffset);
        const int32_t scaledDt = ComputeScaledDtMs(dt, dtScale);

        if (finishTimer <= 0 &&
            retryTimer > 0 &&
            scaledDt > 0 &&
            (retryTimer - scaledDt) <= 0 &&
            origTryNextSeg != nullptr &&
            tracker.CanAttemptShortYield(scriptKey, cfg.infantryYieldRetries)) {
            void* const unit = ResolveMoveScriptUnit(script);
            void* pathPtr = nullptr;
            void* const segPtr = GetCurrentUnitPathSegment(unit, &pathPtr);
            if (unit != nullptr && segPtr != nullptr && pathPtr != nullptr) {
                const bool isMovingBlocker =
                    IsTargetCellBlockedByMovingUnit(unit, pathPtr, helpers);
                if (!isMovingBlocker) {
                    // Target cell is now either clear or occupied by a static/stopped obstacle.
                    // Clear tracked yield state and fall straight through to retail H1 so
                    // TryNextSeg (and retail PRNG) is invoked at most ONCE.
                    tracker.OnSegmentSuccess(scriptKey);
                    if (origTick) {
                        ScopedBoolFlag rerouteGuard(t_inVanillaInfantryReroute);
                        origTick(script, dt);
                    }
                    return;
                }

                uint8_t ok = 0u;
                {
                    ScopedBoolFlag probeGuard(t_inManagedInfantryProbe);
                    ok = origTryNextSeg(script);
                }

                if (ok != 0u) {
                    WriteI32(script, kCharMoveRetryTimerOffset, 0);
                    tracker.OnSegmentSuccess(scriptKey);
                    if (origTick) {
                        origTick(script, dt);
                    }
                    return;
                }

                const uint32_t unitId = ReadU32(unit, kUnitObjectIdOffset);
                const InfantryYieldDecision decision = tracker.EvaluateBlockedSegment(
                    scriptKey,
                    unitId,
                    reinterpret_cast<uintptr_t>(pathPtr),
                    reinterpret_cast<uintptr_t>(segPtr),
                    true,
                    cfg.infantryYieldRetries,
                    true
                );

                if (decision.action == InfantryYieldAction::ShortYield150ms) {
                    WriteI32(script, kCharMoveRetryTimerOffset, decision.yieldDelayMs);
                    return;
                }

                // VanillaReroute fallback: trigger retail 6CA110 path-wipe & re-route cleanly.
                WriteI32(script, kCharMoveRetryTimerOffset, scaledDt);
                if (origTick) {
                    ScopedBoolFlag rerouteGuard(t_inVanillaInfantryReroute);
                    origTick(script, dt);
                }
                return;
            }
        }
    }

    if (origTick) {
        origTick(script, dt);
    }
}

bool InstallPathfindingMoveScriptPatch(const Config& cfg) {
    if (!cfg.enabled || !cfg.pathfinding.enabled) {
        return false;
    }

    bool expected = false;
    if (!g_installed.compare_exchange_strong(expected, true)) {
        return true;
    }

    g_pathConfig = cfg.pathfinding;
    g_vehicleTracker.Configure(g_pathConfig);
    g_vehicleTracker.Clear();
    g_infantryTracker.Clear();

    const GameNetworkBindings netBindings = ResolveGameNetworkBindings();
    if (!netBindings.IsResolved()) {
        BW_LOG_WARN("PathfindingMoveScript: network guard unresolved; hooks will remain in vanilla bypass mode.");
    }

    void* const exeBase = GetModuleHandleW(nullptr);
    const auto textSpan = FindModuleSection(exeBase, ".text");
    const auto vehTickAddr =
        ScanModuleSectionUnique(exeBase, sig::kVehMoveTick.section, sig::kVehMoveTick.pattern);
    const auto vehMovementAddr =
        ScanModuleSectionUnique(exeBase, sig::kVehMoveMovement.section, sig::kVehMoveMovement.pattern);
    const auto vehAdvanceAddr =
        ScanModuleSectionUnique(exeBase, sig::kVehMoveAdvance.section, sig::kVehMoveAdvance.pattern);
    const auto vehWaitAddr =
        ScanModuleSectionUnique(exeBase, sig::kVehMoveWait.section, sig::kVehMoveWait.pattern);
    const auto vehInitSegAddr =
        ScanModuleSectionUnique(exeBase, sig::kVehMoveInitSeg.section, sig::kVehMoveInitSeg.pattern);
    const auto charTickAddr =
        ScanModuleSectionUnique(exeBase, sig::kCharMoveTick.section, sig::kCharMoveTick.pattern);
    const auto charTryNextAddr =
        ScanModuleSectionUnique(exeBase, sig::kCharMoveTryNextSeg.section, sig::kCharMoveTryNextSeg.pattern);

    if (!textSpan || !vehTickAddr || !vehMovementAddr || !vehAdvanceAddr ||
        !vehWaitAddr || !vehInitSegAddr || !charTickAddr || !charTryNextAddr) {
        BW_LOG_WARN(
            "PathfindingMoveScript: failed to resolve MoveScript signatures (TEXT=%d, H3=%d, H4=%d, H5=%d, H6=%d, H7=%d, H1=%d, H2=%d).",
            textSpan.has_value() ? 1 : 0,
            vehTickAddr.has_value() ? 1 : 0,
            vehMovementAddr.has_value() ? 1 : 0,
            vehAdvanceAddr.has_value() ? 1 : 0,
            vehWaitAddr.has_value() ? 1 : 0,
            vehInitSegAddr.has_value() ? 1 : 0,
            charTickAddr.has_value() ? 1 : 0,
            charTryNextAddr.has_value() ? 1 : 0
        );
        g_installed.store(false, std::memory_order_release);
        return false;
    }

    const uintptr_t textStart = reinterpret_cast<uintptr_t>(textSpan->start);
    const auto bindings = ResolveMoveScriptBindings(
        textSpan->start,
        textSpan->size,
        textStart,
        *vehTickAddr,
        *vehMovementAddr,
        *vehAdvanceAddr,
        *vehWaitAddr,
        *vehInitSegAddr,
        *charTickAddr,
        *charTryNextAddr
    );
    if (!bindings) {
        BW_LOG_WARN("PathfindingMoveScript: MoveScript bytecode/helper verification failed.");
        g_installed.store(false, std::memory_order_release);
        return false;
    }

    g_runtimeHelpers = MakeMoveScriptRuntimeHelpers(*bindings);
    if (!g_runtimeHelpers.IsValid()) {
        BW_LOG_WARN("PathfindingMoveScript: resolved MoveScript runtime helpers are invalid.");
        g_installed.store(false, std::memory_order_release);
        return false;
    }

    auto installOne = [](uintptr_t addr, void* detour, void*& targetSlot, auto& origAtomic, const char* label) -> bool {
        void* const target = reinterpret_cast<void*>(addr);
        void* orig = nullptr;
        const MH_STATUS createSt = MH_CreateHook(target, detour, &orig);
        if (createSt != MH_OK) {
            BW_LOG_ERROR("PathfindingMoveScript: MH_CreateHook(%s) failed: %d", label, static_cast<int>(createSt));
            return false;
        }
        targetSlot = target;
        using FnType = decltype(origAtomic.load());
        origAtomic.store(reinterpret_cast<FnType>(orig), std::memory_order_release);

        const MH_STATUS enableSt = MH_EnableHook(target);
        if (enableSt != MH_OK) {
            BW_LOG_ERROR("PathfindingMoveScript: MH_EnableHook(%s) failed: %d", label, static_cast<int>(enableSt));
            return false;
        }
        return true;
    };

    if (!installOne(*vehTickAddr, reinterpret_cast<void*>(&HookedVehMoveTick), g_vehTickTarget, g_origVehTick, "VehMove::Tick") ||
        !installOne(*vehAdvanceAddr, reinterpret_cast<void*>(&HookedVehMoveAdvance), g_vehAdvanceTarget, g_origVehAdvance, "VehMove::Advance") ||
        !installOne(*vehWaitAddr, reinterpret_cast<void*>(&HookedVehMoveWait), g_vehWaitTarget, g_origVehWait, "VehMove::Wait") ||
        !installOne(*vehInitSegAddr, reinterpret_cast<void*>(&HookedVehMoveInitSeg), g_vehInitSegTarget, g_origVehInitSeg, "VehMove::InitSeg") ||
        !installOne(*charTickAddr, reinterpret_cast<void*>(&HookedCharMoveTick), g_charTickTarget, g_origCharTick, "CharMove::Tick") ||
        !installOne(*charTryNextAddr, reinterpret_cast<void*>(&HookedCharMoveTryNextSeg), g_charTryNextSegTarget, g_origCharTryNextSeg, "CharMove::TryNextSeg")) {
        UninstallPathfindingMoveScriptPatch();
        return false;
    }

    if (RegisterMissionLifecycleCallback(&OnMoveScriptMissionLifecycle)) {
        g_missionCallbackRegistered = true;
    }

    BW_LOG_INFO(
        "PathfindingMoveScript: active (H3=0x%08X, H5=0x%08X, H6=0x%08X, H7=0x%08X, H1=0x%08X, H2=0x%08X, MapSlot=0x%08X, ObjLookup=0x%08X, IsType=0x%08X, WaitTimeoutMs=%d, Stagger=%d, AntiOsc=%d, InfYieldRetries=%d).",
        static_cast<unsigned>(*vehTickAddr),
        static_cast<unsigned>(*vehAdvanceAddr),
        static_cast<unsigned>(*vehWaitAddr),
        static_cast<unsigned>(*vehInitSegAddr),
        static_cast<unsigned>(*charTickAddr),
        static_cast<unsigned>(*charTryNextAddr),
        static_cast<unsigned>(bindings->globalMapPtrAddr),
        static_cast<unsigned>(bindings->objectLookupAddr),
        static_cast<unsigned>(bindings->isObjectTypeAddr),
        g_pathConfig.vehicleWaitTimeoutMs,
        g_pathConfig.deadlockStagger ? 1 : 0,
        g_pathConfig.antiOscillation ? 1 : 0,
        g_pathConfig.infantryYieldRetries
    );
    return true;
}

void UninstallPathfindingMoveScriptPatch() {
    if (!g_installed.exchange(false)) {
        return;
    }

    if (g_missionCallbackRegistered) {
        UnregisterMissionLifecycleCallback(&OnMoveScriptMissionLifecycle);
        g_missionCallbackRegistered = false;
    }

    auto removeOne = [](void*& targetSlot, auto& origAtomic) {
        if (targetSlot) {
            MH_DisableHook(targetSlot);
            MH_RemoveHook(targetSlot);
            targetSlot = nullptr;
        }
        origAtomic.store(nullptr, std::memory_order_release);
    };

    removeOne(g_charTryNextSegTarget, g_origCharTryNextSeg);
    removeOne(g_charTickTarget, g_origCharTick);
    removeOne(g_vehInitSegTarget, g_origVehInitSeg);
    removeOne(g_vehWaitTarget, g_origVehWait);
    removeOne(g_vehAdvanceTarget, g_origVehAdvance);
    removeOne(g_vehTickTarget, g_origVehTick);

    g_vehicleTracker.Clear();
    g_infantryTracker.Clear();
    g_runtimeHelpers = MoveScriptRuntimeHelpers{};
}

} // namespace bw
