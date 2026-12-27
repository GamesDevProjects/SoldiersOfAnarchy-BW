#pragma once

#include "common/bw_config.h"

#include <cstddef>
#include <cstdint>
#include <mutex>
#include <unordered_map>

namespace bw {

// Vehicle cooperative deadlock-breaking & anti-oscillation constants.
inline constexpr int32_t kVehicleWaitTimeoutMinMs = 500;
inline constexpr int32_t kVehicleWaitTimeoutMaxMs = 8000;
inline constexpr int32_t kVehicleWaitTimeoutDefaultMs = 2000;

inline constexpr int32_t kVehicleLowPriorityPollMs = 250;
inline constexpr int32_t kVehicleHighPriorityPollMs = 500;
inline constexpr int32_t kVehicleUniformPollMs = 350;

inline constexpr float kVehicleCorridorRadius = 10.0f;
inline constexpr uint64_t kVehiclePeerRecentMs = 2000u;
inline constexpr uint64_t kVehicleStaleEntryMs = 15000u;
inline constexpr uint64_t kVehicleEvictionSweepIntervalMs = 500u;

inline constexpr float kVehicleProgressThreshold = 0.5f;
inline constexpr float kVehicleBackoffResetDistance = 1.0f;
inline constexpr float kVehicleSustainedProgressThreshold = 1.5f;
inline constexpr int32_t kVehicleStuckWindowMs = 3000;
inline constexpr int32_t kVehicleGearFlipThreshold = 3;

inline constexpr int32_t kVehicleBackoffTier1Ms = 3000;
inline constexpr int32_t kVehicleBackoffTier2Ms = 5000;
inline constexpr int32_t kVehicleBackoffTier3Ms = 8000;

// Infantry transient-ally yield constants.
inline constexpr int32_t kInfantryShortYieldDelayMs = 150;
inline constexpr int32_t kInfantryMaxYieldRetriesMin = 0;
inline constexpr int32_t kInfantryMaxYieldRetriesMax = 8;
inline constexpr uint64_t kInfantryStaleEntryMs = 15000u;
inline constexpr uint64_t kInfantryEvictionSweepIntervalMs = 500u;

struct VehicleCoopPolicy {
    int32_t vehicleWaitTimeoutMs = kVehicleWaitTimeoutDefaultMs; // clamped [500..8000]
    bool deadlockStagger = true;
    bool antiOscillation = true;

    static VehicleCoopPolicy FromConfig(const PathfindingConfig& cfg) noexcept;
};

enum class WaitStepAction {
    TriggerTimeout,
    ProbeNow,
    SkipProbe,
};

struct WaitStepDecision {
    WaitStepAction action = WaitStepAction::SkipProbe;
    int32_t newWaitTimerMs = 0;
    int32_t effectiveTimeoutMs = kVehicleWaitTimeoutDefaultMs;
    int32_t pollIntervalMs = kVehicleUniformPollMs;
};

// External DLL-owned tracker for vehicle cooperative deadlock breaking and anti-oscillation.
// Stores all state in hash maps keyed by MoveScript address (zero retail struct mutations).
class VehicleCoopTracker final {
public:
    VehicleCoopTracker() = default;
    explicit VehicleCoopTracker(const PathfindingConfig& cfg);
    explicit VehicleCoopTracker(const VehicleCoopPolicy& policy);
    ~VehicleCoopTracker() = default;

    VehicleCoopTracker(const VehicleCoopTracker&) = delete;
    VehicleCoopTracker& operator=(const VehicleCoopTracker&) = delete;

    void Configure(const PathfindingConfig& cfg);
    void Configure(const VehicleCoopPolicy& policy);
    VehicleCoopPolicy Policy() const;

    // Updates tracked vehicle kinematics, advances monotonic virtual clock, evicts stale entries,
    // and runs rolling net-progress + gear-flip anti-oscillation stuck detection.
    // Returns true when recovery re-routing should be triggered.
    // When canTriggerRecovery is false (e.g., sub-20ms dtAccum frame or moving refcount inactive),
    // stuck state is preserved without arming cooldown/backoff until recovery can actually run.
    bool OnTick(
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
        bool canTriggerRecovery = true
    );

    // Records segment gear transitions observed inside H5 (Advance) / H7 (InitSeg) without
    // double-counting against the subsequent OnTick call.
    void OnSegmentTransition(
        uintptr_t scriptKey,
        uint32_t unitId,
        bool prevBackward,
        bool newBackward,
        uintptr_t segmentPtr
    );

    // Evaluates one obstacle-wait step (H6) with deterministic asymmetric priority tie-breaking
    // and staggered polling intervals.
    WaitStepDecision EvaluateWaitStep(
        uintptr_t scriptKey,
        uint32_t unitId,
        int32_t currentWaitTimerMs,
        int32_t dtAccumMs,
        int32_t baseTimeoutMs,
        bool deadlockStagger,
        uint32_t optionalBlockerUnitId = 0
    );

    // Convenience overload using the tracker's configured policy values.
    WaitStepDecision EvaluateWaitStep(
        uintptr_t scriptKey,
        uint32_t unitId,
        int32_t currentWaitTimerMs,
        int32_t dtAccumMs,
        uint32_t optionalBlockerUnitId = 0
    );

    // Clears all tracked vehicle state and resets internal virtual clock (mission teardown).
    void Clear();

