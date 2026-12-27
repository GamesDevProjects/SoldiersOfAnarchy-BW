#pragma once

#include "common/bw_config.h"
#include "common/bw_dx7_bridge_abi.h"

#include <windows.h>

#include <atomic>
#include <cstdint>
#include <mutex>

namespace bw {

// Resolved ddraw.dll bridge function pointers (all null when ddraw.dll is absent or dgVoodoo2).
struct Dx7BridgeDispatch {
    dx7_bridge::SetSceneModeFn setSceneMode = nullptr;
    dx7_bridge::SetPassTagFn setPassTag = nullptr;
    dx7_bridge::ShouldSkipStockShadowRttFn shouldSkipStockShadowRtt = nullptr;

    bool HasAnyExport() const noexcept {
        return setSceneMode != nullptr ||
               setPassTag != nullptr ||
               shouldSkipStockShadowRtt != nullptr;
    }
};

// Resolves the optional bw_dx7_* exports from a loaded ddraw.dll module handle.
// Returns an all-null dispatch table when module is null or lacks our exports (e.g. dgVoodoo2).
Dx7BridgeDispatch ResolveDx7BridgeExports(HMODULE ddrawModule) noexcept;

// Dynamic bridge client that lazily queries GetModuleHandleA("ddraw.dll") and caches
// GetProcAddress results keyed by the observed HMODULE so late-loaded ddraw.dll works
// and dgVoodoo2 incurs zero per-frame GetProcAddress overhead.
class RenderPassBridgeClient {
public:
    using ModuleQueryFn = HMODULE(*)() noexcept;
    using ExportResolveFn = Dx7BridgeDispatch(*)(HMODULE) noexcept;

    RenderPassBridgeClient() noexcept;
    RenderPassBridgeClient(ModuleQueryFn moduleQuery, ExportResolveFn exportResolve) noexcept;

    RenderPassBridgeClient(const RenderPassBridgeClient&) = delete;
    RenderPassBridgeClient& operator=(const RenderPassBridgeClient&) = delete;

    // Refreshes cached exports if the active ddraw.dll HMODULE changed, then returns them.
    Dx7BridgeDispatch RefreshAndGet() noexcept;

    // Resets cached module/dispatch pointers and tracked scene/pass state.
    void Reset() noexcept;

    // Pushes a new scene mode (forwarding to ddraw.dll when available) and returns the previous mode.
    dx7_bridge::SceneMode PushSceneMode(dx7_bridge::SceneMode mode) noexcept;
    void RestoreSceneMode(dx7_bridge::SceneMode previous) noexcept;

    // Pushes a new pass tag (forwarding to ddraw.dll when available) and returns the previous tag.
    dx7_bridge::PassTag PushPassTag(dx7_bridge::PassTag tag) noexcept;
    void RestorePassTag(dx7_bridge::PassTag previous) noexcept;

    // Queries ddraw.dll whether StockShadowRttGen should early-return S_OK.
    bool ShouldSkipStockShadowRtt() noexcept;

    dx7_bridge::SceneMode CurrentSceneMode() const noexcept;
    dx7_bridge::PassTag CurrentPassTag() const noexcept;
    uint32_t ResolveCountForTest() const noexcept;

private:
    ModuleQueryFn moduleQuery_ = nullptr;
    ExportResolveFn exportResolve_ = nullptr;

    std::mutex resolveMutex_;
    std::atomic<HMODULE> cachedModule_{nullptr};
    std::atomic<dx7_bridge::SetSceneModeFn> fnSetSceneMode_{nullptr};
    std::atomic<dx7_bridge::SetPassTagFn> fnSetPassTag_{nullptr};
    std::atomic<dx7_bridge::ShouldSkipStockShadowRttFn> fnShouldSkipStockShadowRtt_{nullptr};
    std::atomic<uint32_t> resolveCount_{0u};

    std::atomic<uint32_t> currentSceneMode_{static_cast<uint32_t>(dx7_bridge::SceneMode::Unknown)};
    std::atomic<uint32_t> currentPassTag_{static_cast<uint32_t>(dx7_bridge::PassTag::Default)};
};

// RAII scope guards saving and restoring SceneMode / PassTag across hooked render calls.
class ScopedSceneMode final {
public:
    ScopedSceneMode(RenderPassBridgeClient& client, dx7_bridge::SceneMode mode) noexcept
        : client_(client), previous_(client.PushSceneMode(mode)) {}

    ~ScopedSceneMode() noexcept {
        client_.RestoreSceneMode(previous_);
    }

    ScopedSceneMode(const ScopedSceneMode&) = delete;
    ScopedSceneMode& operator=(const ScopedSceneMode&) = delete;

private:
    RenderPassBridgeClient& client_;
    dx7_bridge::SceneMode previous_;
};

class ScopedPassTag final {
public:
    ScopedPassTag(RenderPassBridgeClient& client, dx7_bridge::PassTag tag) noexcept
        : client_(client), previous_(client.PushPassTag(tag)) {}

    ~ScopedPassTag() noexcept {
        client_.RestorePassTag(previous_);
    }

    ScopedPassTag(const ScopedPassTag&) = delete;
    ScopedPassTag& operator=(const ScopedPassTag&) = delete;

private:
    RenderPassBridgeClient& client_;
    dx7_bridge::PassTag previous_;
};

// Evaluates StockShadowRttGen detour behavior: early-returns S_OK when bridge requests skip,
// otherwise scopes PassTag to Default while invoking orig(self) so internal 128x128 RTT
// caster draws are never misclassified as LandscapeTerrain.
HRESULT InvokeStockShadowRttGenWithBridge(
    RenderPassBridgeClient& client,
    void* self,
    HRESULT(__thiscall* orig)(void*)
) noexcept;

bool InstallRenderPassPatch(const Config& cfg);
void UninstallRenderPassPatch();

} // namespace bw
