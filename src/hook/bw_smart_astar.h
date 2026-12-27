#pragma once

#include <cstddef>
#include <cstdint>
#include <queue>
#include <unordered_map>
#include <vector>

namespace bw {

// Exact retail 8-direction geometry (clockwise/counter-clockwise index order matching CRouter):
// 0:(0,-1), 1:(-1,-1), 2:(-1,0), 3:(-1,+1), 4:(0,+1), 5:(+1,+1), 6:(+1,0), 7:(+1,-1).
// For reverse moves, movement delta is (facingDir + 4) & 7.
struct SmartAStarDirDelta {
    int32_t dx;
    int32_t dy;
};

inline constexpr int32_t kSmartAStarDirCount = 8;
inline constexpr int32_t kSmartAStarMaxGridCoord = 16384; // 14-bit unsigned X/Y range in RetailNode32::key

inline constexpr float kSmartAStarMinTurnPenalty = 1.05f;
inline constexpr float kSmartAStarMinBackwardPenalty = 1.35f;
inline constexpr float kSmartAStarMinBackwardChangePenalty = 1.5f;

inline constexpr SmartAStarDirDelta kSmartAStarDirDelta[kSmartAStarDirCount] = {
    { 0, -1}, // 0
    {-1, -1}, // 1
    {-1,  0}, // 2
    {-1, +1}, // 3
    { 0, +1}, // 4
    {+1, +1}, // 5
    {+1,  0}, // 6
    {+1, -1}, // 7
};

// Shortest angular distance in 45-degree steps between two 8-way directions (result in 0..4).
inline constexpr int32_t SmartAStarDirStepDiff(int32_t d1, int32_t d2) noexcept {
    const uint32_t diff = static_cast<uint32_t>(d2 - d1) & 7u;
    return diff <= 4u ? static_cast<int32_t>(diff) : static_cast<int32_t>(8u - diff);
}

// Packs (x:14b, y:14b, dir:3b) into retail Node::key (+0x30).
inline constexpr uint32_t PackRetailNodeKey(int32_t x, int32_t y, int32_t dir) noexcept {
    return (static_cast<uint32_t>(x) & 0x3FFFu) |
           ((static_cast<uint32_t>(y) & 0x3FFFu) << 14u) |
           ((static_cast<uint32_t>(dir) & 7u) << 28u);
}

inline constexpr int32_t UnpackRetailNodeX(uint32_t key) noexcept {
    return static_cast<int32_t>(key & 0x3FFFu);
}

inline constexpr int32_t UnpackRetailNodeY(uint32_t key) noexcept {
    return static_cast<int32_t>((key >> 14u) & 0x3FFFu);
}

inline constexpr int32_t UnpackRetailNodeDir(uint32_t key) noexcept {
    return static_cast<int32_t>((key >> 28u) & 7u);
}

// Full-state A* key: (x:14b, y:14b, dir:3b, backward:1b, straightStepsCapped:uint8).
// Eliminates retail CLOSED collisions between forward/reverse arrivals and differing turn-readiness states.
inline constexpr uint64_t PackSmartStateKey(
    int32_t x,
    int32_t y,
    int32_t dir,
    bool backward,
    uint8_t straightStepsCapped
) noexcept {
    const uint64_t low =
        static_cast<uint64_t>(static_cast<uint32_t>(x) & 0x3FFFu) |
        (static_cast<uint64_t>(static_cast<uint32_t>(y) & 0x3FFFu) << 14u) |
        (static_cast<uint64_t>(static_cast<uint32_t>(dir) & 7u) << 28u) |
        (static_cast<uint64_t>(backward ? 1u : 0u) << 31u);
    return low | (static_cast<uint64_t>(straightStepsCapped) << 32u);
}

// Verified 0x38-byte retail CRouter node layout compatible with CRouter::BuildWaypoints (0x67CC80).
// Owned inside DLL-managed contiguous storage so zero cross-CRT heap allocations occur.
struct RetailNode32 {
    RetailNode32* parent = nullptr; // +0x00
    RetailNode32* children[8]{};    // +0x04..+0x20 (always zeroed)
    float h = 0.0f;                 // +0x24
    float g = 0.0f;                 // +0x28
    float edgeCost = 0.0f;          // +0x2C
    uint32_t key = 0;               // +0x30
    uint8_t backward = 0;           // +0x34
    uint8_t pad[3]{};               // +0x35..+0x37
};

static_assert(sizeof(RetailNode32) == 0x38, "RetailNode32 must be exactly 0x38 bytes");
static_assert(offsetof(RetailNode32, parent) == 0x00, "RetailNode32::parent offset mismatch");
static_assert(offsetof(RetailNode32, children) == 0x04, "RetailNode32::children offset mismatch");
static_assert(offsetof(RetailNode32, h) == 0x24, "RetailNode32::h offset mismatch");
static_assert(offsetof(RetailNode32, g) == 0x28, "RetailNode32::g offset mismatch");
static_assert(offsetof(RetailNode32, edgeCost) == 0x2C, "RetailNode32::edgeCost offset mismatch");
static_assert(offsetof(RetailNode32, key) == 0x30, "RetailNode32::key offset mismatch");
static_assert(offsetof(RetailNode32, backward) == 0x34, "RetailNode32::backward offset mismatch");

// Callback signatures decoupling the solver completely from retail memory.
// Return positive finite float for passable step/footprint; <= 0.0f or non-finite for blocked.
using SmartMoveCostFn = float(*)(
    void* userData,
    int32_t fromX,
    int32_t fromY,
    int32_t toX,
    int32_t toY,
    int32_t facingDir
);

using SmartFootprintCostFn = float(*)(
    void* userData,
    int32_t x,
    int32_t y,
    int32_t dir
);

struct SmartAStarCallbacks {
    SmartMoveCostFn moveCost = nullptr;
    SmartFootprintCostFn footprintCost = nullptr; // optional: validates start/goal when non-null
    void* userData = nullptr;
};

struct SmartAStarParams {
    int32_t startX = 0;
    int32_t startY = 0;
    int32_t startDir = 0;                     // 0..7, or -1 (allStartDirections)
    int32_t goalX = 0;
    int32_t goalY = 0;
    int32_t goalDir = -1;                     // 0..7, or -1 (any goal direction)
    int32_t turnAfterSteps = 0;               // Job+0xA4
    int32_t maxTurns = 4;                     // Job+0xA8
    float turnPenalty = 1.0f;                 // Job+0xAC
    bool backwardAllowed = false;             // Job+0xB0
    float backwardPenalty = 1.0f;             // Job+0xB4
    float backwardChangePenalty = 1.0f;       // Job+0xB8
    bool allStartDirections = false;          // Job+0xBC (also implied when startDir == -1)
    bool allowDiagWithoutOrthogonals = false; // Job+0xBE
    bool allowInitialTurn = true;             // Router+0x89
    bool startBackward = false;               // Initial gear (false = forward)
    bool allowPartial = false;                // Router+0x146
    int32_t maxExpansions = 1024;             // Router+0x14C
    int32_t gridWidth = 0;                    // Optional map width (0 = 14-bit max)
    int32_t gridHeight = 0;                   // Optional map height (0 = 14-bit max)
};

enum class SmartAStarStatus {
    Idle,
    InProgress,
    Succeeded,
    Failed,
};

// Matches retail mode dispatch (CRouter::SearchSlice & CRouter::BuildWaypoints).
inline constexpr bool IsSmartAStarSimpleMode(const SmartAStarParams& params) noexcept {
    return params.turnAfterSteps == 0 && params.maxTurns >= 4;
}

// Clean-room bounded incremental full-state A* solver emitting stable RetailNode32 chains.
class SmartAStarSolver final {
public:
    SmartAStarSolver() = default;
    ~SmartAStarSolver() = default;

