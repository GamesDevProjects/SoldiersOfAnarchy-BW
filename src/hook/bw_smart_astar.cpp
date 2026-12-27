#include "hook/bw_smart_astar.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace bw {

namespace {

inline constexpr float kRelaxEpsilon = 1e-5f;
inline constexpr float kPartialTieEpsilon = 1e-5f;
inline constexpr double kCrossTieScale = 1e-4;
inline constexpr double kCrossTieDamping = 0.01;

inline bool IsPositiveCost(float cost) noexcept {
    return std::isfinite(cost) && cost > 0.0f;
}

inline float SanitizePenalty(float value, float minFloor) noexcept {
    if (!std::isfinite(value) || value < minFloor) {
        return minFloor;
    }
    return value;
}

} // namespace

SmartAStarSolver::SmartAStarSolver(SmartAStarSolver&& other) noexcept
    : params_(other.params_),
      callbacks_(other.callbacks_),
      status_(other.status_),
      isSimple_(other.isSimple_),
      isPartialResult_(other.isPartialResult_),
      turnAfterSteps_(other.turnAfterSteps_),
      maxTurns_(other.maxTurns_),
      straightStepsCap_(other.straightStepsCap_),
      effTurnPenalty_(other.effTurnPenalty_),
      effBackwardPenalty_(other.effBackwardPenalty_),
      effGearChangePenalty_(other.effGearChangePenalty_),
      startGoalDx_(other.startGoalDx_),
      startGoalDy_(other.startGoalDy_),
      startGoalDist_(other.startGoalDist_),
      expansions_(other.expansions_),
      bestPartialIndex_(other.bestPartialIndex_),
      nodes_(std::move(other.nodes_)),
      stateToNode_(std::move(other.stateToNode_)),
      open_(std::move(other.open_)),
      resultChain_(std::move(other.resultChain_)) {
    RebindResultParentPointers();
    other.status_ = SmartAStarStatus::Idle;
    other.isPartialResult_ = false;
    other.expansions_ = 0;
    other.bestPartialIndex_ = -1;
}

SmartAStarSolver& SmartAStarSolver::operator=(SmartAStarSolver&& other) noexcept {
    if (this == &other) {
        return *this;
    }
    params_ = other.params_;
    callbacks_ = other.callbacks_;
    status_ = other.status_;
    isSimple_ = other.isSimple_;
    isPartialResult_ = other.isPartialResult_;
    turnAfterSteps_ = other.turnAfterSteps_;
    maxTurns_ = other.maxTurns_;
    straightStepsCap_ = other.straightStepsCap_;
    effTurnPenalty_ = other.effTurnPenalty_;
    effBackwardPenalty_ = other.effBackwardPenalty_;
    effGearChangePenalty_ = other.effGearChangePenalty_;
    startGoalDx_ = other.startGoalDx_;
    startGoalDy_ = other.startGoalDy_;
    startGoalDist_ = other.startGoalDist_;
    expansions_ = other.expansions_;
    bestPartialIndex_ = other.bestPartialIndex_;
    nodes_ = std::move(other.nodes_);
    stateToNode_ = std::move(other.stateToNode_);
    open_ = std::move(other.open_);
    resultChain_ = std::move(other.resultChain_);
    RebindResultParentPointers();

    other.status_ = SmartAStarStatus::Idle;
    other.isPartialResult_ = false;
    other.expansions_ = 0;
    other.bestPartialIndex_ = -1;
    return *this;
}

void SmartAStarSolver::Reset() {
    ReleaseSearchScratch();
    resultChain_.clear();
    params_ = SmartAStarParams{};
    callbacks_ = SmartAStarCallbacks{};
    status_ = SmartAStarStatus::Idle;
    isSimple_ = false;
    isPartialResult_ = false;
    turnAfterSteps_ = 0;
    maxTurns_ = 4;
    straightStepsCap_ = 0;
    effTurnPenalty_ = kSmartAStarMinTurnPenalty;
    effBackwardPenalty_ = kSmartAStarMinBackwardPenalty;
    effGearChangePenalty_ = kSmartAStarMinBackwardChangePenalty;
    startGoalDx_ = 0.0;
    startGoalDy_ = 0.0;
    startGoalDist_ = 0.0;
    expansions_ = 0;
    bestPartialIndex_ = -1;
}

