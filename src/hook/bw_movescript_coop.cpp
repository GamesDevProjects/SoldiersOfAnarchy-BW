#include "hook/bw_movescript_coop.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace bw {

VehicleCoopPolicy VehicleCoopPolicy::FromConfig(const PathfindingConfig& cfg) noexcept {
    VehicleCoopPolicy policy{};
    policy.vehicleWaitTimeoutMs = std::clamp(
        cfg.vehicleWaitTimeoutMs,
        kVehicleWaitTimeoutMinMs,
        kVehicleWaitTimeoutMaxMs
    );
    policy.deadlockStagger = cfg.deadlockStagger;
    policy.antiOscillation = cfg.antiOscillation;
    return policy;
}

VehicleCoopTracker::VehicleCoopTracker(const PathfindingConfig& cfg)
    : policy_(VehicleCoopPolicy::FromConfig(cfg)) {}

VehicleCoopTracker::VehicleCoopTracker(const VehicleCoopPolicy& policy) {
    Configure(policy);
}

void VehicleCoopTracker::Configure(const PathfindingConfig& cfg) {
    Configure(VehicleCoopPolicy::FromConfig(cfg));
}

void VehicleCoopTracker::Configure(const VehicleCoopPolicy& policy) {
    std::lock_guard<std::mutex> lock(mutex_);
    policy_.vehicleWaitTimeoutMs = ClampTimeoutMs(policy.vehicleWaitTimeoutMs);
    policy_.deadlockStagger = policy.deadlockStagger;
    policy_.antiOscillation = policy.antiOscillation;
}

VehicleCoopPolicy VehicleCoopTracker::Policy() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return policy_;
}

int32_t VehicleCoopTracker::ClampTimeoutMs(int32_t timeoutMs) noexcept {
    return std::clamp(timeoutMs, kVehicleWaitTimeoutMinMs, kVehicleWaitTimeoutMaxMs);
}

int32_t VehicleCoopTracker::EscalateBackoffMs(int32_t currentBackoffMs) noexcept {
    if (currentBackoffMs < kVehicleBackoffTier2Ms) {
        return kVehicleBackoffTier2Ms;
    }
    return kVehicleBackoffTier3Ms;
}

int32_t VehicleCoopTracker::SaturatingAddMs(int32_t baseMs, int32_t deltaMs) noexcept {
    const int64_t safeBase = std::max<int64_t>(0, baseMs);
    const int64_t safeDelta = std::max<int64_t>(0, deltaMs);
    const int64_t sum = safeBase + safeDelta;
    constexpr int64_t kMaxI32 = static_cast<int64_t>(std::numeric_limits<int32_t>::max());
    return static_cast<int32_t>(std::min<int64_t>(sum, kMaxI32));
}

void VehicleCoopTracker::ResetProgressWindow(VehicleState& state, float posX, float posY) noexcept {
    state.anchorValid = false;
    state.anchorX = posX;
    state.anchorY = posY;
    state.windowElapsedMs = 0;
    state.recentGearFlips = 0;
}

void VehicleCoopTracker::ResetWaitEpisode(VehicleState& state) noexcept {
    state.waitEpisodeActive = false;
    state.lastWaitTimerMs = 0;
    state.nextProbeAtMs = 0;
}