    SmartAStarSolver(const SmartAStarSolver&) = delete;
    SmartAStarSolver& operator=(const SmartAStarSolver&) = delete;

    SmartAStarSolver(SmartAStarSolver&& other) noexcept;
    SmartAStarSolver& operator=(SmartAStarSolver&& other) noexcept;

    void Reset();

    // Initializes a new search. Returns true when active (InProgress), false on immediate failure.
    bool Begin(const SmartAStarParams& params, const SmartAStarCallbacks& callbacks);

    // Executes up to maxExpansionsInSlice node expansions while honoring params.maxExpansions.
    SmartAStarStatus StepSlice(int32_t maxExpansionsInSlice);

    SmartAStarStatus Status() const noexcept { return status_; }
    bool IsActive() const noexcept { return status_ == SmartAStarStatus::InProgress; }
    bool Succeeded() const noexcept { return status_ == SmartAStarStatus::Succeeded; }
    bool IsPartialResult() const noexcept { return isPartialResult_; }
    bool IsSimpleMode() const noexcept { return isSimple_; }
    int32_t Expansions() const noexcept { return expansions_; }
    int32_t MaxExpansions() const noexcept { return params_.maxExpansions; }

    const std::vector<RetailNode32>& ResultChain() const noexcept { return resultChain_; }
    RetailNode32* ResultNode() noexcept {
        return resultChain_.empty() ? nullptr : &resultChain_.back();
    }
    const RetailNode32* ResultNode() const noexcept {
        return resultChain_.empty() ? nullptr : &resultChain_.back();
    }

private:
    struct SearchNode {
        int32_t parentIndex = -1;
        int32_t x = 0;
        int32_t y = 0;
        float g = 0.0f;
        float h = 0.0f;
        float edgeCost = 0.0f;
        uint8_t dir = 0;
        uint8_t backward = 0;
        uint8_t straightSteps = 0;
        uint8_t closed = 0;
    };