bool SmartAStarSolver::IsInBounds(int32_t x, int32_t y) const noexcept {
    if (x < 0 || y < 0 || x >= kSmartAStarMaxGridCoord || y >= kSmartAStarMaxGridCoord) {
        return false;
    }
    if (params_.gridWidth > 0 && x >= params_.gridWidth) {
        return false;
    }
    if (params_.gridHeight > 0 && y >= params_.gridHeight) {
        return false;
    }
    return true;
}

float SmartAStarSolver::ComputeHeuristic(int32_t x, int32_t y) const noexcept {
    const double dx = static_cast<double>(params_.goalX - x);
    const double dy = static_cast<double>(params_.goalY - y);
    return static_cast<float>(std::hypot(dx, dy));
}

float SmartAStarSolver::ComputeTieBreaker(int32_t x, int32_t y) const noexcept {
    if (startGoalDist_ <= 1e-6) {
        return 0.0f;
    }
    const double dx1 = static_cast<double>(x - params_.goalX);
    const double dy1 = static_cast<double>(y - params_.goalY);
    const double cross = std::fabs(dx1 * startGoalDy_ - dy1 * startGoalDx_);
    const double perpDist = cross / startGoalDist_;
    // Smooth bounded monotonic tie-breaker: ~1e-4 * perpDist near the line, strictly < 0.01 globally
    // so open-field paths track the start->goal line cleanly without breaking admissibility/optimality.
    return static_cast<float>((kCrossTieScale * perpDist) / (1.0 + kCrossTieDamping * perpDist));
}

float SmartAStarSolver::ComputeDirectionalEdgeCost(
    float baseMoveCost,
    int32_t curDir,
    int32_t nextDir,
    bool curBackward,
    bool nextBackward
) const noexcept {
    float cost = baseMoveCost;
    const int32_t turnSteps = SmartAStarDirStepDiff(curDir, nextDir);
    if (turnSteps > 0) {
        const float turnMult = 1.0f + (effTurnPenalty_ - 1.0f) * static_cast<float>(turnSteps);
        cost *= turnMult;
    }
    if (nextBackward) {
        cost *= effBackwardPenalty_;
    }
    if (nextBackward != curBackward) {
        cost += effGearChangePenalty_;
    }
    return cost;
}

bool SmartAStarSolver::IsGoalNode(const SearchNode& node) const noexcept {
    if (node.x != params_.goalX || node.y != params_.goalY) {
        return false;
    }
    if (isSimple_) {
        return true;
    }
    if (params_.goalDir < 0 || params_.goalDir >= kSmartAStarDirCount) {
        return true;
    }
    return static_cast<int32_t>(node.dir) == params_.goalDir;
}