bool VehicleCoopTracker::OnTick(
    uintptr_t scriptKey,
    uint32_t unitId,
    float posX,
    float posY,
    bool backward,
    int32_t dtMs,
    bool isActivelyMoving,
    bool isWaiting,
    bool isPendingPath,
    bool isFinished,
    bool canTriggerRecovery
) {
    if (scriptKey == 0 || !std::isfinite(posX) || !std::isfinite(posY)) {
        return false;
    }

    std::lock_guard<std::mutex> lock(mutex_);

    const uint32_t safeDt = dtMs > 0 ? static_cast<uint32_t>(dtMs) : 0u;
    const bool inActiveWindow = isActivelyMoving && !isWaiting && !isPendingPath && !isFinished;
    const bool mustResetWindow = isPendingPath || isFinished || !isActivelyMoving;

    auto it = vehicles_.find(scriptKey);
    if (it == vehicles_.end() || it->second.unitId != unitId) {
        // Fresh script or recycled heap address with a new unitId: initialize clean state.
        VehicleState fresh{};
        fresh.scriptKey = scriptKey;
        fresh.unitId = unitId;
        fresh.posX = posX;
        fresh.posY = posY;
        fresh.hasPosition = true;
        fresh.backward = backward;
        fresh.isWaiting = isWaiting;
        fresh.scriptClockMs = clockMs_;
        fresh.lastSeenMs = clockMs_;
        fresh.anchorValid = inActiveWindow;
        fresh.anchorX = posX;
        fresh.anchorY = posY;
        fresh.backoffAnchorX = posX;
        fresh.backoffAnchorY = posY;
        fresh.backoffMs = kVehicleBackoffTier1Ms;

        vehicles_[scriptKey] = fresh;
        EvictStaleEntriesLocked();
        return false;
    }

    VehicleState& state = it->second;

    // Advance per-script virtual clock and global monotonic clock without N-vehicle drift.
    const uint64_t nextTime = std::max(state.scriptClockMs + static_cast<uint64_t>(safeDt), clockMs_);
    state.scriptClockMs = nextTime;
    state.lastSeenMs = nextTime;
    if (nextTime > clockMs_) {
        clockMs_ = nextTime;
    }

    const bool hadPosition = state.hasPosition;
    state.posX = posX;
    state.posY = posY;
    state.hasPosition = true;
    state.isWaiting = isWaiting;

    if (!hadPosition) {
        state.anchorX = posX;
        state.anchorY = posY;
        state.backoffAnchorX = posX;
        state.backoffAnchorY = posY;
    }

    // Tick down recovery cooldown monotonically.
    if (state.cooldownRemainingMs > 0 && safeDt > 0u) {
        if (static_cast<uint64_t>(safeDt) >= static_cast<uint64_t>(state.cooldownRemainingMs)) {
            state.cooldownRemainingMs = 0;
        } else {
            state.cooldownRemainingMs -= static_cast<int32_t>(safeDt);
        }
    }

    bool shouldTriggerRecovery = false;

    if (!policy_.antiOscillation) {
        state.backward = backward;
        ResetProgressWindow(state, posX, posY);
    } else if (mustResetWindow) {
        state.backward = backward;
        ResetProgressWindow(state, posX, posY);
        if (isFinished) {
            state.backoffAnchorX = posX;
            state.backoffAnchorY = posY;
        }
    } else if (isWaiting) {
        // Obstacle waiting pauses the stuck window without wiping accumulated progress state.
        state.backward = backward;
    } else {
        // Actively moving (!isWaiting && !isPendingPath && !isFinished).
        if (!state.anchorValid) {
            state.anchorValid = true;
            state.anchorX = posX;
            state.anchorY = posY;
            state.windowElapsedMs = 0;
            state.recentGearFlips = 0;
            state.backward = backward;
        } else {
            state.windowElapsedMs = SaturatingAddMs(state.windowElapsedMs, dtMs);
            if (state.backward != backward) {
                if (state.recentGearFlips < std::numeric_limits<int32_t>::max()) {
                    ++state.recentGearFlips;
                }
                state.backward = backward;
            }

            const float dx = posX - state.anchorX;
            const float dy = posY - state.anchorY;
            const float distSq = dx * dx + dy * dy;

            const float bdx = posX - state.backoffAnchorX;
            const float bdy = posY - state.backoffAnchorY;
            const float backoffDistSq = bdx * bdx + bdy * bdy;

            constexpr float kProgressThresholdSq =
                kVehicleProgressThreshold * kVehicleProgressThreshold;
            constexpr float kBackoffResetDistSq =
                kVehicleBackoffResetDistance * kVehicleBackoffResetDistance;
            constexpr float kSustainedProgressThresholdSq =
                kVehicleSustainedProgressThreshold * kVehicleSustainedProgressThreshold;

            // Only reset early mid-window on clear sustained progress (>= 1.5 units) so short
            // cyclic back-and-forth wobble (e.g. 0 -> 0.6 -> 0 -> 0.6 -> 0) cannot wipe the
            // observation window or gear-flip counter.
            if (distSq >= kSustainedProgressThresholdSq) {
                state.anchorX = posX;
                state.anchorY = posY;
                state.windowElapsedMs = 0;
                state.recentGearFlips = 0;
                state.backoffMs = kVehicleBackoffTier1Ms;
                state.cooldownRemainingMs = 0;
                state.backoffAnchorX = posX;
                state.backoffAnchorY = posY;
            } else if (state.windowElapsedMs >= kVehicleStuckWindowMs) {
                if (distSq >= kProgressThresholdSq) {
                    state.anchorX = posX;
                    state.anchorY = posY;
                    state.windowElapsedMs = 0;
                    state.recentGearFlips = 0;
                    if (distSq >= kBackoffResetDistSq || backoffDistSq >= kBackoffResetDistSq) {
                        state.backoffMs = kVehicleBackoffTier1Ms;
                        state.cooldownRemainingMs = 0;
                        state.backoffAnchorX = posX;
                        state.backoffAnchorY = posY;
                    }
                } else if (state.cooldownRemainingMs == 0 && canTriggerRecovery) {
                    state.cooldownRemainingMs = state.backoffMs;
                    state.backoffMs = EscalateBackoffMs(state.backoffMs);
                    state.windowElapsedMs = 0;
                    state.recentGearFlips = 0;
                    state.anchorX = posX;
                    state.anchorY = posY;
                    state.backoffAnchorX = posX;
                    state.backoffAnchorY = posY;
                    shouldTriggerRecovery = true;
                }
            } else if (distSq < kProgressThresholdSq &&
                       state.recentGearFlips >= kVehicleGearFlipThreshold &&
                       state.cooldownRemainingMs == 0 &&
                       canTriggerRecovery) {
                state.cooldownRemainingMs = state.backoffMs;
                state.backoffMs = EscalateBackoffMs(state.backoffMs);
                state.windowElapsedMs = 0;
                state.recentGearFlips = 0;
                state.anchorX = posX;
                state.anchorY = posY;
                state.backoffAnchorX = posX;
                state.backoffAnchorY = posY;
                shouldTriggerRecovery = true;
            }
        }
    }

    EvictStaleEntriesLocked();
    return shouldTriggerRecovery;
}

