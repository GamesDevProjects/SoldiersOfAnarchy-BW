#pragma once

#include <cstdint>

namespace bw {

using NetworkIsMultiplayerFn = bool(__thiscall*)(void* network);

struct GameNetworkBindings {
    uintptr_t pauseSpMpBranchAddr = 0;
    void* const* networkGlobalPtrSlot = nullptr;
    NetworkIsMultiplayerFn isMultiplayerFn = nullptr;

    bool IsResolved() const noexcept {
        return networkGlobalPtrSlot != nullptr && isMultiplayerFn != nullptr;
    }
};

// Pure evaluator: returns true ONLY when bindings are resolved, *networkGlobalPtrSlot != nullptr,
// and isMultiplayerFn(*networkGlobalPtrSlot) == false. Fails closed (false) otherwise.
bool EvaluateSafeSinglePlayerSession(const GameNetworkBindings& bindings) noexcept;

// Pure evaluator matching Stage 1 ActivePause semantics: returns true only when bindings are
// resolved, *networkGlobalPtrSlot != nullptr, and isMultiplayerFn(*networkGlobalPtrSlot) == true.
bool EvaluateIsMultiplayerSession(const GameNetworkBindings& bindings) noexcept;

// Resolves g_network pointer slot and Network::IsMultiplayer from the current executable once
// via sig::kPauseSpMpBranch and caches the result for all runtime modules (ActivePause + Stage 3).
GameNetworkBindings ResolveGameNetworkBindings();

// Returns currently cached bindings without performing an AoB scan.
GameNetworkBindings GetCachedGameNetworkBindings() noexcept;

// Single-player guard shared by Stage 3 pathfinding and movement hooks.
// Lazily resolves bindings at most once and returns true ONLY when
// g_network != nullptr && Network::IsMultiplayer(g_network) == false.
bool IsSafeSinglePlayerSession();

// Shared multiplayer query using cached bindings (does not trigger a scan if already resolved).
bool QueryIsMultiplayerSession() noexcept;

// Unit-test helpers for deterministic synthetic binding injection and cache reset.
void SetGameNetworkBindingsForTest(const GameNetworkBindings& bindings) noexcept;
void ResetGameNetworkBindings() noexcept;

} // namespace bw