bool SmartAStarSolver::Begin(const SmartAStarParams& params, const SmartAStarCallbacks& callbacks) {
    Reset();

    params_ = params;
    callbacks_ = callbacks;

    if (!callbacks_.moveCost || params_.maxExpansions <= 0 ||
        !IsInBounds(params_.startX, params_.startY) ||
        !IsInBounds(params_.goalX, params_.goalY)) {
        status_ = SmartAStarStatus::Failed;
        return false;
    }

    turnAfterSteps_ = std::clamp(params_.turnAfterSteps, 0, 255);
    maxTurns_ = std::clamp(params_.maxTurns, 0, 4);
    isSimple_ = (turnAfterSteps_ == 0 && maxTurns_ >= 4);
    straightStepsCap_ = isSimple_
        ? 0u
        : static_cast<uint8_t>(std::max(1, turnAfterSteps_));

    effTurnPenalty_ = SanitizePenalty(params_.turnPenalty, kSmartAStarMinTurnPenalty);
    effBackwardPenalty_ = SanitizePenalty(params_.backwardPenalty, kSmartAStarMinBackwardPenalty);
    effGearChangePenalty_ = SanitizePenalty(params_.backwardChangePenalty, kSmartAStarMinBackwardChangePenalty);

    startGoalDx_ = static_cast<double>(params_.startX - params_.goalX);
    startGoalDy_ = static_cast<double>(params_.startY - params_.goalY);
    startGoalDist_ = std::hypot(startGoalDx_, startGoalDy_);

    // Optional goal footprint pre-validation when partial fallback is disabled.
    if (callbacks_.footprintCost && !params_.allowPartial) {
        if (isSimple_) {
            if (!IsPositiveCost(callbacks_.footprintCost(callbacks_.userData, params_.goalX, params_.goalY, 0))) {
                status_ = SmartAStarStatus::Failed;
                return false;
            }
        } else if (params_.goalDir >= 0 && params_.goalDir < kSmartAStarDirCount) {
            if (!IsPositiveCost(callbacks_.footprintCost(callbacks_.userData, params_.goalX, params_.goalY, params_.goalDir))) {
                status_ = SmartAStarStatus::Failed;
                return false;
            }
        } else {
            bool anyGoalDirValid = false;
            for (int32_t d = 0; d < kSmartAStarDirCount; ++d) {
                if (IsPositiveCost(callbacks_.footprintCost(callbacks_.userData, params_.goalX, params_.goalY, d))) {
                    anyGoalDirValid = true;
                    break;
                }
            }
            if (!anyGoalDirValid) {
                status_ = SmartAStarStatus::Failed;
                return false;
            }
        }
    }

    const size_t initialReserve = static_cast<size_t>(std::clamp(params_.maxExpansions * 2, 64, 4096));
    nodes_.reserve(initialReserve);
    stateToNode_.reserve(initialReserve);

    if (isSimple_) {
        if (callbacks_.footprintCost &&
            !IsPositiveCost(callbacks_.footprintCost(callbacks_.userData, params_.startX, params_.startY, 0))) {
            status_ = SmartAStarStatus::Failed;
            return false;
        }
        SeedRoot(0, false, 0u, 0.0f);
    } else {
        const uint8_t initStraight = params_.allowInitialTurn
            ? static_cast<uint8_t>(std::min<int32_t>(turnAfterSteps_, static_cast<int32_t>(straightStepsCap_)))
            : 0u;
        const bool seedAllDirs =
            params_.allStartDirections ||
            params_.startDir < 0 ||
            params_.startDir >= kSmartAStarDirCount;
        const bool primaryBackward = params_.backwardAllowed && params_.startBackward;

        auto trySeedDir = [&](int32_t dir) {
            if (callbacks_.footprintCost &&
                !IsPositiveCost(callbacks_.footprintCost(callbacks_.userData, params_.startX, params_.startY, dir))) {
                return;
            }
            SeedRoot(dir, primaryBackward, initStraight, 0.0f);
            if (params_.backwardAllowed) {
                // Seed alternate gear with gear-change awareness so reverse/forward start states
                // are represented cleanly without making an initial gear switch free.
                SeedRoot(dir, !primaryBackward, initStraight, effGearChangePenalty_);
            }
        };

        if (seedAllDirs) {
            for (int32_t d = 0; d < kSmartAStarDirCount; ++d) {
                trySeedDir(d);
            }
        } else {
            trySeedDir(params_.startDir);
        }
    }

    if (open_.empty()) {
        status_ = SmartAStarStatus::Failed;
        return false;
    }

    status_ = SmartAStarStatus::InProgress;
    return true;
}

void SmartAStarSolver::SeedRoot(int32_t dir, bool backward, uint8_t straightSteps, float initialG) {
    RelaxState(-1, params_.startX, params_.startY, dir, backward, straightSteps, initialG, 0.0f);
}