void VehicleCoopTracker::OnSegmentTransition(
    uintptr_t scriptKey,
    uint32_t unitId,
    bool prevBackward,
    bool newBackward,
    uintptr_t segmentPtr
) {
    if (scriptKey == 0) {
        return;
    }

    std::lock_guard<std::mutex> lock(mutex_);
    auto it = vehicles_.find(scriptKey);
    if (it == vehicles_.end()) {
        return;
    }

    if (it->second.unitId != unitId) {
        // Recycled heap address observed before next OnTick: drop stale state cleanly.
        vehicles_.erase(it);
        return;
    }

    VehicleState& state = it->second;
    state.lastSegmentPtr = segmentPtr;
    // Retail H5/H7 can run in the same H3 tick right after 0x739900 clears stopState (while
    // state.isWaiting still reflects H3 entry), so count gear flips whenever anti-oscillation
    // tracking has a valid anchor on an active move.
    if (prevBackward != newBackward && state.anchorValid && policy_.antiOscillation) {
        if (state.recentGearFlips < std::numeric_limits<int32_t>::max()) {
            ++state.recentGearFlips;
        }
    }
    state.backward = newBackward;
}

uint32_t VehicleCoopTracker::FindCompetingPeerLocked(
    uintptr_t scriptKey,
    uint32_t unitId,
    const VehicleState* selfState,
    uint32_t optionalBlockerUnitId
) const noexcept {
    if (optionalBlockerUnitId != 0 && optionalBlockerUnitId != unitId) {
        return optionalBlockerUnitId;
    }

    if (selfState == nullptr || !selfState->hasPosition) {
        return 0;
    }

    constexpr float kMaxDistSq = kVehicleCorridorRadius * kVehicleCorridorRadius;
    uint32_t bestPeerId = 0;
    float bestDistSq = std::numeric_limits<float>::infinity();

    for (const auto& kv : vehicles_) {
        const VehicleState& other = kv.second;
        if (other.scriptKey == scriptKey || other.unitId == 0 || other.unitId == unitId) {
            continue;
        }
        if (!other.hasPosition) {
            continue;
        }
        if (clockMs_ < other.lastSeenMs || (clockMs_ - other.lastSeenMs) > kVehiclePeerRecentMs) {
            continue;
        }

        const float dx = other.posX - selfState->posX;
        const float dy = other.posY - selfState->posY;
        const float distSq = dx * dx + dy * dy;
        if (distSq > kMaxDistSq) {
            continue;
        }

        if (bestPeerId == 0 || distSq < bestDistSq ||
            (distSq == bestDistSq && other.unitId < bestPeerId)) {
            bestDistSq = distSq;
            bestPeerId = other.unitId;
        }
    }

    return bestPeerId;
}