    size_t TrackedCount() const;
    uint64_t VirtualClockMs() const;

private:
    struct VehicleState {
        uintptr_t scriptKey = 0;
        uint32_t unitId = 0;
        float posX = 0.0f;
        float posY = 0.0f;
        bool hasPosition = false;
        bool backward = false;
        bool isWaiting = false;

        uint64_t scriptClockMs = 0;
        uint64_t lastSeenMs = 0;

        bool anchorValid = false;
        float anchorX = 0.0f;
        float anchorY = 0.0f;
        float backoffAnchorX = 0.0f;
        float backoffAnchorY = 0.0f;
        int32_t windowElapsedMs = 0;
        int32_t recentGearFlips = 0;
        int32_t backoffMs = kVehicleBackoffTier1Ms;
        int32_t cooldownRemainingMs = 0;

        bool waitEpisodeActive = false;
        int32_t lastWaitTimerMs = 0;
        int32_t nextProbeAtMs = 0;

        uintptr_t lastSegmentPtr = 0;
    };

    static int32_t ClampTimeoutMs(int32_t timeoutMs) noexcept;
    static int32_t EscalateBackoffMs(int32_t currentBackoffMs) noexcept;
    static int32_t SaturatingAddMs(int32_t baseMs, int32_t deltaMs) noexcept;
    static void ResetProgressWindow(VehicleState& state, float posX, float posY) noexcept;
    static void ResetWaitEpisode(VehicleState& state) noexcept;

    uint32_t FindCompetingPeerLocked(
        uintptr_t scriptKey,
        uint32_t unitId,
        const VehicleState* selfState,
        uint32_t optionalBlockerUnitId
    ) const noexcept;
    void EvictStaleEntriesLocked();

    mutable std::mutex mutex_;
    VehicleCoopPolicy policy_{};
    uint64_t clockMs_ = 0;
    uint64_t lastEvictionClockMs_ = 0;
    std::unordered_map<uintptr_t, VehicleState> vehicles_;
};

enum class InfantryYieldAction {
    ShortYield150ms,
    VanillaReroute,
    VanillaPassThrough,
};

struct InfantryYieldDecision {
    InfantryYieldAction action = InfantryYieldAction::VanillaPassThrough;
    int32_t yieldDelayMs = 0;
};

// External DLL-owned tracker for infantry transient-blocker short-yield smoothing.
// Semantics of yieldCount for a given (unitId, pathPtr, segPtr):
// - yieldCount records how many 150ms short yields have been granted for this segment.
// - With maxYieldRetries = 2:
//   * Initial H2 block (!isRetryExpiryProbe): yieldCount 0 -> 1, returns ShortYield150ms (150ms).
//   * H1 retry-expiry probe #1 (isRetryExpiryProbe): yieldCount 1 -> 2, returns ShortYield150ms (150ms).
//   * H1 retry-expiry probe #2 (isRetryExpiryProbe): yieldCount == 2 (exhausted), resets state and
//     returns VanillaReroute (0ms).
class InfantryYieldTracker final {
public:
    InfantryYieldTracker() = default;
    ~InfantryYieldTracker() = default;

    InfantryYieldTracker(const InfantryYieldTracker&) = delete;
    InfantryYieldTracker& operator=(const InfantryYieldTracker&) = delete;

    // Resets/erases tracked yield state when the infantry script successfully advances a segment.
    void OnSegmentSuccess(uintptr_t scriptKey);

    // Advances internal monotonic clock using per-script deduplication (preventing N-script
    // drift) and refreshes lastSeenMs for actively ticking blocked scripts.
    void OnTick(uintptr_t scriptKey, int32_t dtMs);

    // Advances internal monotonic clock directly and periodically evicts stale entries (> 15000ms).
    void AdvanceClock(int32_t dtMs);

    // Returns true when scriptKey currently has an active short-yield entry that still has
    // remaining short-yield retries (0 < yieldCount < clampedMaxRetries). When false on expiry
    // (including the final allowed probe where yieldCount == clampedMaxRetries), H1 falls through
    // directly to retail's single TryNextSeg probe so exhausted retries reroute without double probing.
    bool CanAttemptShortYield(uintptr_t scriptKey, int32_t maxYieldRetries) const;

    // Evaluates a blocked infantry segment transition (H2 initial collision or H1 expiry probe).
    InfantryYieldDecision EvaluateBlockedSegment(
        uintptr_t scriptKey,
        uint32_t unitId,
        uintptr_t pathPtr,
        uintptr_t segPtr,
        bool isTransientMovingBlocker,
        int32_t maxYieldRetries,
        bool isRetryExpiryProbe
    );

    // Clears all tracked infantry yield state and resets internal virtual clock (mission teardown).
    void Clear();

    size_t TrackedCount() const;
    uint64_t VirtualClockMs() const;

private:
    struct InfantryState {
        uint32_t unitId = 0;
        uintptr_t pathPtr = 0;
        uintptr_t segPtr = 0;
        int32_t yieldCount = 0;
        uint64_t lastSeenMs = 0;
    };

    void EvictStaleEntriesLocked();

    mutable std::mutex mutex_;
    uint64_t clockMs_ = 0;
    uint64_t lastEvictionClockMs_ = 0;
    std::unordered_map<uintptr_t, InfantryState> infantry_;
    std::unordered_map<uintptr_t, uint64_t> scriptClocks_;
};

} // namespace bw
