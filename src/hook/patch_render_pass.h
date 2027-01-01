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
    dx7_bridge::MarkWorldGeometryEndFn markWorldGeometryEnd = nullptr;
    dx7_bridge::MarkWorldEndFn markWorldEnd = nullptr;
    dx7_bridge::SubmitLightFn submitLight = nullptr;
    dx7_bridge::SubmitLootMarkersFn submitLootMarkers = nullptr;
    dx7_bridge::SetPauseBannerFn setPauseBanner = nullptr;
    dx7_bridge::SubmitPauseOverlayFn submitPauseOverlay = nullptr;
    dx7_bridge::SetSimTimeFn setSimTime = nullptr;
    dx7_bridge::SubmitGrassBendersFn submitGrassBenders = nullptr;
    dx7_bridge::SetModelTagFn setModelTag = nullptr;
    dx7_bridge::TagTextureSurfaceFn tagTextureSurface = nullptr;
    dx7_bridge::SetMapBoundsFn setMapBounds = nullptr;
    dx7_bridge::SubmitBlastStampsFn submitBlastStamps = nullptr;
    dx7_bridge::ClearBlastMaskFn clearBlastMask = nullptr;
    dx7_bridge::SaveBlastMaskFn saveBlastMask = nullptr;
    dx7_bridge::LoadBlastMaskFn loadBlastMask = nullptr;
    dx7_bridge::ClearAssetCachesFn clearAssetCaches = nullptr;
    dx7_bridge::SubmitSkinnedCharFn submitSkinnedChar = nullptr;
    dx7_bridge::EvalCharSocketFn evalCharSocket = nullptr;
    dx7_bridge::SetCharVanillaTagFn setCharVanillaTag = nullptr;
    dx7_bridge::IsDualPassRecordingFn isDualPassRecording = nullptr;
    dx7_bridge::SubmitVfxEventFn submitVfxEvent = nullptr;
    dx7_bridge::SubmitVfxEmitterFn submitVfxEmitter = nullptr;
    dx7_bridge::SetVfxVanillaTagFn setVfxVanillaTag = nullptr;
    dx7_bridge::IsVfxActiveFn isVfxActive = nullptr;
    dx7_bridge::SubmitWeatherFn submitWeather = nullptr;
    dx7_bridge::PushAchievementToastFn pushAchievementToast = nullptr;

    bool HasAnyExport() const noexcept {
        return setSceneMode != nullptr ||
               setPassTag != nullptr ||
               shouldSkipStockShadowRtt != nullptr ||
               markWorldGeometryEnd != nullptr ||
               markWorldEnd != nullptr ||
               submitLight != nullptr ||
               submitLootMarkers != nullptr ||
               setPauseBanner != nullptr ||
               submitPauseOverlay != nullptr ||
               setSimTime != nullptr ||
               submitGrassBenders != nullptr ||
               setModelTag != nullptr ||
               tagTextureSurface != nullptr ||
               setMapBounds != nullptr ||
               submitBlastStamps != nullptr ||
               clearBlastMask != nullptr ||
               saveBlastMask != nullptr ||
               loadBlastMask != nullptr ||
               clearAssetCaches != nullptr ||
               submitSkinnedChar != nullptr ||
               evalCharSocket != nullptr ||
               setCharVanillaTag != nullptr ||
               isDualPassRecording != nullptr ||
               submitVfxEvent != nullptr ||
               submitVfxEmitter != nullptr ||
               setVfxVanillaTag != nullptr ||
               isVfxActive != nullptr ||
               submitWeather != nullptr ||
               pushAchievementToast != nullptr;
    }
};

using BridgeProcLookupFn = FARPROC(*)(HMODULE, const char*) noexcept;