WaitStepDecision VehicleCoopTracker::EvaluateWaitStep(
    uintptr_t scriptKey,
    uint32_t unitId,
    int32_t currentWaitTimerMs,
    int32_t dtAccumMs,
    int32_t baseTimeoutMs,
    bool deadlockStagger,
    uint32_t optionalBlockerUnitId
) {
    std::lock_guard<std::mutex> lock(mutex_);

    const int32_t clampedBase = ClampTimeoutMs(baseTimeoutMs);
    const int32_t newTimer = SaturatingAddMs(currentWaitTimerMs, dtAccumMs);

    VehicleState* statePtr = nullptr;
    if (scriptKey != 0) {
        auto it = vehicles_.find(scriptKey);
        if (it == vehicles_.end() || it->second.unitId != unitId) {
            VehicleState fresh{};
            fresh.scriptKey = scriptKey;
            fresh.unitId = unitId;
            fresh.hasPosition = false;
            fresh.isWaiting = true;
            fresh.scriptClockMs = clockMs_;
            fresh.lastSeenMs = clockMs_;
            fresh.backoffMs = kVehicleBackoffTier1Ms;
            auto inserted = vehicles_.insert_or_assign(scriptKey, fresh);
            statePtr = &inserted.first->second;
        } else {
            statePtr = &it->second;
            statePtr->lastSeenMs = clockMs_;
            statePtr->isWaiting = true;
        }
    }

    int32_t effectiveTimeoutMs = clampedBase;
    int32_t pollIntervalMs = kVehicleUniformPollMs;

    if (deadlockStagger && unitId != 0) {
        const uint32_t peerId =
            FindCompetingPeerLocked(scriptKey, unitId, statePtr, optionalBlockerUnitId);
        if (peerId != 0 && peerId != unitId) {
            if (unitId < peerId) {
                effectiveTimeoutMs = ClampTimeoutMs(static_cast<int32_t>(
                    (static_cast<int64_t>(clampedBase) * 7) / 10));
                pollIntervalMs = kVehicleLowPriorityPollMs;
            } else {
                effectiveTimeoutMs = ClampTimeoutMs(static_cast<int32_t>(
                    (static_cast<int64_t>(clampedBase) * 14) / 10));
                pollIntervalMs = kVehicleHighPriorityPollMs;
            }
        }
    }

    WaitStepDecision decision{};
    decision.newWaitTimerMs = newTimer;
    decision.effectiveTimeoutMs = effectiveTimeoutMs;
    decision.pollIntervalMs = pollIntervalMs;

    if (statePtr == nullptr) {
        if (newTimer > effectiveTimeoutMs) {
            decision.action = WaitStepAction::TriggerTimeout;
        } else if (newTimer >= pollIntervalMs) {
            decision.action = WaitStepAction::ProbeNow;
        } else {
            decision.action = WaitStepAction::SkipProbe;
        }
        return decision;
    }

    VehicleState& state = *statePtr;
    const bool isFreshEpisode =
        !state.waitEpisodeActive ||
        currentWaitTimerMs <= 1 ||
        currentWaitTimerMs < state.lastWaitTimerMs;

    if (isFreshEpisode) {
        state.waitEpisodeActive = true;
        state.nextProbeAtMs = pollIntervalMs;
    } else {
        // Adapt promptly if a competing peer arrives mid-wait and shortens pollIntervalMs.
        const int32_t maxNextProbe = SaturatingAddMs(newTimer, pollIntervalMs);
        if (state.nextProbeAtMs > maxNextProbe) {
            state.nextProbeAtMs = maxNextProbe;
        }
    }

    if (newTimer > effectiveTimeoutMs) {
        ResetWaitEpisode(state);
        state.isWaiting = false;
        decision.action = WaitStepAction::TriggerTimeout;
        return decision;
    }

    state.lastWaitTimerMs = newTimer;
    if (newTimer >= state.nextProbeAtMs) {
        state.nextProbeAtMs = SaturatingAddMs(newTimer, pollIntervalMs);
        decision.action = WaitStepAction::ProbeNow;
    } else {
        decision.action = WaitStepAction::SkipProbe;
    }
    return decision;
}