void SmartAStarSolver::RelaxState(
    int32_t parentIndex,
    int32_t x,
    int32_t y,
    int32_t dir,
    bool backward,
    uint8_t straightSteps,
    float newG,
    float edgeCost
) {
    const uint64_t key = PackSmartStateKey(x, y, dir, backward, straightSteps);
    const auto it = stateToNode_.find(key);
    if (it != stateToNode_.end()) {
        const uint32_t idx = it->second;
        SearchNode& existing = nodes_[idx];
        if (newG + kRelaxEpsilon < existing.g) {
            existing.parentIndex = parentIndex;
            existing.g = newG;
            existing.edgeCost = edgeCost;
            existing.closed = 0u;
            const float tieBreak = ComputeTieBreaker(x, y);
            open_.push(OpenEntry{newG + existing.h + tieBreak, existing.h, newG, idx});
        }
        return;
    }

    const uint32_t idx = static_cast<uint32_t>(nodes_.size());
    const float h = ComputeHeuristic(x, y);
    const float tieBreak = ComputeTieBreaker(x, y);

    SearchNode node{};
    node.parentIndex = parentIndex;
    node.x = x;
    node.y = y;
    node.g = newG;
    node.h = h;
    node.edgeCost = edgeCost;
    node.dir = static_cast<uint8_t>(dir & 7);
    node.backward = backward ? 1u : 0u;
    node.straightSteps = straightSteps;
    node.closed = 0u;

    nodes_.push_back(node);
    stateToNode_.emplace(key, idx);
    open_.push(OpenEntry{newG + h + tieBreak, h, newG, idx});
}

int32_t SmartAStarSolver::PopNextLiveOpen() {
    while (!open_.empty()) {
        const OpenEntry top = open_.top();
        open_.pop();
        if (top.nodeIndex >= nodes_.size()) {
            continue;
        }
        const SearchNode& node = nodes_[top.nodeIndex];
        if (node.closed != 0u) {
            continue;
        }
        if (top.g > node.g + kRelaxEpsilon) {
            continue;
        }
        return static_cast<int32_t>(top.nodeIndex);
    }
    return -1;
}

void SmartAStarSolver::UpdateBestPartial(int32_t nodeIndex) noexcept {
    if (nodeIndex < 0 || static_cast<size_t>(nodeIndex) >= nodes_.size()) {
        return;
    }
    const SearchNode& cand = nodes_[static_cast<size_t>(nodeIndex)];
    if (bestPartialIndex_ < 0) {
        bestPartialIndex_ = nodeIndex;
        return;
    }

    const SearchNode& best = nodes_[static_cast<size_t>(bestPartialIndex_)];
    if (cand.h + kPartialTieEpsilon < best.h) {
        bestPartialIndex_ = nodeIndex;
        return;
    }
    if (std::fabs(cand.h - best.h) <= kPartialTieEpsilon) {
        if (cand.g + kPartialTieEpsilon < best.g) {
            bestPartialIndex_ = nodeIndex;
            return;
        }
        if (std::fabs(cand.g - best.g) <= kPartialTieEpsilon &&
            cand.backward < best.backward) {
            bestPartialIndex_ = nodeIndex;
        }
    }
}

void SmartAStarSolver::ExpandSimpleNode(int32_t nodeIndex) {
    const int32_t x = nodes_[static_cast<size_t>(nodeIndex)].x;
    const int32_t y = nodes_[static_cast<size_t>(nodeIndex)].y;
    const float baseG = nodes_[static_cast<size_t>(nodeIndex)].g;

    bool cardinalPassable[4]{false, false, false, false};

    // Expand all 4 cardinal neighbors (0, 2, 4, 6) first so diagonal guard reuses their passability.
    for (int32_t i = 0; i < 4; ++i) {
        const int32_t moveDir = i * 2;
        const int32_t nx = x + kSmartAStarDirDelta[moveDir].dx;
        const int32_t ny = y + kSmartAStarDirDelta[moveDir].dy;
        if (!IsInBounds(nx, ny)) {
            continue;
        }
        const float cost = callbacks_.moveCost(callbacks_.userData, x, y, nx, ny, 0);
        if (!IsPositiveCost(cost)) {
            continue;
        }
        cardinalPassable[i] = true;
        RelaxState(nodeIndex, nx, ny, 0, false, 0u, baseG + cost, cost);
    }

    // Expand all 4 diagonal neighbors (1, 3, 5, 7), enforcing orthogonal passability when required.
    for (int32_t i = 0; i < 4; ++i) {
        if (!params_.allowDiagWithoutOrthogonals) {
            const int32_t orthoA = i;
            const int32_t orthoB = (i + 1) & 3;
            if (!cardinalPassable[orthoA] || !cardinalPassable[orthoB]) {
                continue;
            }
        }
        const int32_t moveDir = i * 2 + 1;
        const int32_t nx = x + kSmartAStarDirDelta[moveDir].dx;
        const int32_t ny = y + kSmartAStarDirDelta[moveDir].dy;
        if (!IsInBounds(nx, ny)) {
            continue;
        }
        const float cost = callbacks_.moveCost(callbacks_.userData, x, y, nx, ny, 0);
        if (!IsPositiveCost(cost)) {
            continue;
        }
        RelaxState(nodeIndex, nx, ny, 0, false, 0u, baseG + cost, cost);
    }
}