// Resolves the optional bw_dx7_* exports using a custom proc lookup callback (exposed for unit tests).
Dx7BridgeDispatch ResolveDx7BridgeExportsWithLookup(
    HMODULE ddrawModule,
    BridgeProcLookupFn lookup
) noexcept;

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
    Dx7BridgeDispatch RefreshAndGet() const noexcept;

    // Resets cached module/dispatch pointers and tracked scene/pass/boundary state.
    void Reset() noexcept;

    // Pushes a new scene mode (forwarding to ddraw.dll when available) and returns the previous mode.
    dx7_bridge::SceneMode PushSceneMode(dx7_bridge::SceneMode mode) noexcept;
    void RestoreSceneMode(dx7_bridge::SceneMode previous) noexcept;

    // Pushes a new pass tag (forwarding to ddraw.dll when available) and returns the previous tag.
    dx7_bridge::PassTag PushPassTag(dx7_bridge::PassTag tag) noexcept;
    void RestorePassTag(dx7_bridge::PassTag previous) noexcept;

    // Queries ddraw.dll whether StockShadowRttGen should early-return S_OK.
    bool ShouldSkipStockShadowRtt() noexcept;

    // Stage 4 render-pass boundaries (once-per-frame guards reset on Mission/Bunker entry).
    void BeginWorldRenderFrame() noexcept;
    bool NotifyWorldGeometryEndOnce() noexcept;
    bool NotifyWorldEndOnce() noexcept;

    // Stage 4 dynamic light, loot marker, and tactical active pause submission helpers.
    void SubmitLight(const BwDx7DynamicLight* light) noexcept;
    void SubmitLootMarkers(const BwDx7LootMarker* markers, uint32_t count) noexcept;
    void SetPauseBanner(const BwDx7PauseBannerState* state) noexcept;
    void SubmitPauseOverlay(
        const BwDx7PauseSegment* segments,
        uint32_t segmentCount,
        const BwDx7PauseMarker* markers,
        uint32_t markerCount
    ) noexcept;

    // Stage 5 pause-aware simulation time and interactive grass bender submission helpers.
    void SetSimTime(float simTimeSec) noexcept;
    void SubmitGrassBenders(const BwDx7GrassBender* benders, uint32_t count) noexcept;

    // Stage 6 3D model stem tagging and retail VFS texture surface tagging.
    uint32_t PushModelTag(uint32_t modelTagHash) noexcept;
    void RestoreModelTag(uint32_t previousHash) noexcept;
    void TagTextureSurface(void* ddsSurface7, const char* vfsPath) noexcept;

    // Stage 5.6 dynamic blast/fire burn mask & sidecar save/load helpers.
    void SetMapBounds(float worldWidth, float worldHeight) noexcept;
    void SubmitBlastStamps(const BwDx7BlastStamp* stamps, uint32_t count) noexcept;
    void ClearBlastMask() noexcept;
    bool SaveBlastMask(const wchar_t* sidecarPath) noexcept;
    bool LoadBlastMask(const wchar_t* sidecarPath) noexcept;

    // Stage 7 deferred per-level D3D11 PBR asset and instanced mesh cache clear request.
    void ClearAssetCaches() const noexcept;

    // Stage 8 GPU-skinned PBR character submission and hand-socket query helpers (null-safe on ABI v5/v6).
    bool SubmitSkinnedChar(const BwSkinnedCharDrawDesc* desc) const noexcept;
    bool EvalCharSocket(
        uint64_t entityKey,
        uint32_t rigId,
        uint32_t animStemHash,
        float floatFrame,
        uint32_t socketId,
        float outMatrix16[16]
    ) const noexcept;

    // Stage 8 dual-pass vanilla character draw tag & recording query (null-safe on ABI <= v7).
    bool PushCharVanillaTag(bool enabled) noexcept;
    void RestoreCharVanillaTag(bool previous) noexcept;
    bool IsDualPassRecording() const noexcept;

    // Stage 9 Tier-3 VFX active query, event/emitter/weather submission & vanilla draw tagging (null-safe on ABI <= v8/v9).
    bool IsVfxActive() const noexcept;
    bool SubmitVfxEvent(const BwDx7VfxEvent& evt) const noexcept;
    bool SubmitVfxEmitter(const BwDx7VfxEmitter& emitter) const noexcept;
    bool SubmitWeather(const BwDx7WeatherState& state) const noexcept;
    bool PushAchievementToast(const BwDx7AchievementToast& toast) const noexcept;
    void SetVfxVanillaTag(bool enabled) noexcept;
    bool PushVfxVanillaTag(bool enabled) noexcept;
    void RestoreVfxVanillaTag(bool previous) noexcept;

    dx7_bridge::SceneMode CurrentSceneMode() const noexcept;
    dx7_bridge::PassTag CurrentPassTag() const noexcept;
    bool HasWorldGeometryEndFired() const noexcept;
    bool HasWorldEndFired() const noexcept;
    uint32_t ResolveCountForTest() const noexcept;