WaitStepDecision VehicleCoopTracker::EvaluateWaitStep(
    uintptr_t scriptKey,
    uint32_t unitId,
    int32_t currentWaitTimerMs,
    int32_t dtAccumMs,
    uint32_t optionalBlockerUnitId
) {
    int32_t baseTimeoutMs = kVehicleWaitTimeoutDefaultMs;
    bool deadlockStagger = true;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        baseTimeoutMs = policy_.vehicleWaitTimeoutMs;
        deadlockStagger = policy_.deadlockStagger;
    }
    return EvaluateWaitStep(
        scriptKey,
        unitId,
        currentWaitTimerMs,
        dtAccumMs,
        baseTimeoutMs,
        deadlockStagger,
        optionalBlockerUnitId
    );
}

void VehicleCoopTracker::EvictStaleEntriesLocked() {
    if (vehicles_.empty()) {
        return;
    }
    if (clockMs_ < lastEvictionClockMs_ + kVehicleEvictionSweepIntervalMs) {
        return;
    }
    lastEvictionClockMs_ = clockMs_;

    for (auto it = vehicles_.begin(); it != vehicles_.end();) {
        const uint64_t ageMs =
            clockMs_ >= it->second.lastSeenMs ? (clockMs_ - it->second.lastSeenMs) : 0u;
        if (ageMs > kVehicleStaleEntryMs) {
            it = vehicles_.erase(it);
        } else {
            ++it;
        }
    }
}

void VehicleCoopTracker::Clear() {
    std::lock_guard<std::mutex> lock(mutex_);
    vehicles_.clear();
    clockMs_ = 0;
    lastEvictionClockMs_ = 0;
}

size_t VehicleCoopTracker::TrackedCount() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return vehicles_.size();
}

uint64_t VehicleCoopTracker::VirtualClockMs() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return clockMs_;
}

// ---------------------------------------------------------------------------
// InfantryYieldTracker
// ---------------------------------------------------------------------------