void SmartAStarSolver::ExpandDirectionalNode(int32_t nodeIndex) {
    const SearchNode cur = nodes_[static_cast<size_t>(nodeIndex)];
    const int32_t curDir = static_cast<int32_t>(cur.dir);
    const bool curBackward = cur.backward != 0u;
    const bool canTurn = static_cast<int32_t>(cur.straightSteps) >= turnAfterSteps_;
    const int32_t allowedTurnSteps = canTurn ? maxTurns_ : 0;

    auto tryDirectionalStep = [&](int32_t nextDir, bool nextBackward) {
        const int32_t moveDir = nextBackward ? ((nextDir + 4) & 7) : nextDir;
        const int32_t nx = cur.x + kSmartAStarDirDelta[moveDir].dx;
        const int32_t ny = cur.y + kSmartAStarDirDelta[moveDir].dy;
        if (!IsInBounds(nx, ny)) {
            return;
        }

        const bool isDiag = (moveDir & 1) != 0;
        int32_t ax = 0;
        int32_t ay = 0;
        int32_t bx = 0;
        int32_t by = 0;
        if (isDiag && !params_.allowDiagWithoutOrthogonals) {
            const int32_t orthoA = (moveDir + 7) & 7;
            const int32_t orthoB = (moveDir + 1) & 7;
            ax = cur.x + kSmartAStarDirDelta[orthoA].dx;
            ay = cur.y + kSmartAStarDirDelta[orthoA].dy;
            bx = cur.x + kSmartAStarDirDelta[orthoB].dx;
            by = cur.y + kSmartAStarDirDelta[orthoB].dy;
            if (!IsInBounds(ax, ay) || !IsInBounds(bx, by)) {
                return;
            }
        }

        const float baseMoveCost = callbacks_.moveCost(callbacks_.userData, cur.x, cur.y, nx, ny, nextDir);
        if (!IsPositiveCost(baseMoveCost)) {
            return;
        }

        if (isDiag && !params_.allowDiagWithoutOrthogonals) {
            const float costA = callbacks_.moveCost(callbacks_.userData, cur.x, cur.y, ax, ay, nextDir);
            if (!IsPositiveCost(costA)) {
                return;
            }
            const float costB = callbacks_.moveCost(callbacks_.userData, cur.x, cur.y, bx, by, nextDir);
            if (!IsPositiveCost(costB)) {
                return;
            }
        }

        const uint8_t nextStraight = (nextDir == curDir)
            ? static_cast<uint8_t>(std::min<int32_t>(
                  static_cast<int32_t>(cur.straightSteps) + 1,
                  static_cast<int32_t>(straightStepsCap_)))
            : 0u;

        const float edgeCost = ComputeDirectionalEdgeCost(
            baseMoveCost, curDir, nextDir, curBackward, nextBackward);
        RelaxState(nodeIndex, nx, ny, nextDir, nextBackward, nextStraight, cur.g + edgeCost, edgeCost);
    };

    for (int32_t nextDir = 0; nextDir < kSmartAStarDirCount; ++nextDir) {
        if (SmartAStarDirStepDiff(curDir, nextDir) > allowedTurnSteps) {
            continue;
        }
        tryDirectionalStep(nextDir, false);
        if (params_.backwardAllowed) {
            tryDirectionalStep(nextDir, true);
        }
    }
}

