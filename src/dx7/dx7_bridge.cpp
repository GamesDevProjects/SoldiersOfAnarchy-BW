#include "dx7/dx7_bridge.h"

#include "dx7/dx7_config.h"
#include "dx7/dx7_surface.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <mutex>

namespace bw::dx7 {

namespace {

std::atomic<uint32_t> g_sceneMode{static_cast<uint32_t>(dx7_bridge::SceneMode::Unknown)};
std::atomic<uint32_t> g_lastNonUnknownSceneMode{static_cast<uint32_t>(dx7_bridge::SceneMode::Unknown)};
std::atomic<bool> g_pendingAssetCacheClear{false};
std::atomic<uint32_t> g_passTag{static_cast<uint32_t>(dx7_bridge::PassTag::Default)};
std::atomic<bool> g_csmReady{false};

std::atomic<bool> g_shadowConfigOverrideActive{false};
std::atomic<bool> g_shadowOverrideEnabled{false};
std::atomic<bool> g_shadowOverrideSkipStockShadowRtt{false};
std::atomic<bool> g_vfxReady{false};
std::atomic<bool> g_vfxConfigOverrideActive{false};
std::atomic<bool> g_vfxOverrideEnabled{false};
std::atomic<bool> g_vfxWeatherConfigOverrideActive{false};
std::atomic<bool> g_vfxWeatherOverrideEnabled{false};

std::atomic<bool> g_worldGeometryEndMarked{false};
std::atomic<bool> g_worldEndMarked{false};
std::atomic<uint64_t> g_worldGeometryEndCount{0u};
std::atomic<uint64_t> g_worldEndCount{0u};

std::mutex g_stage4DataMutex;
std::vector<BwDx7DynamicLight> g_submittedLights;
std::vector<BwDx7LootMarker> g_submittedLootMarkers;
std::vector<BwDx7PauseSegment> g_submittedPauseSegments;
std::vector<BwDx7PauseMarker> g_submittedPauseMarkers;
std::vector<BwDx7GrassBender> g_submittedGrassBenders;
std::vector<BwDx7VfxEvent> g_submittedVfxEvents;
std::vector<BwDx7VfxEmitter> g_submittedVfxEmitters;
bool g_hasSubmittedWeather = false;
BwDx7WeatherState g_submittedWeather{};
std::atomic<uint32_t> g_pauseBannerActive{0u};
std::atomic<uint32_t> g_pauseBannerLanguage{dx7_bridge::kPauseBannerLangEn};
std::atomic<float> g_simTimeSec{0.0f};
std::atomic<uint32_t> g_modelTagHash{0u};
std::atomic<bool> g_charVanillaTag{false};
std::atomic<bool> g_dualPassRecording{false};
std::atomic<bool> g_vfxVanillaTag{false};

struct BoundaryInFlightSlot {
    bool used = false;
    void* userData = nullptr;
    DWORD threadId = 0u;
    uint64_t generation = 0u;
    bool waitingInDrain = false;
    void* waitUserData = nullptr;
    uint64_t waitMaxGeneration = 0u;
};

constexpr size_t kMaxTrackedBoundaryInFlight = 64u;

std::mutex g_boundaryCbMutex;
std::condition_variable g_boundaryCbCv;
BridgeBoundaryCallback g_boundaryCb = nullptr;
void* g_boundaryCbUserData = nullptr;
BridgeBoundaryRetainCallback g_boundaryCbRetain = nullptr;
BridgeBoundaryReleaseCallback g_boundaryCbRelease = nullptr;
uint64_t g_boundaryCbGeneration = 0u;
uint32_t g_boundaryCbInFlight = 0u;
uint32_t g_boundaryCbWaiters = 0u;
uint32_t g_boundaryCbInFlightOverflow = 0u;
uint32_t g_boundaryCbOverflowWaiters = 0u;
std::array<BoundaryInFlightSlot, kMaxTrackedBoundaryInFlight> g_boundaryCbInFlightSlots{};
thread_local uint32_t t_boundaryCbDepth = 0u;
thread_local uint32_t t_boundaryCbOverflowDepth = 0u;

bool SlotMatchesDrainLocked(
    const BoundaryInFlightSlot& slot,
    void* expectedUserData,
    uint64_t maxGen
) noexcept {
    return slot.used &&
           slot.generation <= maxGen &&
           (expectedUserData == nullptr || slot.userData == expectedUserData);
}

// Zero-allocation BFS over the active wait-for graph under g_boundaryCbMutex.
// A waiting thread T has directed wait edges to every other thread Q != T owning an active
// slot matching (T.waitUserData, T.waitMaxGeneration), plus any overflow thread when overflow
// is active. Returns true iff targetTid is reachable from startTid.
bool DoesWaitGraphReachLocked(
    DWORD startTid,
    DWORD targetTid,
    bool targetHasOverflow
) noexcept {
    if (startTid == targetTid) {
        return true;
    }

    std::array<DWORD, kMaxTrackedBoundaryInFlight> queue{};
    size_t queueCount = 0u;
    size_t queueHead = 0u;
    queue[queueCount++] = startTid;

    while (queueHead < queueCount) {
        const DWORD cur = queue[queueHead++];
        for (const BoundaryInFlightSlot& ws : g_boundaryCbInFlightSlots) {
            if (!ws.used || ws.threadId != cur || !ws.waitingInDrain) {
                continue;
            }
            if (targetHasOverflow && cur != targetTid) {
                return true;
            }
            for (const BoundaryInFlightSlot& other : g_boundaryCbInFlightSlots) {
                if (other.threadId == cur ||
                    !SlotMatchesDrainLocked(other, ws.waitUserData, ws.waitMaxGeneration)) {
                    continue;
                }
                if (other.threadId == targetTid) {
                    return true;
                }
                bool seen = false;
                for (size_t i = 0u; i < queueCount; ++i) {
                    if (queue[i] == other.threadId) {
                        seen = true;
                        break;
                    }
                }
                if (!seen && queueCount < queue.size()) {
                    queue[queueCount++] = other.threadId;
                }
            }
        }
    }
    return false;
}

// External callers (selfDepth == 0) strictly drain every matching in-flight callback (and any
// overflow). Single-sided re-entrant callers (selfDepth > 0) drain all non-cyclic other threads
// while exempting their own depth. Simultaneous mutual re-entry detects wait-for cycles under
// g_boundaryCbMutex and breaks the cycle deterministically so callbacks unwind without deadlock;
// retainCb/releaseCb (e.g. Dx7Direct3DDevice::RetainBoundaryDevice/ReleaseBoundaryDevice run in
// outer BoundaryReleaseGuard) preserve userData lifetime until every in-flight invocation exits.
bool HasNonCyclicOtherThreadBoundaryInFlightLocked(
    void* expectedUserData,
    uint64_t maxGen,
    DWORD curTid,
    uint32_t selfDepth,
    uint32_t selfOverflowWaitContribution = 0u
) noexcept {
    if (selfDepth == 0u) {
        if (g_boundaryCbInFlightOverflow > 0u) {
            return true;
        }
        for (const BoundaryInFlightSlot& slot : g_boundaryCbInFlightSlots) {
            if (SlotMatchesDrainLocked(slot, expectedUserData, maxGen)) {
                return true;
            }
        }
        return false;
    }

    const bool selfHasOverflow = (t_boundaryCbOverflowDepth > 0u);
    for (const BoundaryInFlightSlot& slot : g_boundaryCbInFlightSlots) {
        if (slot.threadId != curTid &&
            SlotMatchesDrainLocked(slot, expectedUserData, maxGen) &&
            !DoesWaitGraphReachLocked(slot.threadId, curTid, selfHasOverflow)) {
            return true;
        }
    }

    if (g_boundaryCbInFlightOverflow > t_boundaryCbOverflowDepth) {
        const uint32_t otherOverflow = g_boundaryCbInFlightOverflow - t_boundaryCbOverflowDepth;
        // Exclude this thread's own active ScopedBoundaryDrainWait contribution so wait()
        // compares otherOverflow strictly against OTHER waiting overflow threads.
        const uint32_t otherOverflowWaiters =
            (g_boundaryCbOverflowWaiters > selfOverflowWaitContribution)
                ? (g_boundaryCbOverflowWaiters - selfOverflowWaitContribution)
                : 0u;
        if (otherOverflow > otherOverflowWaiters) {
            return true;
        }
    }
    return false;
}

// Must be constructed and destroyed while holding g_boundaryCbMutex.
struct ScopedBoundaryDrainWait final {
    DWORD curTid = 0u;
    uint32_t addedOverflowWaiters = 0u;

