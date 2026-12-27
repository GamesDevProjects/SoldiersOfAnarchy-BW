#include "hook/bw_game_state.h"

#include "common/bw_aob.h"
#include "common/bw_logger.h"
#include "common/bw_signatures.h"
#include "hook/patch_active_pause.h"

#include <windows.h>

#include <atomic>
#include <mutex>

namespace bw {

namespace {

enum class ResolveState : uint8_t {
    Unresolved = 0,
    Resolved = 1,
    Failed = 2,
};

std::atomic<uint8_t> g_resolveState{static_cast<uint8_t>(ResolveState::Unresolved)};
std::atomic<uintptr_t> g_pauseSpMpBranchAddr{0};
std::atomic<void* const*> g_networkGlobalPtrSlot{nullptr};
std::atomic<NetworkIsMultiplayerFn> g_networkIsMultiplayer{nullptr};
std::mutex g_resolveMutex;

GameNetworkBindings LoadBindingsLockedOrAtomic() noexcept {
    GameNetworkBindings b{};
    b.pauseSpMpBranchAddr = g_pauseSpMpBranchAddr.load(std::memory_order_acquire);
    b.networkGlobalPtrSlot = g_networkGlobalPtrSlot.load(std::memory_order_acquire);
    b.isMultiplayerFn = g_networkIsMultiplayer.load(std::memory_order_acquire);
    return b;
}

} // namespace

bool EvaluateSafeSinglePlayerSession(const GameNetworkBindings& bindings) noexcept {
    if (!bindings.IsResolved()) {
        return false;
    }
    void* const netObj = *bindings.networkGlobalPtrSlot;
    if (!netObj) {
        return false;
    }
    return !bindings.isMultiplayerFn(netObj);
}

bool EvaluateIsMultiplayerSession(const GameNetworkBindings& bindings) noexcept {
    if (!bindings.IsResolved()) {
        return false;
    }
    void* const netObj = *bindings.networkGlobalPtrSlot;
    if (!netObj) {
        return false;
    }
    return bindings.isMultiplayerFn(netObj);
}

GameNetworkBindings GetCachedGameNetworkBindings() noexcept {
    const auto state = static_cast<ResolveState>(g_resolveState.load(std::memory_order_acquire));
    if (state != ResolveState::Resolved) {
        return GameNetworkBindings{};
    }
    return LoadBindingsLockedOrAtomic();
}

GameNetworkBindings ResolveGameNetworkBindings() {
    const auto state = static_cast<ResolveState>(g_resolveState.load(std::memory_order_acquire));
    if (state != ResolveState::Unresolved) {
        return GetCachedGameNetworkBindings();
    }

    std::lock_guard<std::mutex> lock(g_resolveMutex);
    const auto rechecked = static_cast<ResolveState>(g_resolveState.load(std::memory_order_acquire));
    if (rechecked != ResolveState::Unresolved) {
        return GetCachedGameNetworkBindings();
    }

    void* const exeBase = GetModuleHandleW(nullptr);
    const auto branchAddr = ScanModuleSectionUnique(
        exeBase, sig::kPauseSpMpBranch.section, sig::kPauseSpMpBranch.pattern);
    if (!branchAddr) {
        BW_LOG_WARN("GameState: failed to resolve PAUSE_SP_MP_BRANCH; SP guard will fail closed.");
        g_resolveState.store(static_cast<uint8_t>(ResolveState::Failed), std::memory_order_release);
        return GameNetworkBindings{};
    }

    const auto spMpTargets = ResolvePauseSpMpTargets(
        reinterpret_cast<const uint8_t*>(*branchAddr),
        sig::kPauseSpMpIsMultiplayerNextOffset,
        *branchAddr
    );
    if (!spMpTargets) {
        BW_LOG_WARN("GameState: failed to decode g_network / Network::IsMultiplayer; SP guard will fail closed.");
        g_resolveState.store(static_cast<uint8_t>(ResolveState::Failed), std::memory_order_release);
        return GameNetworkBindings{};
    }

    g_pauseSpMpBranchAddr.store(*branchAddr, std::memory_order_release);
    g_networkGlobalPtrSlot.store(
        reinterpret_cast<void* const*>(spMpTargets->networkGlobalPtrAddr),
        std::memory_order_release
    );
    g_networkIsMultiplayer.store(
        reinterpret_cast<NetworkIsMultiplayerFn>(spMpTargets->isMultiplayerAddr),
        std::memory_order_release
    );
    g_resolveState.store(static_cast<uint8_t>(ResolveState::Resolved), std::memory_order_release);

    BW_LOG_INFO(
        "GameState: resolved network guard (Branch=0x%08X, gNet=0x%08X, IsMP=0x%08X).",
        static_cast<unsigned>(*branchAddr),
        static_cast<unsigned>(spMpTargets->networkGlobalPtrAddr),
        static_cast<unsigned>(spMpTargets->isMultiplayerAddr)
    );
    return LoadBindingsLockedOrAtomic();
}

bool IsSafeSinglePlayerSession() {
    const auto state = static_cast<ResolveState>(g_resolveState.load(std::memory_order_acquire));
    if (state == ResolveState::Unresolved) {
        return EvaluateSafeSinglePlayerSession(ResolveGameNetworkBindings());
    }
    if (state != ResolveState::Resolved) {
        return false;
    }
    return EvaluateSafeSinglePlayerSession(LoadBindingsLockedOrAtomic());
}

bool QueryIsMultiplayerSession() noexcept {
    const auto state = static_cast<ResolveState>(g_resolveState.load(std::memory_order_acquire));
    if (state != ResolveState::Resolved) {
        return false;
    }
    return EvaluateIsMultiplayerSession(LoadBindingsLockedOrAtomic());
}

void SetGameNetworkBindingsForTest(const GameNetworkBindings& bindings) noexcept {
    std::lock_guard<std::mutex> lock(g_resolveMutex);
    g_pauseSpMpBranchAddr.store(bindings.pauseSpMpBranchAddr, std::memory_order_release);
    g_networkGlobalPtrSlot.store(bindings.networkGlobalPtrSlot, std::memory_order_release);
    g_networkIsMultiplayer.store(bindings.isMultiplayerFn, std::memory_order_release);
    const ResolveState nextState =
        bindings.IsResolved() ? ResolveState::Resolved : ResolveState::Failed;
    g_resolveState.store(static_cast<uint8_t>(nextState), std::memory_order_release);
}

void ResetGameNetworkBindings() noexcept {
    std::lock_guard<std::mutex> lock(g_resolveMutex);
    g_resolveState.store(static_cast<uint8_t>(ResolveState::Unresolved), std::memory_order_release);
    g_pauseSpMpBranchAddr.store(0, std::memory_order_release);
    g_networkGlobalPtrSlot.store(nullptr, std::memory_order_release);
    g_networkIsMultiplayer.store(nullptr, std::memory_order_release);
}

} // namespace bw