SmartAStarStatus SmartAStarSolver::StepSlice(int32_t maxExpansionsInSlice) {
    if (status_ != SmartAStarStatus::InProgress) {
        return status_;
    }
    if (maxExpansionsInSlice <= 0) {
        return status_;
    }

    int32_t sliceExpansions = 0;
    while (status_ == SmartAStarStatus::InProgress) {
        if (expansions_ >= params_.maxExpansions) {
            FinalizeExhausted();
            break;
        }
        if (sliceExpansions >= maxExpansionsInSlice) {
            break;
        }

        const int32_t curIdx = PopNextLiveOpen();
        if (curIdx < 0) {
            FinalizeExhausted();
            break;
        }

        nodes_[static_cast<size_t>(curIdx)].closed = 1u;
        ++expansions_;
        ++sliceExpansions;

        UpdateBestPartial(curIdx);

        if (IsGoalNode(nodes_[static_cast<size_t>(curIdx)])) {
            FinalizeSucceeded(curIdx);
            break;
        }

        if (isSimple_) {
            ExpandSimpleNode(curIdx);
        } else {
            ExpandDirectionalNode(curIdx);
        }
    }

    return status_;
}

void SmartAStarSolver::FinalizeSucceeded(int32_t goalNodeIndex) {
    MaterializeChain(goalNodeIndex);
    ReleaseSearchScratch();
    if (!resultChain_.empty()) {
        status_ = SmartAStarStatus::Succeeded;
        isPartialResult_ = false;
    } else {
        status_ = SmartAStarStatus::Failed;
        isPartialResult_ = false;
    }
}

void SmartAStarSolver::FinalizeExhausted() {
    if (params_.allowPartial && bestPartialIndex_ >= 0) {
        MaterializeChain(bestPartialIndex_);
        ReleaseSearchScratch();
        if (!resultChain_.empty()) {
            status_ = SmartAStarStatus::Succeeded;
            isPartialResult_ = true;
            return;
        }
    }

    ReleaseSearchScratch();
    resultChain_.clear();
    status_ = SmartAStarStatus::Failed;
    isPartialResult_ = false;
}

void SmartAStarSolver::MaterializeChain(int32_t endNodeIndex) {
    resultChain_.clear();
    if (endNodeIndex < 0 || static_cast<size_t>(endNodeIndex) >= nodes_.size()) {
        return;
    }

    std::vector<int32_t> pathIndices;
    pathIndices.reserve(64);

    int32_t cursor = endNodeIndex;
    const size_t maxDepth = nodes_.size();
    while (cursor >= 0 && static_cast<size_t>(cursor) < nodes_.size() && pathIndices.size() <= maxDepth) {
        pathIndices.push_back(cursor);
        cursor = nodes_[static_cast<size_t>(cursor)].parentIndex;
    }

    if (pathIndices.empty()) {
        return;
    }

    std::reverse(pathIndices.begin(), pathIndices.end());

    resultChain_.resize(pathIndices.size());
    for (size_t i = 0; i < pathIndices.size(); ++i) {
        const SearchNode& src = nodes_[static_cast<size_t>(pathIndices[i])];
        RetailNode32& dst = resultChain_[i];
        dst = RetailNode32{};
        dst.h = src.h;
        dst.g = (i == 0) ? 0.0f : src.g;
        dst.edgeCost = (i == 0) ? 0.0f : src.edgeCost;
        dst.key = PackRetailNodeKey(src.x, src.y, isSimple_ ? 0 : static_cast<int32_t>(src.dir));
        dst.backward = isSimple_ ? 0u : src.backward;
    }

    RebindResultParentPointers();
}

void SmartAStarSolver::RebindResultParentPointers() noexcept {
    if (resultChain_.empty()) {
        return;
    }
    resultChain_[0].parent = nullptr;
    for (size_t i = 1; i < resultChain_.size(); ++i) {
        resultChain_[i].parent = &resultChain_[i - 1];
    }
}

void SmartAStarSolver::ReleaseSearchScratch() {
    nodes_.clear();
    stateToNode_.clear();
    decltype(open_) emptyOpen;
    open_.swap(emptyOpen);
}

} // namespace bw