void InfantryYieldTracker::OnSegmentSuccess(uintptr_t scriptKey) {
    if (scriptKey == 0) {
        return;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    infantry_.erase(scriptKey);
}

void InfantryYieldTracker::OnTick(uintptr_t scriptKey, int32_t dtMs) {
    if (scriptKey == 0) {
        return;
    }

    std::lock_guard<std::mutex> lock(mutex_);
    const uint32_t safeDt = dtMs > 0 ? static_cast<uint32_t>(dtMs) : 0u;

    auto clockIt = scriptClocks_.find(scriptKey);
    uint64_t nextTime = clockMs_;
    if (clockIt == scriptClocks_.end()) {
        // First tick observed for this script: anchor to current virtual clock without spiking it.
        scriptClocks_.emplace(scriptKey, clockMs_);
    } else {
        nextTime = std::max(clockIt->second + static_cast<uint64_t>(safeDt), clockMs_);
        clockIt->second = nextTime;
        if (nextTime > clockMs_) {
            clockMs_ = nextTime;
        }
    }

    // Keep actively ticking blocked scripts alive even under very small dtScale values.
    auto infIt = infantry_.find(scriptKey);
    if (infIt != infantry_.end()) {
        infIt->second.lastSeenMs = nextTime;
    }

    EvictStaleEntriesLocked();
}

void InfantryYieldTracker::AdvanceClock(int32_t dtMs) {
    if (dtMs <= 0) {
        return;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    clockMs_ += static_cast<uint64_t>(dtMs);
    EvictStaleEntriesLocked();
}

bool InfantryYieldTracker::CanAttemptShortYield(
    uintptr_t scriptKey,
    int32_t maxYieldRetries
) const {
    if (scriptKey == 0) {
        return false;
    }
    const int32_t clampedMaxRetries =
        std::clamp(maxYieldRetries, kInfantryMaxYieldRetriesMin, kInfantryMaxYieldRetriesMax);
    if (clampedMaxRetries <= 0) {
        return false;
    }

    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = infantry_.find(scriptKey);
    if (it == infantry_.end()) {
        return false;
    }
    return it->second.yieldCount > 0 && it->second.yieldCount < clampedMaxRetries;
}

InfantryYieldDecision InfantryYieldTracker::EvaluateBlockedSegment(
    uintptr_t scriptKey,
    uint32_t unitId,
    uintptr_t pathPtr,
    uintptr_t segPtr,
    bool isTransientMovingBlocker,
    int32_t maxYieldRetries,
    bool isRetryExpiryProbe
) {
    const int32_t clampedMaxRetries =
        std::clamp(maxYieldRetries, kInfantryMaxYieldRetriesMin, kInfantryMaxYieldRetriesMax);
    const InfantryYieldAction fallbackAction =
        isRetryExpiryProbe ? InfantryYieldAction::VanillaReroute
                           : InfantryYieldAction::VanillaPassThrough;

    if (scriptKey == 0) {
        return {fallbackAction, 0};
    }

    std::lock_guard<std::mutex> lock(mutex_);

    if (clampedMaxRetries <= 0 || !isTransientMovingBlocker) {
        infantry_.erase(scriptKey);
        return {fallbackAction, 0};
    }

    InfantryState& state = infantry_[scriptKey];
    if (state.unitId != unitId || state.pathPtr != pathPtr || state.segPtr != segPtr) {
        state.unitId = unitId;
        state.pathPtr = pathPtr;
        state.segPtr = segPtr;
        state.yieldCount = 0;
    }
    state.lastSeenMs = clockMs_;
    if (scriptClocks_.find(scriptKey) == scriptClocks_.end()) {
        scriptClocks_.emplace(scriptKey, clockMs_);
    }

    if (!isRetryExpiryProbe) {
        if (state.yieldCount == 0 && clampedMaxRetries >= 1) {
            state.yieldCount = 1;
            return {InfantryYieldAction::ShortYield150ms, kInfantryShortYieldDelayMs};
        }
        if (state.yieldCount < clampedMaxRetries) {
            ++state.yieldCount;
            return {InfantryYieldAction::ShortYield150ms, kInfantryShortYieldDelayMs};
        }
        infantry_.erase(scriptKey);
        return {InfantryYieldAction::VanillaPassThrough, 0};
    }

    if (state.yieldCount < clampedMaxRetries) {
        ++state.yieldCount;
        return {InfantryYieldAction::ShortYield150ms, kInfantryShortYieldDelayMs};
    }

    infantry_.erase(scriptKey);
    return {InfantryYieldAction::VanillaReroute, 0};
}

void InfantryYieldTracker::EvictStaleEntriesLocked() {
    if (infantry_.empty() && scriptClocks_.empty()) {
        return;
    }
    if (clockMs_ < lastEvictionClockMs_ + kInfantryEvictionSweepIntervalMs) {
        return;
    }
    lastEvictionClockMs_ = clockMs_;

    for (auto it = infantry_.begin(); it != infantry_.end();) {
        const uint64_t ageMs =
            clockMs_ >= it->second.lastSeenMs ? (clockMs_ - it->second.lastSeenMs) : 0u;
        if (ageMs > kInfantryStaleEntryMs) {
            it = infantry_.erase(it);
        } else {
            ++it;
        }
    }

    for (auto it = scriptClocks_.begin(); it != scriptClocks_.end();) {
        const uint64_t ageMs =
            clockMs_ >= it->second ? (clockMs_ - it->second) : 0u;
        if (ageMs > kInfantryStaleEntryMs) {
            it = scriptClocks_.erase(it);
        } else {
            ++it;
        }
    }
}

void InfantryYieldTracker::Clear() {
    std::lock_guard<std::mutex> lock(mutex_);
    infantry_.clear();
    scriptClocks_.clear();
    clockMs_ = 0;
    lastEvictionClockMs_ = 0;
}

size_t InfantryYieldTracker::TrackedCount() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return infantry_.size();
}

uint64_t InfantryYieldTracker::VirtualClockMs() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return clockMs_;
}

} // namespace bw
