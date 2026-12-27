#include "hook/patch_pathfinding_router.h"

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

namespace bw {

namespace {

inline uint8_t ReadU8(const void* base, size_t offset) noexcept {
    uint8_t value = 0;
    std::memcpy(&value, static_cast<const uint8_t*>(base) + offset, sizeof(value));
    return value;
}

inline void WriteU8(void* base, size_t offset, uint8_t value) noexcept {
    std::memcpy(static_cast<uint8_t*>(base) + offset, &value, sizeof(value));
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

inline void* ReadPtr(const void* base, size_t offset) noexcept {
    void* value = nullptr;
    std::memcpy(&value, static_cast<const uint8_t*>(base) + offset, sizeof(value));
    return value;
}

inline void WritePtr(void* base, size_t offset, void* value) noexcept {
    std::memcpy(static_cast<uint8_t*>(base) + offset, &value, sizeof(value));
}

inline bool IsPositiveFinite(float value) noexcept {
    return std::isfinite(value) && value > 0.0f;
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

class ScopedUnitFootprintClear final {
public:
    ScopedUnitFootprintClear(void* router, UnitPathGetOwnerFn getOwnerUnit) noexcept
        : router_(router), getOwnerUnit_(getOwnerUnit) {
        InvokeFootprintVfunc(kUnitVtableClearFootprintOffset);
    }

    ~ScopedUnitFootprintClear() noexcept {
        InvokeFootprintVfunc(kUnitVtableRestoreFootprintOffset);
    }

    ScopedUnitFootprintClear(const ScopedUnitFootprintClear&) = delete;
    ScopedUnitFootprintClear& operator=(const ScopedUnitFootprintClear&) = delete;

private:
    void InvokeFootprintVfunc(size_t vtableByteOffset) const noexcept {
        if (!router_ || !getOwnerUnit_) {
            return;
        }
        void* const activeJob = ReadPtr(router_, kRouterActiveJobOffset);
        if (!activeJob) {
            return;
        }
        void* const unitPath = ReadPtr(activeJob, kJobUnitPathOffset);
        if (!unitPath) {
            return;
        }
        void* const unit = getOwnerUnit_(unitPath);
        if (!unit) {
            return;
        }
        const auto* const vtable = *reinterpret_cast<const uintptr_t* const*>(unit);
        if (!vtable) {
            return;
        }
        const auto fn =
            reinterpret_cast<UnitFootprintFn>(vtable[vtableByteOffset / sizeof(uintptr_t)]);
        if (fn) {
            fn(unit);
        }
    }

    void* router_ = nullptr;
    UnitPathGetOwnerFn getOwnerUnit_ = nullptr;
};

float SmartRouterMoveCostAdapter(
    void* userData,
    int32_t fromX,
    int32_t fromY,
    int32_t toX,
    int32_t toY,
    int32_t facingDir
) {
    const auto* const session = static_cast<const SmartAStarSession*>(userData);
    if (!session || !session->router || !session->moveCost) {
        return -1.0f;
    }
    return session->moveCost(session->router, fromX, fromY, toX, toY, facingDir);
}

// Runs one bounded SmartAStar slice while caller holds ScopedUnitFootprintClear.
// Returns true when session finished in a failed state and should be removed from store.
bool RunSmartAStarSliceBody(
    void* router,
    SmartAStarSession* session,
    int32_t expansionsPerSlice
) {
    const int32_t sliceBudget = std::max(1, expansionsPerSlice);
    const SmartAStarStatus status = session->solver.StepSlice(sliceBudget);
    WriteI32(router, kRouterIterCountOffset, session->solver.Expansions());

    if (status == SmartAStarStatus::InProgress) {
        WriteU8(router, kRouterSearchActiveOffset, 1u);
        return false;
    }

    WriteU8(router, kRouterSearchActiveOffset, 0u);
    if (status == SmartAStarStatus::Succeeded) {
        RetailNode32* const resultNode = session->solver.ResultNode();
        if (resultNode != nullptr) {
            WritePtr(router, kRouterCurrentNodeOffset, resultNode);
            WriteU8(router, kRouterSearchSucceededOffset, 1u);
            return false;
        }
    }

    // Enforce strict invariant: succeeded => (router+0x6C != nullptr).
    WritePtr(router, kRouterCurrentNodeOffset, nullptr);
    WriteU8(router, kRouterSearchSucceededOffset, 0u);
    return true;
}

std::atomic<bool> g_installed{false};
PathfindingConfig g_pathConfig{};

void* g_routerTickTarget = nullptr;
void* g_searchSliceTarget = nullptr;
void* g_beginSearchTarget = nullptr;

std::atomic<CRouterTickFn> g_origRouterTick{nullptr};
std::atomic<CRouterVoidFn> g_origSearchSlice{nullptr};
std::atomic<CRouterBeginSearchFn> g_origBeginSearch{nullptr};
std::atomic<CRouterVoidFn> g_routerStartJob{nullptr};
std::atomic<CRouterVoidFn> g_routerStep{nullptr};

SearchSliceHelpers g_searchSliceHelpers{};
SmartAStarHelpers g_smartAStarHelpers{};
SmartAStarSessionStore g_smartAStarSessions{};
bool g_missionCallbackRegistered = false;

void OnPathfindingMissionLifecycle(void* previousMission, void* currentMission) {
    if (previousMission != nullptr && previousMission != currentMission) {
        g_smartAStarSessions.Clear();
    }
}

void __fastcall HookedCRouterTick(void* router, void* /*edx*/, uint32_t dt) {
    ExecuteCRouterFastTick(
        router,
        dt,
        g_pathConfig,
        IsSafeSinglePlayerSession(),
        g_origRouterTick.load(std::memory_order_acquire),
        g_routerStartJob.load(std::memory_order_acquire),
        g_routerStep.load(std::memory_order_acquire)
    );
}

void __fastcall HookedCRouterBeginSearch(
    void* router,
    void* /*edx*/,
    int32_t maxExpansions,
    uint8_t adjustGoal,
    uint8_t allowPartial
) {
    ExecuteSmartAStarBeginSearch(
        router,
        maxExpansions,
        adjustGoal,
        allowPartial,
        g_pathConfig,
        IsSafeSinglePlayerSession(),
        g_origBeginSearch.load(std::memory_order_acquire),
        g_smartAStarHelpers,
        g_smartAStarSessions,
        kSmartAStarExpansionsPerSlice
    );
}

void __fastcall HookedCRouterSearchSlice(void* router, void* /*edx*/) {
    ExecuteSmartAStarSearchSlice(
        router,
        g_pathConfig,
        IsSafeSinglePlayerSession(),
        g_origSearchSlice.load(std::memory_order_acquire),
        g_searchSliceHelpers,
        g_smartAStarHelpers,
        g_smartAStarSessions,
        kSmartAStarExpansionsPerSlice
    );
}

} // namespace

SmartAStarSession* SmartAStarSessionStore::CreateFresh(void* router, CRouterMoveCostFn moveCost) {
    if (!router) {
        return nullptr;
    }
    auto fresh = std::make_unique<SmartAStarSession>();
    fresh->router = router;
    fresh->moveCost = moveCost;
    SmartAStarSession* const raw = fresh.get();
    std::lock_guard<std::mutex> lock(mutex_);
    sessions_[router] = std::move(fresh);
    return raw;
}

SmartAStarSession* SmartAStarSessionStore::Find(void* router) noexcept {
    if (!router) {
        return nullptr;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = sessions_.find(router);
    return (it != sessions_.end()) ? it->second.get() : nullptr;
}

void SmartAStarSessionStore::Erase(void* router) noexcept {
    if (!router) {
        return;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    sessions_.erase(router);
}

void SmartAStarSessionStore::Clear() noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    sessions_.clear();
}

size_t SmartAStarSessionStore::Size() const noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    return sessions_.size();
}

std::optional<CRouterTickBindings> ResolveCRouterTickBindings(
    const uint8_t* tickBytes,
    size_t availableBytes,
    uintptr_t tickVa
) {
    if (!tickBytes || availableBytes < kCRouterTickMinBytes) {
        return std::nullopt;
    }

    // Verify expected instructions at RU == EN offsets inside CRouter::Tick (0x672A20):
    // +0x40: mov al, [esi+0xA4]
    // +0x4A: mov eax, [esi+0x9C]
    // +0x65: mov eax, [esi+0x1FC]
    // +0x8F: ret 4
    static constexpr uint8_t kActiveLoad[6] = {0x8A, 0x86, 0xA4, 0x00, 0x00, 0x00};
    static constexpr uint8_t kQueueLoad[6] = {0x8B, 0x86, 0x9C, 0x00, 0x00, 0x00};
    static constexpr uint8_t kStepsLoad[6] = {0x8B, 0x86, 0xFC, 0x01, 0x00, 0x00};
    static constexpr uint8_t kRet4[3] = {0xC2, 0x04, 0x00};

    if (!MatchBytesAt(tickBytes, availableBytes, kCRouterTickActiveCheckOffset, kActiveLoad, sizeof(kActiveLoad)) ||
        !MatchBytesAt(tickBytes, availableBytes, kCRouterTickQueueCountOffset, kQueueLoad, sizeof(kQueueLoad)) ||
        !MatchBytesAt(tickBytes, availableBytes, kCRouterTickStepsLoadOffset, kStepsLoad, sizeof(kStepsLoad)) ||
        !MatchBytesAt(tickBytes, availableBytes, kCRouterTickRetOffset, kRet4, sizeof(kRet4))) {
        return std::nullopt;
    }

    const auto startJob = DecodeRel32CallTarget(
        tickBytes + kCRouterTickStartJobCallOffset,
        availableBytes - kCRouterTickStartJobCallOffset,
        tickVa + kCRouterTickStartJobCallOffset
    );
    const auto step = DecodeRel32CallTarget(
        tickBytes + kCRouterTickStepCallOffset,
        availableBytes - kCRouterTickStepCallOffset,
        tickVa + kCRouterTickStepCallOffset
    );
    if (!startJob || !step) {
        return std::nullopt;
    }

    CRouterTickBindings bindings{};
    bindings.startJobAddr = *startJob;
    bindings.stepAddr = *step;
    return bindings;
}

std::optional<SearchSliceBindings> ResolveSearchSliceBindings(
    const uint8_t* sliceBytes,
    size_t availableBytes,
    uintptr_t sliceVa
) {
    if (!sliceBytes || availableBytes < kSearchSliceMinBytes) {
        return std::nullopt;
    }

    // Verify both confirmed 26th-node-drop bug sites and both unit footprint vtable calls:
    // +0x02E: call dword ptr [edx+0x60] (ClearFootprint)
    // +0x0A6: cmp ebx, 0x19; jg +0xD9    (simple A* bug site)
    // +0x143: cmp ebx, 0x19; jg +0x40    (directional A* bug site)
    // +0x1D8: call dword ptr [edx+0x6C] (RestoreFootprint)
    static constexpr uint8_t kVfuncClear[3] = {0xFF, 0x52, 0x60};
    static constexpr uint8_t kBugSite1[9] = {0x83, 0xFB, 0x19, 0x0F, 0x8F, 0xD9, 0x00, 0x00, 0x00};
    static constexpr uint8_t kBugSite2[5] = {0x83, 0xFB, 0x19, 0x7F, 0x40};
    static constexpr uint8_t kVfuncRestore[3] = {0xFF, 0x52, 0x6C};

    if (!MatchBytesAt(sliceBytes, availableBytes, kSearchSliceVfuncClearOffset, kVfuncClear, sizeof(kVfuncClear)) ||
        !MatchBytesAt(sliceBytes, availableBytes, kSearchSliceBugSite1Offset, kBugSite1, sizeof(kBugSite1)) ||
        !MatchBytesAt(sliceBytes, availableBytes, kSearchSliceBugSite2Offset, kBugSite2, sizeof(kBugSite2)) ||
        !MatchBytesAt(sliceBytes, availableBytes, kSearchSliceVfuncRestoreOffset, kVfuncRestore, sizeof(kVfuncRestore))) {
        return std::nullopt;
    }

    auto decodeAt = [&](size_t off) -> std::optional<uintptr_t> {
        return DecodeRel32CallTarget(sliceBytes + off, availableBytes - off, sliceVa + off);
    };

    const auto getOwnerEntry = decodeAt(kSearchSliceGetOwnerEntryCallOffset);
    const auto getOwnerExit = decodeAt(kSearchSliceGetOwnerExitCallOffset);
    const auto isEmpty1 = decodeAt(kSearchSliceLoop1IsEmptyCallOffset);
    const auto isEmpty2 = decodeAt(kSearchSliceLoop2IsEmptyCallOffset);
    const auto isEmptyClosed = decodeAt(kSearchSliceClosedIsEmptyCallOffset);
    const auto top1 = decodeAt(kSearchSliceLoop1TopCallOffset);
    const auto top2 = decodeAt(kSearchSliceLoop2TopCallOffset);
    const auto topClosed = decodeAt(kSearchSliceClosedTopCallOffset);
    const auto pop1 = decodeAt(kSearchSliceLoop1PopCallOffset);
    const auto pop2 = decodeAt(kSearchSliceLoop2PopCallOffset);
    const auto push1 = decodeAt(kSearchSliceLoop1PushCallOffset);
    const auto push2 = decodeAt(kSearchSliceLoop2PushCallOffset);
    const auto expandSimple = decodeAt(kSearchSliceExpandSimpleCallOffset);
    const auto expandDir = decodeAt(kSearchSliceExpandDirectionalCallOffset);

    if (!getOwnerEntry || !getOwnerExit || *getOwnerEntry != *getOwnerExit ||
        !isEmpty1 || !isEmpty2 || !isEmptyClosed || *isEmpty1 != *isEmpty2 || *isEmpty1 != *isEmptyClosed ||
        !top1 || !top2 || !topClosed || *top1 != *top2 || *top1 != *topClosed ||
        !pop1 || !pop2 || *pop1 != *pop2 ||
        !push1 || !push2 || *push1 != *push2 ||
        !expandSimple || !expandDir) {
        return std::nullopt;
    }

    SearchSliceBindings bindings{};
    bindings.getOwnerUnitAddr = *getOwnerEntry;
    bindings.nodeSetIsEmptyAddr = *isEmpty1;
    bindings.nodeSetTopAddr = *top1;
    bindings.nodeSetPopAddr = *pop1;
    bindings.nodeSetPushAddr = *push1;
    bindings.expandSimpleAddr = *expandSimple;
    bindings.expandDirectionalAddr = *expandDir;
    return bindings;
}

std::optional<BeginSearchBindings> ResolveBeginSearchBindings(
    const uint8_t* textBytes,
    size_t textSize,
    uintptr_t textBaseVa,
    uintptr_t beginSearchVa,
    uintptr_t searchSliceVa,
    uintptr_t expandSimpleVa,
    uintptr_t moveCostVa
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

    // 1. Verify CRouter::BeginSearch (0x6760F0) layout & decode AdjustGoal / SearchInit / SearchSlice.
    const uint8_t* bsPtr = nullptr;
    size_t bsAvail = 0;
    if (!viewAtVa(beginSearchVa, kBeginSearchMinBytes, bsPtr, bsAvail)) {
        return std::nullopt;
    }

    static constexpr uint8_t kBsPrologue[8] = {0x8A, 0x44, 0x24, 0x08, 0x53, 0x33, 0xDB, 0x56};
    static constexpr uint8_t kBsAdjustArgs[17] = {
        0x8B, 0x96, 0xA0, 0x00, 0x00, 0x00,
        0x8D, 0x46, 0x7C,
        0x8D, 0x4E, 0x78,
        0x50, 0x51, 0x52, 0x8B, 0xCE
    };
    static constexpr uint8_t kBsIterLimitStore[6] = {0x89, 0x86, 0x4C, 0x01, 0x00, 0x00};
    static constexpr uint8_t kRet0C[3] = {0xC2, 0x0C, 0x00};

    if (!MatchBytesAt(bsPtr, bsAvail, 0x000u, kBsPrologue, sizeof(kBsPrologue)) ||
        !MatchBytesAt(bsPtr, bsAvail, kBeginSearchAdjustArgsOffset, kBsAdjustArgs, sizeof(kBsAdjustArgs)) ||
        !MatchBytesAt(bsPtr, bsAvail, kBeginSearchIterLimitStoreOffset, kBsIterLimitStore, sizeof(kBsIterLimitStore)) ||
        !MatchBytesAt(bsPtr, bsAvail, kBeginSearchRetOffset, kRet0C, sizeof(kRet0C))) {
        return std::nullopt;
    }

    const auto adjustGoal = DecodeRel32CallTarget(
        bsPtr + kBeginSearchAdjustGoalCallOffset,
        bsAvail - kBeginSearchAdjustGoalCallOffset,
        beginSearchVa + kBeginSearchAdjustGoalCallOffset
    );
    const auto searchInit = DecodeRel32CallTarget(
        bsPtr + kBeginSearchSearchInitCallOffset,
        bsAvail - kBeginSearchSearchInitCallOffset,
        beginSearchVa + kBeginSearchSearchInitCallOffset
    );
    const auto decodedSlice = DecodeRel32CallTarget(
        bsPtr + kBeginSearchSearchSliceCallOffset,
        bsAvail - kBeginSearchSearchSliceCallOffset,
        beginSearchVa + kBeginSearchSearchSliceCallOffset
    );
    if (!adjustGoal || !searchInit || !decodedSlice || *decodedSlice != searchSliceVa) {
        return std::nullopt;
    }

    // 2. Verify AdjustGoal (0x67BD40) prologue & ret 0x0C (__thiscall(Job*, int32_t*, int32_t*)).
    const uint8_t* agPtr = nullptr;
    size_t agAvail = 0;
    if (!viewAtVa(*adjustGoal, kAdjustGoalMinBytes, agPtr, agAvail)) {
        return std::nullopt;
    }
    static constexpr uint8_t kAgPrologue[14] = {
        0x83, 0xEC, 0x28, 0x53, 0x8B, 0x5C, 0x24, 0x30,
        0x55, 0x8B, 0xE9, 0x8B, 0x4B, 0x04
    };
    if (!MatchBytesAt(agPtr, agAvail, 0x000u, kAgPrologue, sizeof(kAgPrologue)) ||
        !MatchBytesAt(agPtr, agAvail, kAdjustGoalRetOffset, kRet0C, sizeof(kRet0C))) {
        return std::nullopt;
    }

    // 3. Verify SearchInit (0x67A180) prologue & early ret (start == goal check).
    const uint8_t* siPtr = nullptr;
    size_t siAvail = 0;
    if (!viewAtVa(*searchInit, kSearchInitMinBytes, siPtr, siAvail)) {
        return std::nullopt;
    }
    static constexpr uint8_t kSiPrologue[9] = {0x83, 0xEC, 0x14, 0x53, 0x56, 0x8B, 0xF1, 0x33, 0xDB};
    static constexpr uint8_t kRet0[1] = {0xC3};
    if (!MatchBytesAt(siPtr, siAvail, 0x000u, kSiPrologue, sizeof(kSiPrologue)) ||
        !MatchBytesAt(siPtr, siAvail, kSearchInitEarlyRetOffset, kRet0, sizeof(kRet0))) {
        return std::nullopt;
    }

    // 4. Decode & cross-check RouterFootprintCost (0x678C10) from two verified CALL sites
    //    inside ExpandSimple (0x678FC0), then verify its prologue and ret 0x0C.
    const uint8_t* esPtr = nullptr;
    size_t esAvail = 0;
    if (!viewAtVa(expandSimpleVa, kExpandSimpleMinBytes, esPtr, esAvail)) {
        return std::nullopt;
    }
    static constexpr uint8_t kEsFpSetup1[6] = {0x6A, 0x00, 0x53, 0x51, 0x8B, 0xCE};
    static constexpr uint8_t kEsFpSetup2[6] = {0x6A, 0x06, 0x52, 0x55, 0x8B, 0xCE};
    if (!MatchBytesAt(esPtr, esAvail, kExpandSimpleFootprintCall1SetupOffset, kEsFpSetup1, sizeof(kEsFpSetup1)) ||
        !MatchBytesAt(esPtr, esAvail, kExpandSimpleFootprintCall2SetupOffset, kEsFpSetup2, sizeof(kEsFpSetup2))) {
        return std::nullopt;
    }
    const auto fpCall1 = DecodeRel32CallTarget(
        esPtr + kExpandSimpleFootprintCall1Offset,
        esAvail - kExpandSimpleFootprintCall1Offset,
        expandSimpleVa + kExpandSimpleFootprintCall1Offset
    );
    const auto fpCall2 = DecodeRel32CallTarget(
        esPtr + kExpandSimpleFootprintCall2Offset,
        esAvail - kExpandSimpleFootprintCall2Offset,
        expandSimpleVa + kExpandSimpleFootprintCall2Offset
    );
    if (!fpCall1 || !fpCall2 || *fpCall1 != *fpCall2) {
        return std::nullopt;
    }

    const uint8_t* fpPtr = nullptr;
    size_t fpAvail = 0;
    if (!viewAtVa(*fpCall1, kRouterFootprintCostMinBytes, fpPtr, fpAvail)) {
        return std::nullopt;
    }
    static constexpr uint8_t kFpPrologue[19] = {
        0x53, 0x55, 0x8B, 0x5C, 0x24, 0x10, 0x8B, 0x6C, 0x24, 0x0C,
        0x56, 0x8B, 0xF1, 0x8A, 0x86, 0xA4, 0x00, 0x00, 0x00
    };
    if (!MatchBytesAt(fpPtr, fpAvail, 0x000u, kFpPrologue, sizeof(kFpPrologue)) ||
        !MatchBytesAt(fpPtr, fpAvail, kRouterFootprintCostRetOffset, kRet0C, sizeof(kRet0C))) {
        return std::nullopt;
    }

    // 5. Verify CRouter::MoveCost (0x678D20) prologue & ret 0x14 (5 args, ST(0) float).
    const uint8_t* mcPtr = nullptr;
    size_t mcAvail = 0;
    if (!viewAtVa(moveCostVa, kMoveCostMinBytes, mcPtr, mcAvail)) {
        return std::nullopt;
    }
    static constexpr uint8_t kMcPrologue[15] = {
        0x51, 0x53, 0x55, 0x56, 0x8B, 0x74, 0x24, 0x1C,
        0x8B, 0xE9, 0x57, 0x8B, 0x7C, 0x24, 0x24
    };
    static constexpr uint8_t kRet14[3] = {0xC2, 0x14, 0x00};
    if (!MatchBytesAt(mcPtr, mcAvail, 0x000u, kMcPrologue, sizeof(kMcPrologue)) ||
        !MatchBytesAt(mcPtr, mcAvail, kMoveCostRetOffset, kRet14, sizeof(kRet14))) {
        return std::nullopt;
    }

    BeginSearchBindings bindings{};
    bindings.beginSearchAddr = beginSearchVa;
    bindings.adjustGoalAddr = *adjustGoal;
    bindings.searchInitAddr = *searchInit;
    bindings.searchSliceAddr = *decodedSlice;
    bindings.routerFootprintCostAddr = *fpCall1;
    bindings.moveCostAddr = moveCostVa;
    return bindings;
}

SearchSliceHelpers MakeSearchSliceHelpers(const SearchSliceBindings& bindings) noexcept {
    SearchSliceHelpers helpers{};
    helpers.getOwnerUnit = reinterpret_cast<UnitPathGetOwnerFn>(bindings.getOwnerUnitAddr);
    helpers.nodeSetIsEmpty = reinterpret_cast<NodeSetIsEmptyFn>(bindings.nodeSetIsEmptyAddr);
    helpers.nodeSetTop = reinterpret_cast<NodeSetTopFn>(bindings.nodeSetTopAddr);
    helpers.nodeSetPop = reinterpret_cast<NodeSetPopFn>(bindings.nodeSetPopAddr);
    helpers.nodeSetPush = reinterpret_cast<NodeSetPushFn>(bindings.nodeSetPushAddr);
    helpers.expandSimple = reinterpret_cast<CRouterExpandFn>(bindings.expandSimpleAddr);
    helpers.expandDirectional = reinterpret_cast<CRouterExpandFn>(bindings.expandDirectionalAddr);
    return helpers;
}

SmartAStarHelpers MakeSmartAStarHelpers(
    const SearchSliceBindings& sliceBindings,
    const BeginSearchBindings& beginBindings
) noexcept {
    SmartAStarHelpers helpers{};
    helpers.getOwnerUnit = reinterpret_cast<UnitPathGetOwnerFn>(sliceBindings.getOwnerUnitAddr);
    helpers.adjustGoal = reinterpret_cast<CRouterAdjustGoalFn>(beginBindings.adjustGoalAddr);
    helpers.routerFootprintCost = reinterpret_cast<CRouterFootprintCostFn>(beginBindings.routerFootprintCostAddr);
    helpers.moveCost = reinterpret_cast<CRouterMoveCostFn>(beginBindings.moveCostAddr);
    return helpers;
}

ScopedRouterStepsPerTick::ScopedRouterStepsPerTick(void* router, int32_t temporarySteps) noexcept {
    if (!router) {
        return;
    }
    slot_ = reinterpret_cast<int32_t*>(static_cast<uint8_t*>(router) + kRouterStepsPerTickOffset);
    savedSteps_ = *slot_;
    *slot_ = temporarySteps;
}

ScopedRouterStepsPerTick::~ScopedRouterStepsPerTick() noexcept {
    if (slot_) {
        *slot_ = savedSteps_;
    }
}

void ScopedRouterStepsPerTick::Set(int32_t steps) noexcept {
    if (slot_) {
        *slot_ = steps;
    }
}

void ExecuteCRouterFastTick(
    void* router,
    uint32_t dt,
    const PathfindingConfig& cfg,
    bool isSafeSinglePlayer,
    CRouterTickFn origTick,
    CRouterVoidFn startJob,
    CRouterVoidFn step
) {
    if (!router) {
        return;
    }

    if (!cfg.enabled || !isSafeSinglePlayer || !startJob || !step) {
        if (origTick) {
            origTick(router, dt);
        }
        return;
    }

    // Idle fast-path: preserve exact vanilla behavior (including trace logging if enabled).
    if (ReadU8(router, kRouterActiveFlagOffset) == 0u &&
        ReadU32(router, kRouterQueueCountOffset) == 0u) {
        if (origTick) {
            origTick(router, dt);
        }
        return;
    }

    const int32_t totalStepBudget = std::clamp(cfg.routerStepsPerTick, 1, 64);
    const int32_t maxJobs = std::clamp(cfg.maxJobsPerTick, 1, 16);

    ScopedRouterStepsPerTick stepsGuard(router, totalStepBudget);

    int32_t remainingSteps = totalStepBudget;
    int32_t jobsProcessed = 0;

    while (remainingSteps > 0 && jobsProcessed < maxJobs) {
        if (ReadU8(router, kRouterActiveFlagOffset) == 0u) {
            if (ReadU32(router, kRouterQueueCountOffset) == 0u) {
                break;
            }
            startJob(router);
            if (ReadU8(router, kRouterActiveFlagOffset) == 0u) {
                break;
            }
        }

        ++jobsProcessed;
        stepsGuard.Set(remainingSteps);

        while (remainingSteps > 0 && ReadU8(router, kRouterActiveFlagOffset) != 0u) {
            step(router);
            --remainingSteps;
        }
    }
}

void ExecuteFixedSearchSlice(
    void* router,
    const PathfindingConfig& cfg,
    bool isSafeSinglePlayer,
    CRouterVoidFn origSearchSlice,
    const SearchSliceHelpers& helpers
) {
    if (!router) {
        return;
    }

    if (!cfg.enabled || !cfg.fixNodeDropBug || !isSafeSinglePlayer || !helpers.IsValid()) {
        if (origSearchSlice) {
            origSearchSlice(router);
        }
        return;
    }

    if (!ReadPtr(router, kRouterActiveJobOffset)) {
        if (origSearchSlice) {
            origSearchSlice(router);
        }
        return;
    }

    bool moreWork = false;
    bool failed = false;

    {
        ScopedUnitFootprintClear footprintGuard(router, helpers.getOwnerUnit);

        void* const job = ReadPtr(router, kRouterActiveJobOffset);
        if (!job) {
            return;
        }

        const int32_t turnAfterSteps = ReadI32(job, kJobTurnAfterStepsOffset);
        const int32_t maxTurns = ReadI32(job, kJobMaxTurnsOffset);
        const bool useDirectional = (turnAfterSteps != 0) || (maxTurns < 4);

        void* const openSet = static_cast<uint8_t*>(router) + kRouterOpenSetOffset;
        void* const closedSet = static_cast<uint8_t*>(router) + kRouterClosedSetOffset;

        int32_t sliceCount = 0;
        while (true) {
            // Check per-slice limit BEFORE popping from OPEN so no popped node is ever dropped unexpanded.
            if (sliceCount >= kVanillaNodesPerSlice) {
                moreWork = true;
                break;
            }

            void* node = nullptr;
            if (!helpers.nodeSetIsEmpty(openSet)) {
                node = helpers.nodeSetTop(openSet);
                helpers.nodeSetPop(openSet);
                helpers.nodeSetPush(closedSet, node);
            }

            const int32_t nextIter = ReadI32(router, kRouterIterCountOffset) + 1;
            const int32_t iterLimit = ReadI32(router, kRouterIterLimitOffset);
            WritePtr(router, kRouterCurrentNodeOffset, node);
            WriteI32(router, kRouterIterCountOffset, nextIter);
            ++sliceCount;

            if (nextIter > iterLimit || node == nullptr) {
                if (ReadU8(router, kRouterPartialAllowedOffset) != 0u) {
                    void* const bestClosed = !helpers.nodeSetIsEmpty(closedSet)
                        ? helpers.nodeSetTop(closedSet)
                        : nullptr;
                    WritePtr(router, kRouterCurrentNodeOffset, bestClosed);
                    if (bestClosed == nullptr) {
                        failed = true;
                    }
                } else {
                    failed = true;
                }
                break;
            }

            const int32_t endDir = ReadI32(router, kRouterEndDirOffset);
            const uint32_t goalId = ReadU32(router, kRouterGoalNodeIdOffset);
            const uint32_t nodeId = ReadU32(node, kNodeIdOffset);
            const bool reachedGoal = (endDir == -1)
                ? (((goalId ^ nodeId) & kNodePosMask) == 0u)
                : (nodeId == goalId);
            if (reachedGoal) {
                break;
            }

            const int32_t endX = ReadI32(router, kRouterEndXOffset);
            const int32_t endY = ReadI32(router, kRouterEndYOffset);
            if (useDirectional) {
                helpers.expandDirectional(router, node, endX, endY);
            } else {
                helpers.expandSimple(router, node, endX, endY);
            }
        }
    }

    WriteU8(router, kRouterSearchActiveOffset, moreWork ? 1u : 0u);
    if (!moreWork) {
        WriteU8(router, kRouterSearchSucceededOffset, failed ? 0u : 1u);
    }
}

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
    int32_t expansionsPerSlice
) {
    if (!router) {
        return;
    }

    // Strict SP / config / helper guard: clear stale session first and bypass 100% to vanilla.
    if (!cfg.enabled || !cfg.smartAStar || !isSafeSinglePlayer || !smartHelpers.IsValid()) {
        sessionStore.Erase(router);
        if (origBeginSearch) {
            origBeginSearch(router, maxExpansions, adjustGoal, allowPartial);
        }
        return;
    }

    void* const job = ReadPtr(router, kRouterActiveJobOffset);
    if (!job) {
        sessionStore.Erase(router);
        if (origBeginSearch) {
            origBeginSearch(router, maxExpansions, adjustGoal, allowPartial);
        }
        return;
    }

    // Discard any previous completed/active SmartAStar chain for this router cleanly.
    sessionStore.Erase(router);

    // Retail AdjustGoal (0x67BD40) manages its own footprint clear/restore and updates router+0x78/+0x7C.
    if (adjustGoal != 0u) {
        auto* const routerBytes = static_cast<uint8_t*>(router);
        auto* const goalXPtr = reinterpret_cast<int32_t*>(routerBytes + kRouterEndXOffset);
        auto* const goalYPtr = reinterpret_cast<int32_t*>(routerBytes + kRouterEndYOffset);
        smartHelpers.adjustGoal(router, job, goalXPtr, goalYPtr);
    }

    const int32_t startX = ReadI32(router, kRouterStartXOffset);
    const int32_t startY = ReadI32(router, kRouterStartYOffset);
    const int32_t goalX = ReadI32(router, kRouterEndXOffset);
    const int32_t goalY = ReadI32(router, kRouterEndYOffset);
    const int32_t startDir = ReadI32(router, kRouterStartDirOffset);
    const int32_t goalDir = ReadI32(router, kRouterEndDirOffset);
    const bool initialBackward = ReadU8(router, kRouterInitialBackwardOffset) != 0u;
    const bool allowInitialTurn = ReadU8(router, kRouterAllowInitialTurnOffset) != 0u;
    const int32_t gridWidth = ReadI32(router, kRouterGridWidthOffset);
    const int32_t gridHeight = ReadI32(router, kRouterGridHeightOffset);

    const int32_t jobStartDir = ReadI32(job, kJobStartDirOffset);
    const int32_t turnAfterSteps = ReadI32(job, kJobTurnAfterStepsOffset);
    const int32_t maxTurns = ReadI32(job, kJobMaxTurnsOffset);
    const float turnPenalty = ReadF32(job, kJobTurnPenaltyOffset);
    const bool backwardAllowed = ReadU8(job, kJobBackwardAllowedOffset) != 0u;
    const float backwardPenalty = ReadF32(job, kJobBackwardPenaltyOffset);
    const float backwardChangePenalty = ReadF32(job, kJobBackwardChangePenaltyOffset);
    const bool allowDiagWithoutOrthogonals = ReadU8(job, kJobAllowDiagWithoutOrthogonalsOffset) != 0u;

    // Initialize retail search state fields cleanly.
    WriteI32(router, kRouterIterLimitOffset, maxExpansions);
    WriteU8(router, kRouterPartialAllowedOffset, allowPartial);
    WriteU8(router, kRouterSearchSucceededOffset, 0u);
    WriteI32(router, kRouterIterCountOffset, 0);
    WritePtr(router, kRouterCurrentNodeOffset, nullptr);
    WriteU32(router, kRouterGoalNodeIdOffset, PackRetailNodeKey(goalX, goalY, goalDir));
    WriteU8(router, kRouterSearchActiveOffset, 0u);

    // Match retail SearchInit (0x67A180): start == goal fails immediately.
    if ((startX == goalX && startY == goalY) || maxExpansions <= 0) {
        return;
    }

    bool eraseSession = false;
    {
        ScopedUnitFootprintClear footprintGuard(router, smartHelpers.getOwnerUnit);

        const float goalFootprint = smartHelpers.routerFootprintCost(router, goalX, goalY, goalDir);
        if (!IsPositiveFinite(goalFootprint)) {
            return;
        }
        const float startFootprint = smartHelpers.routerFootprintCost(router, startX, startY, jobStartDir);
        if (!IsPositiveFinite(startFootprint)) {
            return;
        }

        SmartAStarParams params{};
        params.startX = startX;
        params.startY = startY;
        params.startDir = startDir;
        params.goalX = goalX;
        params.goalY = goalY;
        params.goalDir = goalDir;
        params.turnAfterSteps = turnAfterSteps;
        params.maxTurns = maxTurns;
        params.turnPenalty = turnPenalty;
        params.backwardAllowed = backwardAllowed;
        params.backwardPenalty = backwardPenalty;
        params.backwardChangePenalty = backwardChangePenalty;
        params.allStartDirections = (startDir < 0 || startDir >= kSmartAStarDirCount);
        params.allowDiagWithoutOrthogonals = allowDiagWithoutOrthogonals;
        params.allowInitialTurn = allowInitialTurn;
        params.startBackward = initialBackward;
        params.allowPartial = (allowPartial != 0u);
        params.maxExpansions = maxExpansions;
        params.gridWidth = (gridWidth > 0 && gridWidth <= kSmartAStarMaxGridCoord) ? gridWidth : 0;
        params.gridHeight = (gridHeight > 0 && gridHeight <= kSmartAStarMaxGridCoord) ? gridHeight : 0;

        SmartAStarSession* const session = sessionStore.CreateFresh(router, smartHelpers.moveCost);
        if (!session) {
            return;
        }

        SmartAStarCallbacks callbacks{};
        callbacks.moveCost = &SmartRouterMoveCostAdapter;
        callbacks.footprintCost = nullptr; // Already validated above with exact retail RouterFootprintCost calls.
        callbacks.userData = session;

        if (!session->solver.Begin(params, callbacks)) {
            eraseSession = true;
        } else {
            WriteU8(router, kRouterSearchActiveOffset, 1u);
            // Execute first slice immediately (matching retail BeginSearch calling SearchSlice at 0x6761CB).
            eraseSession = RunSmartAStarSliceBody(router, session, expansionsPerSlice);
        }
    }

    if (eraseSession) {
        sessionStore.Erase(router);
    }
}

void ExecuteSmartAStarSearchSlice(
    void* router,
    const PathfindingConfig& cfg,
    bool isSafeSinglePlayer,
    CRouterVoidFn origSearchSlice,
    const SearchSliceHelpers& sliceHelpers,
    const SmartAStarHelpers& smartHelpers,
    SmartAStarSessionStore& sessionStore,
    int32_t expansionsPerSlice
) {
    if (!router) {
        return;
    }

    // Strict SP / config guard: clear any stale SmartAStar session first and bypass 100% to vanilla.
    if (!cfg.enabled || !isSafeSinglePlayer) {
        sessionStore.Erase(router);
        if (origSearchSlice) {
            origSearchSlice(router);
        }
        return;
    }

    if (cfg.smartAStar && smartHelpers.IsValid()) {
        SmartAStarSession* const session = sessionStore.Find(router);
        if (session && session->solver.IsActive()) {
            session->moveCost = smartHelpers.moveCost;
            bool eraseSession = false;
            {
                ScopedUnitFootprintClear footprintGuard(router, smartHelpers.getOwnerUnit);
                eraseSession = RunSmartAStarSliceBody(router, session, expansionsPerSlice);
            }
            if (eraseSession) {
                sessionStore.Erase(router);
            }
            return;
        }
    } else {
        sessionStore.Erase(router);
    }

    if (cfg.fixNodeDropBug) {
        ExecuteFixedSearchSlice(router, cfg, isSafeSinglePlayer, origSearchSlice, sliceHelpers);
    } else if (origSearchSlice) {
        origSearchSlice(router);
    }
}

bool InstallPathfindingRouterPatch(const Config& cfg) {
    if (!cfg.enabled || !cfg.pathfinding.enabled) {
        return false;
    }

    bool expected = false;
    if (!g_installed.compare_exchange_strong(expected, true)) {
        return true;
    }

    g_pathConfig = cfg.pathfinding;

    // Eagerly resolve shared single-player network guard once (fails closed if unavailable).
    const GameNetworkBindings netBindings = ResolveGameNetworkBindings();
    if (!netBindings.IsResolved()) {
        BW_LOG_WARN("PathfindingRouter: network guard unresolved; hooks will remain in vanilla bypass mode.");
    }

    void* const exeBase = GetModuleHandleW(nullptr);
    const auto textSpan = FindModuleSection(exeBase, ".text");
    const auto tickAddr =
        ScanModuleSectionUnique(exeBase, sig::kCRouterTick.section, sig::kCRouterTick.pattern);
    const auto startJobAddr =
        ScanModuleSectionUnique(exeBase, sig::kCRouterStartJob.section, sig::kCRouterStartJob.pattern);
    const auto stepAddr =
        ScanModuleSectionUnique(exeBase, sig::kCRouterStep.section, sig::kCRouterStep.pattern);

    if (!textSpan || !tickAddr || !startJobAddr || !stepAddr) {
        BW_LOG_WARN(
            "PathfindingRouter: failed to resolve CRouter signatures (TEXT=%d, TICK=%d, START_JOB=%d, STEP=%d).",
            textSpan.has_value() ? 1 : 0,
            tickAddr.has_value() ? 1 : 0,
            startJobAddr.has_value() ? 1 : 0,
            stepAddr.has_value() ? 1 : 0
        );
        g_installed.store(false, std::memory_order_release);
        return false;
    }

    const uintptr_t textStart = reinterpret_cast<uintptr_t>(textSpan->start);
    const uintptr_t textEnd = textStart + textSpan->size;
    if (*tickAddr < textStart || *tickAddr >= textEnd) {
        BW_LOG_WARN("PathfindingRouter: CRouter::Tick address out of .text bounds.");
        g_installed.store(false, std::memory_order_release);
        return false;
    }

    const auto tickBindings = ResolveCRouterTickBindings(
        reinterpret_cast<const uint8_t*>(*tickAddr),
        static_cast<size_t>(textEnd - *tickAddr),
        *tickAddr
    );
    if (!tickBindings ||
        tickBindings->startJobAddr != *startJobAddr ||
        tickBindings->stepAddr != *stepAddr) {
        BW_LOG_WARN("PathfindingRouter: CRouter::Tick byte verification or StartJob/Step cross-check failed.");
        g_installed.store(false, std::memory_order_release);
        return false;
    }

    g_routerStartJob.store(reinterpret_cast<CRouterVoidFn>(*startJobAddr), std::memory_order_release);
    g_routerStep.store(reinterpret_cast<CRouterVoidFn>(*stepAddr), std::memory_order_release);

    auto installOne = [](uintptr_t addr, void* detour, void*& targetSlot, auto& origAtomic, const char* label) -> bool {
        void* const target = reinterpret_cast<void*>(addr);
        void* orig = nullptr;
        const MH_STATUS createSt = MH_CreateHook(target, detour, &orig);
        if (createSt != MH_OK) {
            BW_LOG_ERROR("PathfindingRouter: MH_CreateHook(%s) failed: %d", label, static_cast<int>(createSt));
            return false;
        }
        targetSlot = target;
        using FnType = decltype(origAtomic.load());
        origAtomic.store(reinterpret_cast<FnType>(orig), std::memory_order_release);

        const MH_STATUS enableSt = MH_EnableHook(target);
        if (enableSt != MH_OK) {
            BW_LOG_ERROR("PathfindingRouter: MH_EnableHook(%s) failed: %d", label, static_cast<int>(enableSt));
            return false;
        }
        return true;
    };

    if (!installOne(*tickAddr, reinterpret_cast<void*>(&HookedCRouterTick), g_routerTickTarget, g_origRouterTick, "CRouter::Tick")) {
        UninstallPathfindingRouterPatch();
        return false;
    }

    uintptr_t installedSliceAddr = 0;
    uintptr_t installedBeginAddr = 0;
    uintptr_t resolvedAdjustGoalAddr = 0;
    uintptr_t resolvedFootprintCostAddr = 0;
    uintptr_t resolvedMoveCostAddr = 0;

    const bool needSearchSlice = cfg.pathfinding.smartAStar || cfg.pathfinding.fixNodeDropBug;
    if (needSearchSlice) {
        const auto sliceAddr = ScanModuleSectionUnique(
            exeBase, sig::kCRouterSearchSlice.section, sig::kCRouterSearchSlice.pattern);
        if (!sliceAddr || *sliceAddr < textStart || *sliceAddr >= textEnd) {
            BW_LOG_WARN("PathfindingRouter: failed to resolve CRouter::SearchSlice signature.");
            UninstallPathfindingRouterPatch();
            return false;
        }

        const auto sliceBindings = ResolveSearchSliceBindings(
            reinterpret_cast<const uint8_t*>(*sliceAddr),
            static_cast<size_t>(textEnd - *sliceAddr),
            *sliceAddr
        );
        if (!sliceBindings) {
            BW_LOG_WARN("PathfindingRouter: CRouter::SearchSlice byte/helper verification failed.");
            UninstallPathfindingRouterPatch();
            return false;
        }

        g_searchSliceHelpers = MakeSearchSliceHelpers(*sliceBindings);

        std::optional<BeginSearchBindings> beginBindings;
        if (cfg.pathfinding.smartAStar) {
            const auto beginAddr = ScanModuleSectionUnique(
                exeBase, sig::kCRouterBeginSearch.section, sig::kCRouterBeginSearch.pattern);
            const auto moveCostAddr = ScanModuleSectionUnique(
                exeBase, sig::kCRouterMoveCost.section, sig::kCRouterMoveCost.pattern);
            if (!beginAddr || !moveCostAddr ||
                *beginAddr < textStart || *beginAddr >= textEnd ||
                *moveCostAddr < textStart || *moveCostAddr >= textEnd) {
                BW_LOG_WARN(
                    "PathfindingRouter: failed to resolve SmartAStar signatures (BEGIN=%d, MOVE_COST=%d).",
                    beginAddr.has_value() ? 1 : 0,
                    moveCostAddr.has_value() ? 1 : 0
                );
                UninstallPathfindingRouterPatch();
                return false;
            }

            beginBindings = ResolveBeginSearchBindings(
                textSpan->start,
                textSpan->size,
                textStart,
                *beginAddr,
                *sliceAddr,
                sliceBindings->expandSimpleAddr,
                *moveCostAddr
            );
            if (!beginBindings) {
                BW_LOG_WARN("PathfindingRouter: CRouter::BeginSearch/SmartAStar byte verification failed.");
                UninstallPathfindingRouterPatch();
                return false;
            }

            g_smartAStarHelpers = MakeSmartAStarHelpers(*sliceBindings, *beginBindings);
            if (!g_smartAStarHelpers.IsValid()) {
                BW_LOG_WARN("PathfindingRouter: SmartAStar helper table invalid.");
                UninstallPathfindingRouterPatch();
                return false;
            }
        }

        if (!installOne(
                *sliceAddr,
                reinterpret_cast<void*>(&HookedCRouterSearchSlice),
                g_searchSliceTarget,
                g_origSearchSlice,
                "CRouter::SearchSlice")) {
            UninstallPathfindingRouterPatch();
            return false;
        }
        installedSliceAddr = *sliceAddr;

        if (beginBindings) {
            if (!installOne(
                    beginBindings->beginSearchAddr,
                    reinterpret_cast<void*>(&HookedCRouterBeginSearch),
                    g_beginSearchTarget,
                    g_origBeginSearch,
                    "CRouter::BeginSearch")) {
                UninstallPathfindingRouterPatch();
                return false;
            }
            installedBeginAddr = beginBindings->beginSearchAddr;
            resolvedAdjustGoalAddr = beginBindings->adjustGoalAddr;
            resolvedFootprintCostAddr = beginBindings->routerFootprintCostAddr;
            resolvedMoveCostAddr = beginBindings->moveCostAddr;

            if (RegisterMissionLifecycleCallback(&OnPathfindingMissionLifecycle)) {
                g_missionCallbackRegistered = true;
            }
        }
    }

    BW_LOG_INFO(
        "PathfindingRouter: active (Tick=0x%08X, StartJob=0x%08X, Step=0x%08X, BeginSearch=0x%08X, SearchSlice=0x%08X, AdjustGoal=0x%08X, FootprintCost=0x%08X, MoveCost=0x%08X, StepsPerTick=%d, MaxJobs=%d, FixNodeDropBug=%d, SmartAStar=%d).",
        static_cast<unsigned>(*tickAddr),
        static_cast<unsigned>(*startJobAddr),
        static_cast<unsigned>(*stepAddr),
        static_cast<unsigned>(installedBeginAddr),
        static_cast<unsigned>(installedSliceAddr),
        static_cast<unsigned>(resolvedAdjustGoalAddr),
        static_cast<unsigned>(resolvedFootprintCostAddr),
        static_cast<unsigned>(resolvedMoveCostAddr),
        g_pathConfig.routerStepsPerTick,
        g_pathConfig.maxJobsPerTick,
        g_pathConfig.fixNodeDropBug ? 1 : 0,
        g_pathConfig.smartAStar ? 1 : 0
    );
    return true;
}

void UninstallPathfindingRouterPatch() {
    if (!g_installed.exchange(false)) {
        return;
    }

    if (g_missionCallbackRegistered) {
        UnregisterMissionLifecycleCallback(&OnPathfindingMissionLifecycle);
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

    removeOne(g_beginSearchTarget, g_origBeginSearch);
    removeOne(g_searchSliceTarget, g_origSearchSlice);
    removeOne(g_routerTickTarget, g_origRouterTick);

    g_smartAStarSessions.Clear();
    g_routerStartJob.store(nullptr, std::memory_order_release);
    g_routerStep.store(nullptr, std::memory_order_release);
    g_searchSliceHelpers = SearchSliceHelpers{};
    g_smartAStarHelpers = SmartAStarHelpers{};
}

} // namespace bw