private:
    ModuleQueryFn moduleQuery_ = nullptr;
    ExportResolveFn exportResolve_ = nullptr;

    mutable std::mutex resolveMutex_;
    mutable std::atomic<HMODULE> cachedModule_{nullptr};
    mutable std::atomic<dx7_bridge::SetSceneModeFn> fnSetSceneMode_{nullptr};
    mutable std::atomic<dx7_bridge::SetPassTagFn> fnSetPassTag_{nullptr};
    mutable std::atomic<dx7_bridge::ShouldSkipStockShadowRttFn> fnShouldSkipStockShadowRtt_{nullptr};
    mutable std::atomic<dx7_bridge::MarkWorldGeometryEndFn> fnMarkWorldGeometryEnd_{nullptr};
    mutable std::atomic<dx7_bridge::MarkWorldEndFn> fnMarkWorldEnd_{nullptr};
    mutable std::atomic<dx7_bridge::SubmitLightFn> fnSubmitLight_{nullptr};
    mutable std::atomic<dx7_bridge::SubmitLootMarkersFn> fnSubmitLootMarkers_{nullptr};
    mutable std::atomic<dx7_bridge::SetPauseBannerFn> fnSetPauseBanner_{nullptr};
    mutable std::atomic<dx7_bridge::SubmitPauseOverlayFn> fnSubmitPauseOverlay_{nullptr};
    mutable std::atomic<dx7_bridge::SetSimTimeFn> fnSetSimTime_{nullptr};
    mutable std::atomic<dx7_bridge::SubmitGrassBendersFn> fnSubmitGrassBenders_{nullptr};
    mutable std::atomic<dx7_bridge::SetModelTagFn> fnSetModelTag_{nullptr};
    mutable std::atomic<dx7_bridge::TagTextureSurfaceFn> fnTagTextureSurface_{nullptr};
    mutable std::atomic<dx7_bridge::SetMapBoundsFn> fnSetMapBounds_{nullptr};
    mutable std::atomic<dx7_bridge::SubmitBlastStampsFn> fnSubmitBlastStamps_{nullptr};
    mutable std::atomic<dx7_bridge::ClearBlastMaskFn> fnClearBlastMask_{nullptr};
    mutable std::atomic<dx7_bridge::SaveBlastMaskFn> fnSaveBlastMask_{nullptr};
    mutable std::atomic<dx7_bridge::LoadBlastMaskFn> fnLoadBlastMask_{nullptr};
    mutable std::atomic<dx7_bridge::ClearAssetCachesFn> fnClearAssetCaches_{nullptr};
    mutable std::atomic<dx7_bridge::SubmitSkinnedCharFn> fnSubmitSkinnedChar_{nullptr};
    mutable std::atomic<dx7_bridge::EvalCharSocketFn> fnEvalCharSocket_{nullptr};
    mutable std::atomic<dx7_bridge::SetCharVanillaTagFn> fnSetCharVanillaTag_{nullptr};
    mutable std::atomic<dx7_bridge::IsDualPassRecordingFn> fnIsDualPassRecording_{nullptr};
    mutable std::atomic<dx7_bridge::SubmitVfxEventFn> fnSubmitVfxEvent_{nullptr};
    mutable std::atomic<dx7_bridge::SubmitVfxEmitterFn> fnSubmitVfxEmitter_{nullptr};
    mutable std::atomic<dx7_bridge::SetVfxVanillaTagFn> fnSetVfxVanillaTag_{nullptr};
    mutable std::atomic<dx7_bridge::IsVfxActiveFn> fnIsVfxActive_{nullptr};
    mutable std::atomic<dx7_bridge::SubmitWeatherFn> fnSubmitWeather_{nullptr};
    mutable std::atomic<dx7_bridge::PushAchievementToastFn> fnPushAchievementToast_{nullptr};
    mutable std::atomic<uint32_t> resolveCount_{0u};

    std::atomic<uint32_t> currentSceneMode_{static_cast<uint32_t>(dx7_bridge::SceneMode::Unknown)};
    std::atomic<uint32_t> currentPassTag_{static_cast<uint32_t>(dx7_bridge::PassTag::Default)};
    std::atomic<uint32_t> currentModelTag_{0u};
    std::atomic<bool> currentCharVanillaTag_{false};
    std::atomic<bool> currentVfxVanillaTag_{false};
    std::atomic<bool> worldGeometryEndFired_{false};
    std::atomic<bool> worldEndFired_{false};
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