    ScopedBoundaryDrainWait(DWORD tid, void* expectedUserData, uint64_t maxGen) noexcept
        : curTid(tid) {
        ++g_boundaryCbWaiters;
        for (BoundaryInFlightSlot& slot : g_boundaryCbInFlightSlots) {
            if (slot.used && slot.threadId == curTid) {
                slot.waitingInDrain = true;
                slot.waitUserData = expectedUserData;
                slot.waitMaxGeneration = maxGen;
            }
        }
        if (t_boundaryCbOverflowDepth > 0u) {
            addedOverflowWaiters = t_boundaryCbOverflowDepth;
            g_boundaryCbOverflowWaiters += addedOverflowWaiters;
        }
    }

    ~ScopedBoundaryDrainWait() noexcept {
        for (BoundaryInFlightSlot& slot : g_boundaryCbInFlightSlots) {
            if (slot.used && slot.threadId == curTid) {
                slot.waitingInDrain = false;
                slot.waitUserData = nullptr;
                slot.waitMaxGeneration = 0u;
            }
        }
        if (addedOverflowWaiters > 0u) {
            g_boundaryCbOverflowWaiters -= addedOverflowWaiters;
        }
        if (g_boundaryCbWaiters > 0u) {
            --g_boundaryCbWaiters;
        }
    }