    struct OpenEntry {
        float fSort = 0.0f;
        float h = 0.0f;
        float g = 0.0f;
        uint32_t nodeIndex = 0;

        bool operator>(const OpenEntry& other) const noexcept {
            if (fSort != other.fSort) {
                return fSort > other.fSort;
            }
            if (h != other.h) {
                return h > other.h;
            }
            return nodeIndex > other.nodeIndex;
        }
    };

    bool IsInBounds(int32_t x, int32_t y) const noexcept;
    float ComputeHeuristic(int32_t x, int32_t y) const noexcept;
    float ComputeTieBreaker(int32_t x, int32_t y) const noexcept;
    float ComputeDirectionalEdgeCost(
        float baseMoveCost,
        int32_t curDir,
        int32_t nextDir,
        bool curBackward,
        bool nextBackward
    ) const noexcept;
    bool IsGoalNode(const SearchNode& node) const noexcept;

    void SeedRoot(int32_t dir, bool backward, uint8_t straightSteps, float initialG);
    void RelaxState(
        int32_t parentIndex,
        int32_t x,
        int32_t y,
        int32_t dir,
        bool backward,
        uint8_t straightSteps,
        float newG,
        float edgeCost
    );
    int32_t PopNextLiveOpen();
    void UpdateBestPartial(int32_t nodeIndex) noexcept;
    void ExpandSimpleNode(int32_t nodeIndex);
    void ExpandDirectionalNode(int32_t nodeIndex);
    void FinalizeSucceeded(int32_t goalNodeIndex);
    void FinalizeExhausted();
    void MaterializeChain(int32_t endNodeIndex);
    void RebindResultParentPointers() noexcept;
    void ReleaseSearchScratch();

    SmartAStarParams params_{};
    SmartAStarCallbacks callbacks_{};
    SmartAStarStatus status_ = SmartAStarStatus::Idle;

    bool isSimple_ = false;
    bool isPartialResult_ = false;
    int32_t turnAfterSteps_ = 0;
    int32_t maxTurns_ = 4;
    uint8_t straightStepsCap_ = 0;
    float effTurnPenalty_ = kSmartAStarMinTurnPenalty;
    float effBackwardPenalty_ = kSmartAStarMinBackwardPenalty;
    float effGearChangePenalty_ = kSmartAStarMinBackwardChangePenalty;
    double startGoalDx_ = 0.0;
    double startGoalDy_ = 0.0;
    double startGoalDist_ = 0.0;

    int32_t expansions_ = 0;
    int32_t bestPartialIndex_ = -1;

    std::vector<SearchNode> nodes_;
    std::unordered_map<uint64_t, uint32_t> stateToNode_;
    std::priority_queue<OpenEntry, std::vector<OpenEntry>, std::greater<OpenEntry>> open_;
    std::vector<RetailNode32> resultChain_;
};

} // namespace bw