// RAII scope guard saving and restoring Stage 9 VFX vanilla draw tag across retail FX Render calls.
class ScopedVfxVanillaTag final {
public:
    explicit ScopedVfxVanillaTag(RenderPassBridgeClient& client, bool enabled = true) noexcept
        : client_(client), previous_(client.PushVfxVanillaTag(enabled)) {}

    ~ScopedVfxVanillaTag() noexcept {
        client_.RestoreVfxVanillaTag(previous_);
    }

    ScopedVfxVanillaTag(const ScopedVfxVanillaTag&) = delete;
    ScopedVfxVanillaTag& operator=(const ScopedVfxVanillaTag&) = delete;

private:
    RenderPassBridgeClient& client_;
    bool previous_;
};

// Shared render-pass bridge client used by Stage 4 emitter/loot patches.
RenderPassBridgeClient& GetRenderPassBridgeClient() noexcept;

// Optional callback invoked right before WorldEnd notifies ddraw.dll (used by Stage 4
// tick-originated emitters such as weapon muzzle flashes).
using PreWorldEndCallback = void(*)() noexcept;
void SetPreWorldEndCallback(PreWorldEndCallback cb) noexcept;

// Independent pre-WorldEnd callback invoked right before WorldEnd notifies ddraw.dll
// (used by Stage 4C FoW-safe loot marker collection so it never collides with dynamic lights).
using PreWorldEndLootCallback = void(*)(dx7_bridge::SceneMode mode) noexcept;
void SetPreWorldEndLootCallback(PreWorldEndLootCallback cb) noexcept;

// Independent pre-WorldEnd callback for tactical active pause route & banner updates.
using PreWorldEndPauseCallback = void(*)(dx7_bridge::SceneMode mode) noexcept;
void SetPreWorldEndPauseCallback(PreWorldEndPauseCallback cb) noexcept;

// Pre-WorldGeometryEnd callbacks invoked right before MarkWorldGeometryEnd() in Mission/Bunker
// (used by Stage 5 pause-aware simTime & interactive grass bender submission).
using PreWorldGeometryEndCallback = void(*)(dx7_bridge::SceneMode mode) noexcept;
bool RegisterPreWorldGeometryEndCallback(PreWorldGeometryEndCallback cb) noexcept;
void UnregisterPreWorldGeometryEndCallback(PreWorldGeometryEndCallback cb) noexcept;

// Evaluates StockShadowRttGen detour behavior: early-returns S_OK when bridge requests skip,
// otherwise scopes PassTag to Default while invoking orig(self) so internal 128x128 RTT
// caster draws are never misclassified as LandscapeTerrain.
HRESULT InvokeStockShadowRttGenWithBridge(
    RenderPassBridgeClient& client,
    void* self,
    HRESULT(__thiscall* orig)(void*)
) noexcept;

// Clean testable detour invocation helpers for Stage 4 WorldGeometryEnd & WorldEnd boundaries.
HRESULT InvokeMissionRenderWithBridge(
    RenderPassBridgeClient& client,
    void* self,
    HRESULT(__thiscall* orig)(void*)
) noexcept;

HRESULT InvokeBunkerRenderWithBridge(
    RenderPassBridgeClient& client,
    void* self,
    HRESULT(__thiscall* orig)(void*)
) noexcept;

HRESULT InvokeLandscapeRenderPass2WithBridge(
    RenderPassBridgeClient& client,
    void* self,
    HRESULT(__thiscall* orig)(void*)
) noexcept;

HRESULT InvokeGuiRenderWithBridge(
    RenderPassBridgeClient& client,
    void* self,
    HRESULT(__thiscall* orig)(void*)
) noexcept;

HRESULT InvokeMissionSelectorRenderWithBridge(
    RenderPassBridgeClient& client,
    void* self,
    HRESULT(__thiscall* orig)(void*)
) noexcept;

// Pure mission-lifecycle predicate for per-level D3D11 asset cache clearing:
// triggers strictly on mission exit or mission swap (previousMission != nullptr &&
// previousMission != currentMission), never on initial mission entry (nullptr -> Mission)
// which fires on Mission Tick 1 after loading.
constexpr bool ShouldClearAssetCachesOnMissionLifecycle(
    const void* previousMission,
    const void* currentMission
) noexcept {
    return previousMission != nullptr && previousMission != currentMission;
}

bool InstallRenderPassPatch(const Config& cfg);
void UninstallRenderPassPatch();

} // namespace bw