    ScopedBoundaryDrainWait(const ScopedBoundaryDrainWait&) = delete;
    ScopedBoundaryDrainWait& operator=(const ScopedBoundaryDrainWait&) = delete;
};

std::mutex g_blastDataMutex;
bool g_pendingBlastClear = false;
bool g_pendingBlastBoundsValid = false;
float g_pendingBlastWorldWidth = 0.0f;
float g_pendingBlastWorldHeight = 0.0f;
std::vector<BwDx7BlastStamp> g_pendingBlastStamps;

std::mutex g_achToastMutex;
std::deque<BwDx7AchievementToast> g_achToastQueue;

std::mutex g_blastCbMutex;
void* g_blastCbCtx = nullptr;
BlastSaveCallback g_blastSaveCb = nullptr;
BlastLoadCallback g_blastLoadCb = nullptr;

std::mutex g_skinnedCharCbMutex;
void* g_skinnedCharCbCtx = nullptr;
SkinnedCharSubmitCallback g_skinnedCharSubmitCb = nullptr;
SkinnedCharEvalSocketCallback g_skinnedCharEvalSocketCb = nullptr;

std::mutex g_vfxCbMutex;
void* g_vfxCbCtx = nullptr;
VfxResolveClassCallback g_vfxResolveCb = nullptr;
std::atomic<bool> g_vfxResolveCbRegistered{false};
void* g_vfxWeatherCbCtx = nullptr;
VfxResolveWeatherCallback g_vfxWeatherResolveCb = nullptr;
std::atomic<bool> g_vfxWeatherResolveCbRegistered{false};

bool IsFiniteVec3(const float v[3]) noexcept {
    return std::isfinite(v[0]) && std::isfinite(v[1]) && std::isfinite(v[2]);
}

void SnapshotQueuedVfxKeys(
    uint64_t (&eventStack)[dx7_bridge::kMaxSubmittedVfxEvents],
    std::vector<uint64_t>& eventOverflow,
    const uint64_t*& outEventPtr,
    size_t& outEventCount,
    uint64_t (&emitterStack)[dx7_bridge::kMaxSubmittedVfxEmitters],
    std::vector<uint64_t>& emitterOverflow,
    const uint64_t*& outEmitterPtr,
    size_t& outEmitterCount
) {
    std::lock_guard<std::mutex> dataLock(g_stage4DataMutex);

    outEventCount = g_submittedVfxEvents.size();
    if (outEventCount == 0u) {
        outEventPtr = nullptr;
    } else if (outEventCount <= dx7_bridge::kMaxSubmittedVfxEvents) {
        for (size_t i = 0u; i < outEventCount; ++i) {
            eventStack[i] = g_submittedVfxEvents[i].eventKey;
        }
        outEventPtr = eventStack;
    } else {
        eventOverflow.clear();
        eventOverflow.reserve(outEventCount);
        for (size_t i = 0u; i < outEventCount; ++i) {
            eventOverflow.push_back(g_submittedVfxEvents[i].eventKey);
        }
        outEventPtr = eventOverflow.data();
    }

    outEmitterCount = g_submittedVfxEmitters.size();
    if (outEmitterCount == 0u) {
        outEmitterPtr = nullptr;
    } else if (outEmitterCount <= dx7_bridge::kMaxSubmittedVfxEmitters) {
        for (size_t i = 0u; i < outEmitterCount; ++i) {
            emitterStack[i] = g_submittedVfxEmitters[i].emitterKey;
        }
        outEmitterPtr = emitterStack;
    } else {
        emitterOverflow.clear();
        emitterOverflow.reserve(outEmitterCount);
        for (size_t i = 0u; i < outEmitterCount; ++i) {
            emitterOverflow.push_back(g_submittedVfxEmitters[i].emitterKey);
        }
        outEmitterPtr = emitterOverflow.data();
    }
}

bool EnqueueOrCoalesceVfxEventLocked(const BwDx7VfxEvent& clean) {
    if (clean.eventKey != 0u) {
        for (const BwDx7VfxEvent& existing : g_submittedVfxEvents) {
            if (existing.eventKey == clean.eventKey) {
                return true;
            }
        }
    }
    if (g_submittedVfxEvents.size() >= dx7_bridge::kMaxSubmittedVfxEvents) {
        return false;
    }
    g_submittedVfxEvents.push_back(clean);
    return true;
}

bool EnqueueOrCoalesceVfxEmitterLocked(const BwDx7VfxEmitter& clean) {
    for (BwDx7VfxEmitter& existing : g_submittedVfxEmitters) {
        if (existing.emitterKey == clean.emitterKey) {
            existing = clean;
            return true;
        }
    }
    if (g_submittedVfxEmitters.size() >= dx7_bridge::kMaxSubmittedVfxEmitters) {
        return false;
    }
    g_submittedVfxEmitters.push_back(clean);
    return true;
}

void NotifyBoundaryCallback(BridgeBoundaryEvent evt) noexcept {
    BridgeBoundaryCallback cb = nullptr;
    void* userData = nullptr;
    BridgeBoundaryReleaseCallback releaseCb = nullptr;
    int slotIdx = -1;
    const DWORD curTid = GetCurrentThreadId();
    {
        std::lock_guard<std::mutex> lock(g_boundaryCbMutex);
        cb = g_boundaryCb;
        userData = g_boundaryCbUserData;
        BridgeBoundaryRetainCallback retainCb = g_boundaryCbRetain;
        releaseCb = g_boundaryCbRelease;
        if (!cb) {
            return;
        }
        if (retainCb != nullptr && !retainCb(userData)) {
            return;
        }
        ++g_boundaryCbInFlight;
        ++t_boundaryCbDepth;
        for (size_t i = 0u; i < g_boundaryCbInFlightSlots.size(); ++i) {
            if (!g_boundaryCbInFlightSlots[i].used) {
                g_boundaryCbInFlightSlots[i].used = true;
                g_boundaryCbInFlightSlots[i].userData = userData;
                g_boundaryCbInFlightSlots[i].threadId = curTid;
                g_boundaryCbInFlightSlots[i].generation = g_boundaryCbGeneration;
                g_boundaryCbInFlightSlots[i].waitingInDrain = false;
                g_boundaryCbInFlightSlots[i].waitUserData = nullptr;
                g_boundaryCbInFlightSlots[i].waitMaxGeneration = 0u;
                slotIdx = static_cast<int>(i);
                break;
            }
        }
        if (slotIdx < 0) {
            ++g_boundaryCbInFlightOverflow;
            ++t_boundaryCbOverflowDepth;
        }
    }

    // Outer guard runs strictly AFTER BoundaryInFlightGuard has decremented t_boundaryCbDepth,
    // cleared the in-flight slot, decremented g_boundaryCbInFlight, and notified g_boundaryCbCv.
    struct BoundaryReleaseGuard {
        BridgeBoundaryReleaseCallback releaseCb = nullptr;
        void* userData = nullptr;
        ~BoundaryReleaseGuard() noexcept {
            if (releaseCb != nullptr) {
                releaseCb(userData);
            }
        }
    } releaseGuard{releaseCb, userData};

    struct BoundaryInFlightGuard {
        int slotIdx = -1;
        ~BoundaryInFlightGuard() noexcept {
            bool shouldNotify = false;
            {
                std::lock_guard<std::mutex> lock(g_boundaryCbMutex);
                if (t_boundaryCbDepth > 0u) {
                    --t_boundaryCbDepth;
                }
                if (slotIdx >= 0 &&
                    static_cast<size_t>(slotIdx) < g_boundaryCbInFlightSlots.size()) {
                    BoundaryInFlightSlot& slot = g_boundaryCbInFlightSlots[static_cast<size_t>(slotIdx)];
                    slot.used = false;
                    slot.userData = nullptr;
                    slot.threadId = 0u;
                    slot.generation = 0u;
                    slot.waitingInDrain = false;
                    slot.waitUserData = nullptr;
                    slot.waitMaxGeneration = 0u;
                } else {
                    if (t_boundaryCbOverflowDepth > 0u) {
                        --t_boundaryCbOverflowDepth;
                    }
                    if (g_boundaryCbInFlightOverflow > 0u) {
                        --g_boundaryCbInFlightOverflow;
                    }
                }
                if (g_boundaryCbInFlight > 0u) {
                    --g_boundaryCbInFlight;
                }
                shouldNotify = (g_boundaryCbWaiters > 0u) || (g_boundaryCbInFlight == 0u);
            }
            if (shouldNotify) {
                g_boundaryCbCv.notify_all();
            }
        }
    } inFlightGuard{slotIdx};

    cb(evt, userData);
}

} // namespace

void SetBridgeSceneMode(uint32_t mode) noexcept {
    const dx7_bridge::SceneMode sanitized = dx7_bridge::SanitizeSceneMode(mode);
    g_sceneMode.store(static_cast<uint32_t>(sanitized), std::memory_order_release);
    if (sanitized != dx7_bridge::SceneMode::Unknown) {
        const dx7_bridge::SceneMode prev = dx7_bridge::SanitizeSceneMode(
            g_lastNonUnknownSceneMode.exchange(
                static_cast<uint32_t>(sanitized),
                std::memory_order_acq_rel
            )
        );
        if ((prev == dx7_bridge::SceneMode::Mission ||
             prev == dx7_bridge::SceneMode::Bunker) &&
            prev != sanitized) {
            RequestBridgeAssetCacheClear();
        }
    }
}

void RequestBridgeAssetCacheClear() noexcept {
    g_pendingAssetCacheClear.store(true, std::memory_order_release);
}

bool ConsumePendingBridgeAssetCacheClear() noexcept {
    const bool pending = g_pendingAssetCacheClear.exchange(false, std::memory_order_acq_rel);
    if (pending) {
        g_lastNonUnknownSceneMode.store(
            static_cast<uint32_t>(dx7_bridge::SceneMode::Unknown),
            std::memory_order_release
        );
    }
    return pending;
}

dx7_bridge::SceneMode GetBridgeSceneMode() noexcept {
    return dx7_bridge::SanitizeSceneMode(g_sceneMode.load(std::memory_order_acquire));
}

void SetBridgePassTag(uint32_t tag) noexcept {
    const dx7_bridge::PassTag sanitized = dx7_bridge::SanitizePassTag(tag);
    g_passTag.store(static_cast<uint32_t>(sanitized), std::memory_order_release);
}

dx7_bridge::PassTag GetBridgePassTag() noexcept {
    return dx7_bridge::SanitizePassTag(g_passTag.load(std::memory_order_acquire));
}

void SetBridgeCsmReady(bool ready) noexcept {
    g_csmReady.store(ready, std::memory_order_release);
}

bool IsBridgeCsmReady() noexcept {
    return g_csmReady.load(std::memory_order_acquire);
}

bool IsBridgeCsmActive() {
    if (GetBridgeSceneMode() != dx7_bridge::SceneMode::Mission) {
        return false;
    }
    if (!IsBridgeCsmReady()) {
        return false;
    }

    if (g_shadowConfigOverrideActive.load(std::memory_order_acquire)) {
        return g_shadowOverrideEnabled.load(std::memory_order_acquire);
    }

    const Dx7Config cfg = GetDx7Config();
    return cfg.shadows.enabled;
}

bool ShouldSkipStockShadowRtt() {
    // Fast lock-free checks first so non-Mission or pre-CSM calls avoid touching config mutex.
    if (GetBridgeSceneMode() != dx7_bridge::SceneMode::Mission) {
        return false;
    }
    if (!IsBridgeCsmReady()) {
        return false;
    }

    if (g_shadowConfigOverrideActive.load(std::memory_order_acquire)) {
        return g_shadowOverrideEnabled.load(std::memory_order_acquire) &&
               g_shadowOverrideSkipStockShadowRtt.load(std::memory_order_acquire);
    }

    const Dx7Config cfg = GetDx7Config();
    return cfg.shadows.enabled && cfg.shadows.skipStockShadowRtt;
}

void BeginBridgeFrame() noexcept {
    g_worldGeometryEndMarked.store(false, std::memory_order_release);
    g_worldEndMarked.store(false, std::memory_order_release);
    g_charVanillaTag.store(false, std::memory_order_release);
    g_dualPassRecording.store(false, std::memory_order_release);
    g_vfxVanillaTag.store(false, std::memory_order_release);
    std::lock_guard<std::mutex> lock(g_stage4DataMutex);
    g_submittedLights.clear();
    g_submittedLootMarkers.clear();
    g_submittedPauseSegments.clear();
    g_submittedPauseMarkers.clear();
    g_submittedGrassBenders.clear();
    g_submittedVfxEvents.clear();
    g_submittedVfxEmitters.clear();
    g_hasSubmittedWeather = false;
    g_submittedWeather = BwDx7WeatherState{};
}

void MarkBridgeWorldGeometryEnd() noexcept {
    g_worldGeometryEndMarked.store(true, std::memory_order_release);
    g_worldGeometryEndCount.fetch_add(1u, std::memory_order_relaxed);
    NotifyBoundaryCallback(BridgeBoundaryEvent::WorldGeometryEnd);
}

void MarkBridgeWorldEnd() noexcept {
    g_worldEndMarked.store(true, std::memory_order_release);
    g_worldEndCount.fetch_add(1u, std::memory_order_relaxed);
    NotifyBoundaryCallback(BridgeBoundaryEvent::WorldEnd);
}

void SubmitBridgeLight(const BwDx7DynamicLight* light) noexcept {
    if (!light) {
        return;
    }
    if (light->type != dx7_bridge::kDynamicLightTypePoint &&
        light->type != dx7_bridge::kDynamicLightTypeSpot) {
        return;
    }
    if (!IsFiniteVec3(light->pos) ||
        !IsFiniteVec3(light->color) ||
        !std::isfinite(light->radius) ||
        light->radius <= 0.0f ||
        !std::isfinite(light->intensity) ||
        light->intensity <= 0.0f) {
        return;
    }

    BwDx7DynamicLight sanitized = *light;
    if (sanitized.type == dx7_bridge::kDynamicLightTypeSpot) {
        if (!IsFiniteVec3(sanitized.dir) || !std::isfinite(sanitized.coneCos)) {
            return;
        }
        const float lenSq =
            sanitized.dir[0] * sanitized.dir[0] +
            sanitized.dir[1] * sanitized.dir[1] +
            sanitized.dir[2] * sanitized.dir[2];
        if (!std::isfinite(lenSq) || lenSq <= 1.0e-8f) {
            return;
        }
        const float invLen = 1.0f / std::sqrt(lenSq);
        sanitized.dir[0] *= invLen;
        sanitized.dir[1] *= invLen;
        sanitized.dir[2] *= invLen;
        sanitized.coneCos = std::clamp(sanitized.coneCos, -1.0f, 1.0f);
    }

    std::lock_guard<std::mutex> lock(g_stage4DataMutex);
    if (g_submittedLights.size() >= dx7_bridge::kMaxSubmittedDynamicLights) {
        return;
    }
    g_submittedLights.push_back(sanitized);
}

void SubmitBridgeLootMarkers(const BwDx7LootMarker* markers, uint32_t count) noexcept {
    std::lock_guard<std::mutex> lock(g_stage4DataMutex);
    g_submittedLootMarkers.clear();
    if (!markers || count == 0u) {
        return;
    }

    const uint32_t capped = std::min(count, dx7_bridge::kMaxSubmittedLootMarkers);
    g_submittedLootMarkers.reserve(capped);
    for (uint32_t i = 0u; i < capped; ++i) {
        const BwDx7LootMarker& m = markers[i];
        if (!IsFiniteVec3(m.pos)) {
            continue;
        }
        if (m.kind != dx7_bridge::kLootMarkerKindItem &&
            m.kind != dx7_bridge::kLootMarkerKindCrate) {
            continue;
        }
        g_submittedLootMarkers.push_back(m);
    }
}

void SetBridgePauseBanner(const BwDx7PauseBannerState* state) noexcept {
    if (!state || state->active == 0u) {
        g_pauseBannerActive.store(0u, std::memory_order_release);
        return;
    }
    const uint32_t lang = (state->language == dx7_bridge::kPauseBannerLangRu)
        ? dx7_bridge::kPauseBannerLangRu
        : dx7_bridge::kPauseBannerLangEn;
    g_pauseBannerLanguage.store(lang, std::memory_order_release);
    g_pauseBannerActive.store(1u, std::memory_order_release);
}

void SubmitBridgePauseOverlay(
    const BwDx7PauseSegment* segments,
    uint32_t segmentCount,
    const BwDx7PauseMarker* markers,
    uint32_t markerCount
) noexcept {
    std::lock_guard<std::mutex> lock(g_stage4DataMutex);
    g_submittedPauseSegments.clear();
    g_submittedPauseMarkers.clear();

    if (segments && segmentCount > 0u) {
        const uint32_t cappedSegs = std::min(segmentCount, dx7_bridge::kMaxSubmittedPauseSegments);
        g_submittedPauseSegments.reserve(cappedSegs);
        for (uint32_t i = 0u; i < cappedSegs; ++i) {
            const BwDx7PauseSegment& s = segments[i];
            if (!IsFiniteVec3(s.p0) || !IsFiniteVec3(s.p1)) {
                continue;
            }
            BwDx7PauseSegment clean = s;
            clean.flags &= dx7_bridge::kPauseSegmentFlagSelected;
            g_submittedPauseSegments.push_back(clean);
        }
    }

    if (markers && markerCount > 0u) {
        const uint32_t cappedMarkers = std::min(markerCount, dx7_bridge::kMaxSubmittedPauseMarkers);
        g_submittedPauseMarkers.reserve(cappedMarkers);
        for (uint32_t i = 0u; i < cappedMarkers; ++i) {
            const BwDx7PauseMarker& m = markers[i];
            if (!IsFiniteVec3(m.pos) || !std::isfinite(m.alpha) || m.alpha <= 0.0f) {
                continue;
            }
            if (m.kind != dx7_bridge::kPauseMarkerKindAllyDest &&
                m.kind != dx7_bridge::kPauseMarkerKindSelectedDest &&
                m.kind != dx7_bridge::kPauseMarkerKindFailed) {
                continue;
            }
            BwDx7PauseMarker clean = m;
            clean.alpha = std::clamp(clean.alpha, 0.0f, 1.0f);
            g_submittedPauseMarkers.push_back(clean);
        }
    }
}

void SetBridgeSimTime(float simTimeSec) noexcept {
    if (!std::isfinite(simTimeSec)) {
        return;
    }
    const float clamped = (simTimeSec < 0.0f) ? 0.0f : simTimeSec;
    g_simTimeSec.store(clamped, std::memory_order_release);
}

float GetBridgeSimTime() noexcept {
    return g_simTimeSec.load(std::memory_order_acquire);
}

void SubmitBridgeGrassBenders(const BwDx7GrassBender* benders, uint32_t count) noexcept {
    std::lock_guard<std::mutex> lock(g_stage4DataMutex);
    g_submittedGrassBenders.clear();
    if (!benders || count == 0u) {
        return;
    }

    const uint32_t capped = std::min(count, dx7_bridge::kMaxSubmittedGrassBenders);
    g_submittedGrassBenders.reserve(capped);
    for (uint32_t i = 0u; i < capped; ++i) {
        const BwDx7GrassBender& b = benders[i];
        if (!IsFiniteVec3(b.pos) ||
            !std::isfinite(b.radius) || b.radius <= 0.0f ||
            !std::isfinite(b.strength) || b.strength <= 0.0f) {
            continue;
        }
        BwDx7GrassBender clean = b;
        clean.flags &= dx7_bridge::kGrassBenderFlagAllMask;
        g_submittedGrassBenders.push_back(clean);
    }
}

std::vector<BwDx7GrassBender> CopyBridgeSubmittedGrassBenders() {
    std::lock_guard<std::mutex> lock(g_stage4DataMutex);
    return g_submittedGrassBenders;
}

void SetBridgeModelTag(uint32_t modelTagHash) noexcept {
    g_modelTagHash.store(modelTagHash, std::memory_order_release);
}

uint32_t GetBridgeModelTag() noexcept {
    return g_modelTagHash.load(std::memory_order_acquire);
}

void TagBridgeTextureSurface(void* ddsSurface7, const char* vfsPath) noexcept {
    if (!ddsSurface7 || !vfsPath || vfsPath[0] == '\0') {
        return;
    }
    Dx7Surface* surf = Dx7Surface::FromInterface(static_cast<IDirectDrawSurface7*>(ddsSurface7));
    if (!surf) {
        return;
    }
    try {
        surf->SetTextureTag(vfsPath);
    } catch (...) {
        // Best-effort tagging: never throw across C ABI boundary.
    }
}

void SetBridgeMapBounds(float worldWidth, float worldHeight) noexcept {
    if (!std::isfinite(worldWidth) || !std::isfinite(worldHeight) ||
        worldWidth < kMinBlastMapBound || worldWidth > kMaxBlastMapBound ||
        worldHeight < kMinBlastMapBound || worldHeight > kMaxBlastMapBound) {
        return;
    }
    std::lock_guard<std::mutex> lock(g_blastDataMutex);
    g_pendingBlastBoundsValid = true;
    g_pendingBlastWorldWidth = worldWidth;
    g_pendingBlastWorldHeight = worldHeight;
}

void SubmitBridgeBlastStamps(const BwDx7BlastStamp* stamps, uint32_t count) noexcept {
    if (!stamps || count == 0u) {
        return;
    }
    const uint32_t capped = std::min(count, dx7_bridge::kMaxSubmittedBlastStampsPerCall);
    try {
        std::lock_guard<std::mutex> lock(g_blastDataMutex);
        for (uint32_t i = 0u; i < capped; ++i) {
            if (g_pendingBlastStamps.size() >= kMaxPendingBlastStamps) {
                break;
            }
            const BwDx7BlastStamp& s = stamps[i];
            if (!std::isfinite(s.pos[0]) || !std::isfinite(s.pos[1]) ||
                !std::isfinite(s.radius) || s.radius <= 0.0f ||
                !std::isfinite(s.strength) || s.strength <= 0.0f) {
                continue;
            }
            BwDx7BlastStamp clean = s;
            clean.strength = std::clamp(clean.strength, 0.0f, 1.0f);
            clean.flags &= dx7_bridge::kBlastStampFlagFire;
            g_pendingBlastStamps.push_back(clean);
        }
    } catch (...) {
        // Never throw across C ABI boundary.
    }
}

void ClearBridgeBlastMask() noexcept {
    std::lock_guard<std::mutex> lock(g_blastDataMutex);
    g_pendingBlastClear = true;
    g_pendingBlastStamps.clear();
}

bool SaveBridgeBlastMask(const wchar_t* sidecarPath) noexcept {
    if (!sidecarPath || sidecarPath[0] == L'\0') {
        return false;
    }
    std::lock_guard<std::mutex> lock(g_blastCbMutex);
    if (!g_blastSaveCb) {
        return false;
    }
    try {
        return g_blastSaveCb(g_blastCbCtx, sidecarPath);
    } catch (...) {
        return false;
    }
}

bool LoadBridgeBlastMask(const wchar_t* sidecarPath) noexcept {
    if (!sidecarPath || sidecarPath[0] == L'\0') {
        return false;
    }
    std::lock_guard<std::mutex> lock(g_blastCbMutex);
    if (!g_blastLoadCb) {
        return false;
    }
    try {
        return g_blastLoadCb(g_blastCbCtx, sidecarPath);
    } catch (...) {
        return false;
    }
}

bool DrainPendingBlastOps(PendingBlastOps& outOps) {
    outOps.hasClear = false;
    outOps.hasBounds = false;
    outOps.worldWidth = 0.0f;
    outOps.worldHeight = 0.0f;
    outOps.stamps.clear();

    std::lock_guard<std::mutex> lock(g_blastDataMutex);
    const bool any = g_pendingBlastClear || g_pendingBlastBoundsValid || !g_pendingBlastStamps.empty();
    if (!any) {
        return false;
    }
    outOps.hasClear = g_pendingBlastClear;
    outOps.hasBounds = g_pendingBlastBoundsValid;
    outOps.worldWidth = g_pendingBlastWorldWidth;
    outOps.worldHeight = g_pendingBlastWorldHeight;
    outOps.stamps.swap(g_pendingBlastStamps);

    g_pendingBlastClear = false;
    g_pendingBlastBoundsValid = false;
    g_pendingBlastWorldWidth = 0.0f;
    g_pendingBlastWorldHeight = 0.0f;
    g_pendingBlastStamps.clear();
    return true;
}

void SetBlastPersistenceCallbacks(
    void* ctx,
    BlastSaveCallback saveCb,
    BlastLoadCallback loadCb
) noexcept {
    std::lock_guard<std::mutex> lock(g_blastCbMutex);
    g_blastCbCtx = ctx;
    g_blastSaveCb = saveCb;
    g_blastLoadCb = loadCb;
}

void ClearBlastPersistenceCallbacks(void* expectedCtx) noexcept {
    std::lock_guard<std::mutex> lock(g_blastCbMutex);
    if (expectedCtx == nullptr || g_blastCbCtx == expectedCtx) {
        g_blastCbCtx = nullptr;
        g_blastSaveCb = nullptr;
        g_blastLoadCb = nullptr;
    }
}

bool SubmitBridgeSkinnedChar(const BwSkinnedCharDrawDesc* desc) noexcept {
    if (!desc || desc->structSize != sizeof(BwSkinnedCharDrawDesc)) {
        return false;
    }
    std::lock_guard<std::mutex> lock(g_skinnedCharCbMutex);
    if (!g_skinnedCharSubmitCb) {
        return false;
    }
    try {
        return g_skinnedCharSubmitCb(g_skinnedCharCbCtx, desc);
    } catch (...) {
        return false;
    }
}

bool EvalBridgeCharSocket(
    uint64_t entityKey,
    uint32_t rigId,
    uint32_t animStemHash,
    float floatFrame,
    uint32_t socketId,
    float outMatrix16[16]
) noexcept {
    if (!outMatrix16 || !std::isfinite(floatFrame)) {
        return false;
    }
    std::lock_guard<std::mutex> lock(g_skinnedCharCbMutex);
    if (!g_skinnedCharEvalSocketCb) {
        return false;
    }
    try {
        return g_skinnedCharEvalSocketCb(
            g_skinnedCharCbCtx,
            entityKey,
            rigId,
            animStemHash,
            floatFrame,
            socketId,
            outMatrix16
        );
    } catch (...) {
        return false;
    }
}

void SetSkinnedCharCallbacks(
    void* ctx,
    SkinnedCharSubmitCallback submitCb,
    SkinnedCharEvalSocketCallback evalSocketCb
) noexcept {
    std::lock_guard<std::mutex> lock(g_skinnedCharCbMutex);
    g_skinnedCharCbCtx = ctx;
    g_skinnedCharSubmitCb = submitCb;
    g_skinnedCharEvalSocketCb = evalSocketCb;
}

void ClearSkinnedCharCallbacks(void* expectedCtx) noexcept {
    std::lock_guard<std::mutex> lock(g_skinnedCharCbMutex);
    if (expectedCtx == nullptr || g_skinnedCharCbCtx == expectedCtx) {
        g_skinnedCharCbCtx = nullptr;
        g_skinnedCharSubmitCb = nullptr;
        g_skinnedCharEvalSocketCb = nullptr;
    }
}

void SetBridgeCharVanillaTag(uint32_t enabled) noexcept {
    g_charVanillaTag.store(enabled != 0u, std::memory_order_release);
}

bool IsBridgeCharVanillaTagActive() noexcept {
    return g_charVanillaTag.load(std::memory_order_acquire);
}

void SetBridgeDualPassRecording(bool active) noexcept {
    g_dualPassRecording.store(active, std::memory_order_release);
}

bool IsBridgeDualPassRecording() noexcept {
    return g_dualPassRecording.load(std::memory_order_acquire);
}

bool SubmitBridgeVfxEvent(const BwDx7VfxEvent* evt) noexcept {
    if (!evt || evt->structSize != sizeof(BwDx7VfxEvent)) {
        return false;
    }
    if (evt->classIdHash == 0u ||
        !IsFiniteVec3(evt->origin) ||
        !std::isfinite(evt->scale) || evt->scale <= 0.0f ||
        !std::isfinite(evt->startTimeSec)) {
        return false;
    }

    BwDx7VfxEvent clean = *evt;
    clean.flags &= dx7_bridge::kVfxFlagAllMask;
    clean.reserved0 = 0u;
    clean.reserved1 = 0u;
    if ((clean.flags & dx7_bridge::kVfxFlagHasForward) != 0u) {
        if (!IsFiniteVec3(clean.forward)) {
            clean.flags &= ~dx7_bridge::kVfxFlagHasForward;
            clean.forward[0] = 0.0f;
            clean.forward[1] = 0.0f;
            clean.forward[2] = 1.0f;
        } else {
            const float lenSq =
                clean.forward[0] * clean.forward[0] +
                clean.forward[1] * clean.forward[1] +
                clean.forward[2] * clean.forward[2];
            if (!std::isfinite(lenSq) || lenSq <= 1.0e-8f) {
                clean.flags &= ~dx7_bridge::kVfxFlagHasForward;
                clean.forward[0] = 0.0f;
                clean.forward[1] = 0.0f;
                clean.forward[2] = 1.0f;
            } else {
                const float invLen = 1.0f / std::sqrt(lenSq);
                clean.forward[0] *= invLen;
                clean.forward[1] *= invLen;
                clean.forward[2] *= invLen;
            }
        }
    } else {
        clean.forward[0] = 0.0f;
        clean.forward[1] = 0.0f;
        clean.forward[2] = 1.0f;
    }

    // When a D3D11Backend callback is registered, verify active VFX state, catalog/preset
    // availability, and instance pool capacity (strict lock order: g_vfxCbMutex -> contextMutex_
    // and g_vfxCbMutex -> g_stage4DataMutex, never nesting contextMutex_ with g_stage4DataMutex).
    // When no backend callback is registered, preserve standalone bridge-test queueing fallback.
    if (g_vfxResolveCbRegistered.load(std::memory_order_acquire)) {
        if (!IsBridgeVfxActive()) {
            return false;
        }
        try {
            std::lock_guard<std::mutex> cbLock(g_vfxCbMutex);
            if (!g_vfxResolveCb) {
                return false;
            }
            uint64_t pendingEventStack[dx7_bridge::kMaxSubmittedVfxEvents]{};
            std::vector<uint64_t> pendingEventOverflow;
            const uint64_t* pendingEventPtr = nullptr;
            size_t pendingEventCount = 0u;
            uint64_t pendingEmitterStack[dx7_bridge::kMaxSubmittedVfxEmitters]{};
            std::vector<uint64_t> pendingEmitterOverflow;
            const uint64_t* pendingEmitterPtr = nullptr;
            size_t pendingEmitterCount = 0u;
            SnapshotQueuedVfxKeys(
                pendingEventStack,
                pendingEventOverflow,
                pendingEventPtr,
                pendingEventCount,
                pendingEmitterStack,
                pendingEmitterOverflow,
                pendingEmitterPtr,
                pendingEmitterCount
            );
            const VfxResolveDecision decision = g_vfxResolveCb(
                g_vfxCbCtx,
                clean.classIdHash,
                clean.scale,
                clean.eventKey,
                /*isSustained=*/false,
                pendingEventPtr,
                pendingEventCount,
                pendingEmitterPtr,
                pendingEmitterCount
            );
            if (decision == VfxResolveDecision::Reject) {
                return false;
            }
            if (decision == VfxResolveDecision::SuppressOnly) {
                return true;
            }
            std::lock_guard<std::mutex> dataLock(g_stage4DataMutex);
            return EnqueueOrCoalesceVfxEventLocked(clean);
        } catch (...) {
            // Never throw across C ABI boundary.
            return false;
        }
    }

    try {
        std::lock_guard<std::mutex> lock(g_stage4DataMutex);
        return EnqueueOrCoalesceVfxEventLocked(clean);
    } catch (...) {
        // Never throw across C ABI boundary.
        return false;
    }
}

bool SubmitBridgeVfxEmitter(const BwDx7VfxEmitter* emitter) noexcept {
    if (!emitter || emitter->structSize != sizeof(BwDx7VfxEmitter)) {
        return false;
    }
    if (emitter->emitterKey == 0u ||
        emitter->classIdHash == 0u ||
        !IsFiniteVec3(emitter->origin) ||
        !std::isfinite(emitter->scale) || emitter->scale <= 0.0f) {
        return false;
    }

    BwDx7VfxEmitter clean = *emitter;
    clean.flags &= dx7_bridge::kVfxFlagAllMask;
    clean.reserved0 = 0u;
    clean.reserved1 = 0u;
    if ((clean.flags & dx7_bridge::kVfxFlagHasEndPos) != 0u) {
        if (!IsFiniteVec3(clean.endPos)) {
            clean.flags &= ~dx7_bridge::kVfxFlagHasEndPos;
            clean.endPos[0] = clean.origin[0];
            clean.endPos[1] = clean.origin[1];
            clean.endPos[2] = clean.origin[2];
        }
    } else {
        clean.endPos[0] = clean.origin[0];
        clean.endPos[1] = clean.origin[1];
        clean.endPos[2] = clean.origin[2];
    }

    if ((clean.flags & dx7_bridge::kVfxFlagHasForward) != 0u) {
        if (!IsFiniteVec3(clean.forward)) {
            clean.flags &= ~dx7_bridge::kVfxFlagHasForward;
            clean.forward[0] = 0.0f;
            clean.forward[1] = 0.0f;
            clean.forward[2] = 1.0f;
        } else {
            const float lenSq =
                clean.forward[0] * clean.forward[0] +
                clean.forward[1] * clean.forward[1] +
                clean.forward[2] * clean.forward[2];
            if (!std::isfinite(lenSq) || lenSq <= 1.0e-8f) {
                clean.flags &= ~dx7_bridge::kVfxFlagHasForward;
                clean.forward[0] = 0.0f;
                clean.forward[1] = 0.0f;
                clean.forward[2] = 1.0f;
            } else {
                const float invLen = 1.0f / std::sqrt(lenSq);
                clean.forward[0] *= invLen;
                clean.forward[1] *= invLen;
                clean.forward[2] *= invLen;
            }
        }
    } else {
        clean.forward[0] = 0.0f;
        clean.forward[1] = 0.0f;
        clean.forward[2] = 1.0f;
    }

    if (g_vfxResolveCbRegistered.load(std::memory_order_acquire)) {
        if (!IsBridgeVfxActive()) {
            return false;
        }
        try {
            std::lock_guard<std::mutex> cbLock(g_vfxCbMutex);
            if (!g_vfxResolveCb) {
                return false;
            }
            uint64_t pendingEventStack[dx7_bridge::kMaxSubmittedVfxEvents]{};
            std::vector<uint64_t> pendingEventOverflow;
            const uint64_t* pendingEventPtr = nullptr;
            size_t pendingEventCount = 0u;
            uint64_t pendingEmitterStack[dx7_bridge::kMaxSubmittedVfxEmitters]{};
            std::vector<uint64_t> pendingEmitterOverflow;
            const uint64_t* pendingEmitterPtr = nullptr;
            size_t pendingEmitterCount = 0u;
            SnapshotQueuedVfxKeys(
                pendingEventStack,
                pendingEventOverflow,
                pendingEventPtr,
                pendingEventCount,
                pendingEmitterStack,
                pendingEmitterOverflow,
                pendingEmitterPtr,
                pendingEmitterCount
            );
            const VfxResolveDecision decision = g_vfxResolveCb(
                g_vfxCbCtx,
                clean.classIdHash,
                clean.scale,
                clean.emitterKey,
                /*isSustained=*/true,
                pendingEventPtr,
                pendingEventCount,
                pendingEmitterPtr,
                pendingEmitterCount
            );
            if (decision == VfxResolveDecision::Reject) {
                return false;
            }
            if (decision == VfxResolveDecision::SuppressOnly) {
                return true;
            }
            std::lock_guard<std::mutex> dataLock(g_stage4DataMutex);
            return EnqueueOrCoalesceVfxEmitterLocked(clean);
        } catch (...) {
            // Never throw across C ABI boundary.
            return false;
        }
    }

    try {
        std::lock_guard<std::mutex> lock(g_stage4DataMutex);
        return EnqueueOrCoalesceVfxEmitterLocked(clean);
    } catch (...) {
        // Never throw across C ABI boundary.
        return false;
    }
}

std::vector<BwDx7VfxEvent> CopyBridgeSubmittedVfxEvents() {
    std::lock_guard<std::mutex> lock(g_stage4DataMutex);
    return g_submittedVfxEvents;
}

std::vector<BwDx7VfxEmitter> CopyBridgeSubmittedVfxEmitters() {
    std::lock_guard<std::mutex> lock(g_stage4DataMutex);
    return g_submittedVfxEmitters;
}

void SetBridgeVfxVanillaTag(uint32_t enabled) noexcept {
    g_vfxVanillaTag.store(enabled != 0u, std::memory_order_release);
}

bool IsBridgeVfxVanillaTagActive() noexcept {
    return g_vfxVanillaTag.load(std::memory_order_acquire);
}

void SetBridgeVfxReady(bool ready) noexcept {
    g_vfxReady.store(ready, std::memory_order_release);
}

bool IsBridgeVfxReady() noexcept {
    return g_vfxReady.load(std::memory_order_acquire);
}

bool IsBridgeVfxActive() {
    if (GetBridgeSceneMode() != dx7_bridge::SceneMode::Mission) {
        return false;
    }
    if (!IsBridgeVfxReady()) {
        return false;
    }
    if (g_vfxConfigOverrideActive.load(std::memory_order_acquire)) {
        return g_vfxOverrideEnabled.load(std::memory_order_acquire);
    }
    // When D3D11Backend is registered, g_vfxReady already reflects the backend's effective
    // GraphicsConfig (including SetGraphicsConfigOverride), F9 live vanilla preview, and
    // verified loaded VFX catalog/preset availability.
    if (g_vfxResolveCbRegistered.load(std::memory_order_acquire)) {
        return true;
    }
    const Dx7Config cfg = GetDx7Config();
    return cfg.graphics.hdContent && cfg.graphics.vfxOverhaul;
}

void SetVfxResolveCallback(void* ctx, VfxResolveClassCallback resolveCb) noexcept {
    std::lock_guard<std::mutex> lock(g_vfxCbMutex);
    g_vfxCbCtx = ctx;
    g_vfxResolveCb = resolveCb;
    g_vfxResolveCbRegistered.store(resolveCb != nullptr, std::memory_order_release);
}

void ClearVfxResolveCallback(void* expectedCtx) noexcept {
    std::lock_guard<std::mutex> lock(g_vfxCbMutex);
    if (expectedCtx == nullptr || g_vfxCbCtx == expectedCtx) {
        g_vfxCbCtx = nullptr;
        g_vfxResolveCb = nullptr;
        g_vfxResolveCbRegistered.store(false, std::memory_order_release);
    }
}

bool SubmitBridgeWeather(const BwDx7WeatherState* state) noexcept {
    if (!state || state->structSize != sizeof(BwDx7WeatherState)) {
        return false;
    }
    if (state->weatherType != dx7_bridge::kWeatherTypeRain &&
        state->weatherType != dx7_bridge::kWeatherTypeSnow) {
        return false;
    }
    if (!std::isfinite(state->intensity)) {
        return false;
    }
    const float clampedIntensity = std::clamp(state->intensity, 0.0f, 1.5f);
    if (clampedIntensity <= 0.0f) {
        return false;
    }

    if (!IsBridgeVfxActive()) {
        return false;
    }
    if (g_vfxWeatherConfigOverrideActive.load(std::memory_order_acquire) &&
        !g_vfxWeatherOverrideEnabled.load(std::memory_order_acquire)) {
        return false;
    }

    if (g_vfxWeatherResolveCbRegistered.load(std::memory_order_acquire)) {
        bool handled = false;
        {
            std::lock_guard<std::mutex> cbLock(g_vfxCbMutex);
            if (!g_vfxWeatherResolveCb) {
                return false;
            }
            try {
                handled = g_vfxWeatherResolveCb(g_vfxWeatherCbCtx, state->weatherType);
            } catch (...) {
                return false;
            }
        }
        if (!handled) {
            return false;
        }
    } else if (!g_vfxWeatherConfigOverrideActive.load(std::memory_order_acquire)) {
        const Dx7Config cfg = GetDx7Config();
        if (!cfg.graphics.vfxWeather) {
            return false;
        }
    }

    BwDx7WeatherState clean = *state;
    clean.intensity = clampedIntensity;
    clean.flags &= dx7_bridge::kWeatherFlagAllMask;

    if ((clean.flags & dx7_bridge::kWeatherFlagHasWindVel) != 0u) {
        if (!IsFiniteVec3(clean.windVel)) {
            clean.flags &= ~dx7_bridge::kWeatherFlagHasWindVel;
            clean.windVel[0] = 0.0f;
            clean.windVel[1] = 0.0f;
            clean.windVel[2] = 0.0f;
        }
    } else {
        clean.windVel[0] = 0.0f;
        clean.windVel[1] = 0.0f;
        clean.windVel[2] = 0.0f;
    }

    if (!std::isfinite(clean.terrainFallbackZ)) {
        clean.terrainFallbackZ = 0.0f;
    }
    if ((clean.flags & dx7_bridge::kWeatherFlagHasTerrainGrid) != 0u) {
        if (!std::isfinite(clean.terrainCenterX) ||
            !std::isfinite(clean.terrainCenterY) ||
            !std::isfinite(clean.terrainHalfExtent) ||
            clean.terrainHalfExtent <= 1.0e-4f) {
            clean.flags &= ~dx7_bridge::kWeatherFlagHasTerrainGrid;
            clean.terrainCenterX = 0.0f;
            clean.terrainCenterY = 0.0f;
            clean.terrainHalfExtent = 0.0f;
        } else {
            for (uint32_t i = 0u; i < dx7_bridge::kWeatherTerrainGridCount; ++i) {
                if (!std::isfinite(clean.terrainZ[i])) {
                    clean.terrainZ[i] = clean.terrainFallbackZ;
                }
            }
        }
    }

    try {
        std::lock_guard<std::mutex> lock(g_stage4DataMutex);
        g_submittedWeather = clean;
        g_hasSubmittedWeather = true;
        return true;
    } catch (...) {
        return false;
    }
}

bool CopyBridgeSubmittedWeather(BwDx7WeatherState& outState) noexcept {
    std::lock_guard<std::mutex> lock(g_stage4DataMutex);
    if (!g_hasSubmittedWeather) {
        outState = BwDx7WeatherState{};
        return false;
    }
    outState = g_submittedWeather;
    return true;
}

void SetVfxWeatherResolveCallback(void* ctx, VfxResolveWeatherCallback resolveCb) noexcept {
    std::lock_guard<std::mutex> lock(g_vfxCbMutex);
    g_vfxWeatherCbCtx = ctx;
    g_vfxWeatherResolveCb = resolveCb;
    g_vfxWeatherResolveCbRegistered.store(resolveCb != nullptr, std::memory_order_release);
}

void ClearVfxWeatherResolveCallback(void* expectedCtx) noexcept {
    std::lock_guard<std::mutex> lock(g_vfxCbMutex);
    if (expectedCtx == nullptr || g_vfxWeatherCbCtx == expectedCtx) {
        g_vfxWeatherCbCtx = nullptr;
        g_vfxWeatherResolveCb = nullptr;
        g_vfxWeatherResolveCbRegistered.store(false, std::memory_order_release);
    }
}

BridgeFrameMarkers GetBridgeFrameMarkers() noexcept {
    BridgeFrameMarkers out{};
    out.worldGeometryEndMarked = g_worldGeometryEndMarked.load(std::memory_order_acquire);
    out.worldEndMarked = g_worldEndMarked.load(std::memory_order_acquire);
    out.worldGeometryEndCount = g_worldGeometryEndCount.load(std::memory_order_acquire);
    out.worldEndCount = g_worldEndCount.load(std::memory_order_acquire);
    return out;
}

BwDx7PauseBannerState GetBridgePauseBanner() noexcept {
    BwDx7PauseBannerState out{};
    out.active = g_pauseBannerActive.load(std::memory_order_acquire);
    out.language = g_pauseBannerLanguage.load(std::memory_order_acquire);
    return out;
}

std::vector<BwDx7DynamicLight> CopyBridgeSubmittedLights() {
    std::lock_guard<std::mutex> lock(g_stage4DataMutex);
    return g_submittedLights;
}

std::vector<BwDx7LootMarker> CopyBridgeSubmittedLootMarkers() {
    std::lock_guard<std::mutex> lock(g_stage4DataMutex);
    return g_submittedLootMarkers;
}

void CopyBridgeSubmittedPauseOverlay(
    std::vector<BwDx7PauseSegment>& outSegments,
    std::vector<BwDx7PauseMarker>& outMarkers
) {
    std::lock_guard<std::mutex> lock(g_stage4DataMutex);
    outSegments = g_submittedPauseSegments;
    outMarkers = g_submittedPauseMarkers;
}

void SetBridgeBoundaryCallback(
    BridgeBoundaryCallback cb,
    void* userData,
    BridgeBoundaryRetainCallback retainCb,
    BridgeBoundaryReleaseCallback releaseCb
) noexcept {
    std::unique_lock<std::mutex> lock(g_boundaryCbMutex);
    if (cb != nullptr &&
        g_boundaryCb == cb &&
        g_boundaryCbUserData == userData &&
        g_boundaryCbRetain == retainCb &&
        g_boundaryCbRelease == releaseCb) {
        return;
    }
    const DWORD curTid = GetCurrentThreadId();
    const uint32_t selfDepth = t_boundaryCbDepth;
    while (true) {
        if (g_boundaryCb != nullptr) {
            // Unpublish the previous callback first so new callers cannot keep earlier-generation
            // callbacks alive while we drain.
            g_boundaryCb = nullptr;
            g_boundaryCbUserData = nullptr;
            g_boundaryCbRetain = nullptr;
            g_boundaryCbRelease = nullptr;
            ++g_boundaryCbGeneration;
        }
        const uint64_t drainMaxGen = g_boundaryCbGeneration;
        if (!HasNonCyclicOtherThreadBoundaryInFlightLocked(nullptr, drainMaxGen, curTid, selfDepth)) {
            break;
        }
        ScopedBoundaryDrainWait waitGuard(curTid, nullptr, drainMaxGen);
        const uint32_t selfOvWait = waitGuard.addedOverflowWaiters;
        g_boundaryCbCv.wait(lock, [curTid, selfDepth, drainMaxGen, selfOvWait]() {
            return !HasNonCyclicOtherThreadBoundaryInFlightLocked(
                nullptr, drainMaxGen, curTid, selfDepth, selfOvWait
            );
        });
    }
    ++g_boundaryCbGeneration;
    g_boundaryCb = cb;
    g_boundaryCbUserData = userData;
    g_boundaryCbRetain = retainCb;
    g_boundaryCbRelease = releaseCb;
}

void ClearBridgeBoundaryCallback(void* expectedUserData) noexcept {
    std::unique_lock<std::mutex> lock(g_boundaryCbMutex);
    if ((expectedUserData == nullptr || g_boundaryCbUserData == expectedUserData) &&
        g_boundaryCb != nullptr) {
        g_boundaryCb = nullptr;
        g_boundaryCbUserData = nullptr;
        g_boundaryCbRetain = nullptr;
        g_boundaryCbRelease = nullptr;
        ++g_boundaryCbGeneration;
    }
    const uint64_t drainMaxGen = g_boundaryCbGeneration;
    const DWORD curTid = GetCurrentThreadId();
    const uint32_t selfDepth = t_boundaryCbDepth;
    if (HasNonCyclicOtherThreadBoundaryInFlightLocked(expectedUserData, drainMaxGen, curTid, selfDepth)) {
        ScopedBoundaryDrainWait waitGuard(curTid, expectedUserData, drainMaxGen);
        const uint32_t selfOvWait = waitGuard.addedOverflowWaiters;
        g_boundaryCbCv.wait(lock, [expectedUserData, drainMaxGen, curTid, selfDepth, selfOvWait]() {
            return !HasNonCyclicOtherThreadBoundaryInFlightLocked(
                expectedUserData, drainMaxGen, curTid, selfDepth, selfOvWait
            );
        });
    }
}

void ResetBridgeState() noexcept {
    g_sceneMode.store(static_cast<uint32_t>(dx7_bridge::SceneMode::Unknown), std::memory_order_release);
    g_lastNonUnknownSceneMode.store(static_cast<uint32_t>(dx7_bridge::SceneMode::Unknown), std::memory_order_release);
    g_pendingAssetCacheClear.store(false, std::memory_order_release);
    g_passTag.store(static_cast<uint32_t>(dx7_bridge::PassTag::Default), std::memory_order_release);
    g_csmReady.store(false, std::memory_order_release);
    g_worldGeometryEndMarked.store(false, std::memory_order_release);
    g_worldEndMarked.store(false, std::memory_order_release);
    g_worldGeometryEndCount.store(0u, std::memory_order_release);
    g_worldEndCount.store(0u, std::memory_order_release);
    g_pauseBannerActive.store(0u, std::memory_order_release);
    g_pauseBannerLanguage.store(dx7_bridge::kPauseBannerLangEn, std::memory_order_release);
    g_simTimeSec.store(0.0f, std::memory_order_release);
    g_modelTagHash.store(0u, std::memory_order_release);
    g_charVanillaTag.store(false, std::memory_order_release);
    g_dualPassRecording.store(false, std::memory_order_release);
    g_vfxVanillaTag.store(false, std::memory_order_release);
    g_vfxReady.store(false, std::memory_order_release);
    {
        std::lock_guard<std::mutex> lock(g_stage4DataMutex);
        g_submittedLights.clear();
        g_submittedLootMarkers.clear();
        g_submittedPauseSegments.clear();
        g_submittedPauseMarkers.clear();
        g_submittedGrassBenders.clear();
        g_submittedVfxEvents.clear();
        g_submittedVfxEmitters.clear();
        g_hasSubmittedWeather = false;
        g_submittedWeather = BwDx7WeatherState{};
    }
    {
        std::lock_guard<std::mutex> lock(g_blastDataMutex);
        g_pendingBlastClear = false;
        g_pendingBlastBoundsValid = false;
        g_pendingBlastWorldWidth = 0.0f;
        g_pendingBlastWorldHeight = 0.0f;
        g_pendingBlastStamps.clear();
    }
    {
        std::lock_guard<std::mutex> lock(g_achToastMutex);
        g_achToastQueue.clear();
    }
    ClearBridgeShadowConfigOverrideForTest();
    ClearBridgeVfxConfigOverrideForTest();
    ClearBridgeVfxWeatherConfigOverrideForTest();
}

void SetBridgeShadowConfigOverrideForTest(bool shadowsEnabled, bool skipStockShadowRtt) noexcept {
    g_shadowOverrideEnabled.store(shadowsEnabled, std::memory_order_release);
    g_shadowOverrideSkipStockShadowRtt.store(skipStockShadowRtt, std::memory_order_release);
    g_shadowConfigOverrideActive.store(true, std::memory_order_release);
}

void ClearBridgeShadowConfigOverrideForTest() noexcept {
    g_shadowConfigOverrideActive.store(false, std::memory_order_release);
    g_shadowOverrideEnabled.store(false, std::memory_order_release);
    g_shadowOverrideSkipStockShadowRtt.store(false, std::memory_order_release);
}

void SetBridgeVfxConfigOverrideForTest(bool vfxActive) noexcept {
    g_vfxOverrideEnabled.store(vfxActive, std::memory_order_release);
    g_vfxConfigOverrideActive.store(true, std::memory_order_release);
}

void ClearBridgeVfxConfigOverrideForTest() noexcept {
    g_vfxConfigOverrideActive.store(false, std::memory_order_release);
    g_vfxOverrideEnabled.store(false, std::memory_order_release);
}

void SetBridgeVfxWeatherConfigOverrideForTest(bool weatherEnabled) noexcept {
    g_vfxWeatherOverrideEnabled.store(weatherEnabled, std::memory_order_release);
    g_vfxWeatherConfigOverrideActive.store(true, std::memory_order_release);
}

void ClearBridgeVfxWeatherConfigOverrideForTest() noexcept {
    g_vfxWeatherConfigOverrideActive.store(false, std::memory_order_release);
    g_vfxWeatherOverrideEnabled.store(false, std::memory_order_release);
}

bool PushBridgeAchievementToast(const BwDx7AchievementToast* toast) noexcept {
    if (!toast || toast->structSize != sizeof(BwDx7AchievementToast)) {
        return false;
    }
    BwDx7AchievementToast copy = *toast;
    copy.titleUtf8[sizeof(copy.titleUtf8) - 1u] = '\0';
    if (copy.titleUtf8[0] == '\0') {
        return false;
    }
    std::lock_guard<std::mutex> lock(g_achToastMutex);
    if (g_achToastQueue.size() >= kMaxQueuedAchievementToasts) {
        g_achToastQueue.pop_front();
    }
    g_achToastQueue.push_back(copy);
    return true;
}

bool PopBridgeAchievementToast(BwDx7AchievementToast& outToast) noexcept {
    std::lock_guard<std::mutex> lock(g_achToastMutex);
    if (g_achToastQueue.empty()) {
        return false;
    }
    outToast = g_achToastQueue.front();
    g_achToastQueue.pop_front();
    return true;
}

size_t GetQueuedAchievementToastCount() noexcept {
    std::lock_guard<std::mutex> lock(g_achToastMutex);
    return g_achToastQueue.size();
}

} // namespace bw::dx7
