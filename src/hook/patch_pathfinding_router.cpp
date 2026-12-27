#include "hook/patch_pathfinding_router.h"

#include "common/bw_aob.h"
#include "common/bw_logger.h"
#include "common/bw_signatures.h"
#include "hook/bw_game_state.h"
#include "hook/patch_active_pause.h"

#include <MinHook.h>
#include <windows.h>

#include <algorithm>
#include <atomic>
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

inline void* ReadPtr(const void* base, size_t offset) noexcept {
    void* value = nullptr;
    std::memcpy(&value, static_cast<const uint8_t*>(base) + offset, sizeof(value));
    return value;
}

inline void WritePtr(void* base, size_t offset, void* value) noexcept {
    std::memcpy(static_cast<uint8_t*>(base) + offset, &value, sizeof(value));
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
    ScopedUnitFootprintClear(void* router, const SearchSliceHelpers& helpers) noexcept
        : router_(router), helpers_(helpers) {
        InvokeFootprintVfunc(kUnitVtableClearFootprintOffset);
    }

    ~ScopedUnitFootprintClear() noexcept {
        InvokeFootprintVfunc(kUnitVtableRestoreFootprintOffset);
    }

    ScopedUnitFootprintClear(const ScopedUnitFootprintClear&) = delete;
    ScopedUnitFootprintClear& operator=(const ScopedUnitFootprintClear&) = delete;

private:
    void InvokeFootprintVfunc(size_t vtableByteOffset) const noexcept {
        if (!router_ || !helpers_.getOwnerUnit) {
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
        void* const unit = helpers_.getOwnerUnit(unitPath);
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
    const SearchSliceHelpers& helpers_;
};

std::atomic<bool> g_installed{false};
PathfindingConfig g_pathConfig{};

void* g_routerTickTarget = nullptr;
void* g_searchSliceTarget = nullptr;

std::atomic<CRouterTickFn> g_origRouterTick{nullptr};
std::atomic<CRouterVoidFn> g_origSearchSlice{nullptr};
std::atomic<CRouterVoidFn> g_routerStartJob{nullptr};
std::atomic<CRouterVoidFn> g_routerStep{nullptr};

SearchSliceHelpers g_searchSliceHelpers{};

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

void __fastcall HookedCRouterSearchSlice(void* router, void* /*edx*/) {
    ExecuteFixedSearchSlice(
        router,
        g_pathConfig,
        IsSafeSinglePlayerSession(),
        g_origSearchSlice.load(std::memory_order_acquire),
        g_searchSliceHelpers
    );
}

} // namespace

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
        ScopedUnitFootprintClear footprintGuard(router, helpers);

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
                    if (!helpers.nodeSetIsEmpty(closedSet)) {
                        WritePtr(router, kRouterCurrentNodeOffset, helpers.nodeSetTop(closedSet));
                    } else {
                        WritePtr(router, kRouterCurrentNodeOffset, nullptr);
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
    if (cfg.pathfinding.fixNodeDropBug) {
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
    }

    BW_LOG_INFO(
        "PathfindingRouter: active (Tick=0x%08X, StartJob=0x%08X, Step=0x%08X, SearchSlice=0x%08X, StepsPerTick=%d, MaxJobs=%d, FixNodeDropBug=%d).",
        static_cast<unsigned>(*tickAddr),
        static_cast<unsigned>(*startJobAddr),
        static_cast<unsigned>(*stepAddr),
        static_cast<unsigned>(installedSliceAddr),
        g_pathConfig.routerStepsPerTick,
        g_pathConfig.maxJobsPerTick,
        g_pathConfig.fixNodeDropBug ? 1 : 0
    );
    return true;
}

void UninstallPathfindingRouterPatch() {
    if (!g_installed.exchange(false)) {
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

    removeOne(g_searchSliceTarget, g_origSearchSlice);
    removeOne(g_routerTickTarget, g_origRouterTick);

    g_routerStartJob.store(nullptr, std::memory_order_release);
    g_routerStep.store(nullptr, std::memory_order_release);
    g_searchSliceHelpers = SearchSliceHelpers{};
}

} // namespace bw
