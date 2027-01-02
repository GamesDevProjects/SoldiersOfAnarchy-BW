#pragma once

#include "common/bw_dx7_bridge_abi.h"

#include <cstdint>
#include <vector>

namespace bw::dx7 {

enum class BridgeBoundaryEvent : uint32_t {
    WorldGeometryEnd = 0u,
    WorldEnd         = 1u,
};

struct BridgeFrameMarkers {
    bool worldGeometryEndMarked = false;
    bool worldEndMarked = false;
    uint64_t worldGeometryEndCount = 0u;
    uint64_t worldEndCount = 0u;
};

using BridgeBoundaryCallback = void(*)(BridgeBoundaryEvent evt, void* userData) noexcept;
using BridgeBoundaryRetainCallback = bool(*)(void* userData) noexcept;
using BridgeBoundaryReleaseCallback = void(*)(void* userData) noexcept;

// Stage 5.6 pending blast/fire burn mask operations drained atomically in causal order
// (clear -> bounds -> stamps).
struct PendingBlastOps {
    bool hasClear = false;
    bool hasBounds = false;
    float worldWidth = 0.0f;
    float worldHeight = 0.0f;
    std::vector<BwDx7BlastStamp> stamps;
};

inline constexpr size_t kMaxPendingBlastStamps = 2048u;
inline constexpr float kMinBlastMapBound = 16.0f;
inline constexpr float kMaxBlastMapBound = 16384.0f;

using BlastSaveCallback = bool(*)(void* ctx, const wchar_t* path);
using BlastLoadCallback = bool(*)(void* ctx, const wchar_t* path);

using SkinnedCharSubmitCallback = bool(*)(void* ctx, const BwSkinnedCharDrawDesc* desc);
using SkinnedCharEvalSocketCallback = bool(*)(
    void* ctx,
    uint64_t entityKey,
    uint32_t rigId,
    uint32_t animStemHash,
    float floatFrame,
    uint32_t socketId,
    float outMatrix16[16]
);

// Per-submission resolution result returned by D3D11Backend::OnBridgeResolveVfxClass.
enum class VfxResolveDecision : uint8_t {
    Reject = 0u,         // Unmapped, inactive, missing preset, or saturated pool -> fail open to retail FX
    SuppressOnly = 1u,   // Action::Suppress or already-seen one-shot -> suppress retail FX without queueing
    AcceptExisting = 2u, // Already-active or already-queued sustained emitter -> coalesce update without reserving a new slot
    AllocateNew = 3u,    // New event or new sustained emitter with available slot -> queue for frame ingestion
};

using VfxResolveClassCallback = VfxResolveDecision(*)(
    void* ctx,
    uint32_t classIdHash,
    float scale,
    uint64_t key,
    bool isSustained,
    const uint64_t* pendingEventKeys,
    size_t pendingEventCount,
    const uint64_t* pendingEmitterKeys,
    size_t pendingEmitterCount
);
using VfxResolveWeatherCallback = bool(*)(void* ctx, uint32_t weatherType);

// Lock-free atomic scene mode and pass tag state shared between ddraw.dll C ABI exports
// and the D3D7/D3D11 renderer (Dx7Direct3DDevice / D3D11Backend).
void SetBridgeSceneMode(uint32_t mode) noexcept;
dx7_bridge::SceneMode GetBridgeSceneMode() noexcept;

void SetBridgePassTag(uint32_t tag) noexcept;
dx7_bridge::PassTag GetBridgePassTag() noexcept;

void SetBridgeCsmReady(bool ready) noexcept;
bool IsBridgeCsmReady() noexcept;

// Returns true when sceneMode == Mission, csmReady == true, and active shadow config
// has shadows.enabled == true (matching REQ-8 / REQ-10).
bool IsBridgeCsmActive();

// Returns true ONLY when sceneMode == Mission, csmReady == true, and active shadow config
// has both shadows.enabled and shadows.skipStockShadowRtt enabled.
bool ShouldSkipStockShadowRtt();

// Stage 4 per-frame boundary markers and dynamic light / loot marker queues.
// BeginBridgeFrame clears per-frame marker flags and submitted lights/loot markers.
void BeginBridgeFrame() noexcept;
void MarkBridgeWorldGeometryEnd() noexcept;
void MarkBridgeWorldEnd() noexcept;
void SubmitBridgeLight(const BwDx7DynamicLight* light) noexcept;
void SubmitBridgeLootMarkers(const BwDx7LootMarker* markers, uint32_t count) noexcept;
void SetBridgePauseBanner(const BwDx7PauseBannerState* state) noexcept;
void SubmitBridgePauseOverlay(
    const BwDx7PauseSegment* segments,
    uint32_t segmentCount,
    const BwDx7PauseMarker* markers,
    uint32_t markerCount
) noexcept;

// Stage 5 pause-aware simulation time (preserved across BeginBridgeFrame, cleared by ResetBridgeState)
// and per-frame grass benders (cleared on BeginBridgeFrame and ResetBridgeState).
void SetBridgeSimTime(float simTimeSec) noexcept;
float GetBridgeSimTime() noexcept;
void SubmitBridgeGrassBenders(const BwDx7GrassBender* benders, uint32_t count) noexcept;
std::vector<BwDx7GrassBender> CopyBridgeSubmittedGrassBenders();

// Stage 6 active 3D model stem hash and retail VFS texture surface tagging.
void SetBridgeModelTag(uint32_t modelTagHash) noexcept;
uint32_t GetBridgeModelTag() noexcept;
void TagBridgeTextureSurface(void* ddsSurface7, const char* vfsPath) noexcept;

// Stage 7 deferred per-level D3D11 PBR asset and instanced mesh cache clearing.
// Survives BeginBridgeFrame() and is consumed strictly on the main render thread in BeginScene().
void RequestBridgeAssetCacheClear() noexcept;
bool ConsumePendingBridgeAssetCacheClear() noexcept;

// Stage 5.6 world-space blast/fire burn mask state and persistence callback hooks.
// Unconsumed pending blast ops survive BeginBridgeFrame() and are only consumed by
// DrainPendingBlastOps() or cleared by ResetBridgeState().
void SetBridgeMapBounds(float worldWidth, float worldHeight) noexcept;
void SubmitBridgeBlastStamps(const BwDx7BlastStamp* stamps, uint32_t count) noexcept;
void ClearBridgeBlastMask() noexcept;
bool SaveBridgeBlastMask(const wchar_t* sidecarPath) noexcept;
bool LoadBridgeBlastMask(const wchar_t* sidecarPath) noexcept;
bool DrainPendingBlastOps(PendingBlastOps& outOps);
void SetBlastPersistenceCallbacks(
    void* ctx,
    BlastSaveCallback saveCb,
    BlastLoadCallback loadCb
) noexcept;
void ClearBlastPersistenceCallbacks(void* expectedCtx) noexcept;

// Stage 8 GPU-skinned PBR character submission and hand-socket evaluation bridge hooks.
// Synchronous dispatch into the active D3D11Backend; returns false when Stage 8 is inactive,
// HdContent=0, F9 Vanilla preview is active, or the requested rig mesh is unavailable.
bool SubmitBridgeSkinnedChar(const BwSkinnedCharDrawDesc* desc) noexcept;
bool EvalBridgeCharSocket(
    uint64_t entityKey,
    uint32_t rigId,
    uint32_t animStemHash,
    float floatFrame,
    uint32_t socketId,
    float outMatrix16[16]
) noexcept;
void SetSkinnedCharCallbacks(
    void* ctx,
    SkinnedCharSubmitCallback submitCb,
    SkinnedCharEvalSocketCallback evalSocketCb
) noexcept;
void ClearSkinnedCharCallbacks(void* expectedCtx) noexcept;

// Stage 8 dual-pass vanilla character draw tag and recording-mode query (ABI v8).
// Cleared on BeginBridgeFrame() and ResetBridgeState().
void SetBridgeCharVanillaTag(uint32_t enabled) noexcept;
bool IsBridgeCharVanillaTagActive() noexcept;
void SetBridgeDualPassRecording(bool active) noexcept;
bool IsBridgeDualPassRecording() noexcept;

// Stage 9 Tier-3 VFX per-frame event/emitter queues, vanilla-draw tag, and active query (ABI v9).
// Event/emitter queues and vanilla tag are cleared on BeginBridgeFrame() and ResetBridgeState().
// SubmitBridgeVfxEvent/Emitter return true when handled via SpawnPreset or Suppress, and false
// on Action::None, invalid input, or inactive VFX (enabling fail-closed vanilla fallback per class).
bool SubmitBridgeVfxEvent(const BwDx7VfxEvent* evt) noexcept;
bool SubmitBridgeVfxEmitter(const BwDx7VfxEmitter* emitter) noexcept;
std::vector<BwDx7VfxEvent> CopyBridgeSubmittedVfxEvents();
std::vector<BwDx7VfxEmitter> CopyBridgeSubmittedVfxEmitters();
void SetBridgeVfxVanillaTag(uint32_t enabled) noexcept;
bool IsBridgeVfxVanillaTagActive() noexcept;
void SetBridgeVfxReady(bool ready) noexcept;
bool IsBridgeVfxReady() noexcept;
bool IsBridgeVfxActive();
void SetVfxResolveCallback(void* ctx, VfxResolveClassCallback resolveCb) noexcept;
void ClearVfxResolveCallback(void* expectedCtx) noexcept;

// Stage 9 Wave 2 per-frame weather volume submission (ABI v10).
// Cleared on BeginBridgeFrame() and ResetBridgeState().
// Returns true ONLY when weather overhaul is active (VfxOverhaul && VfxWeather &&
// SceneMode == Mission && weather assets ready) and state was accepted; false otherwise.
bool SubmitBridgeWeather(const BwDx7WeatherState* state) noexcept;
bool CopyBridgeSubmittedWeather(BwDx7WeatherState& outState) noexcept;
void SetVfxWeatherResolveCallback(void* ctx, VfxResolveWeatherCallback resolveCb) noexcept;
void ClearVfxWeatherResolveCallback(void* expectedCtx) noexcept;

// Achievements System FIFO toast queue (ABI v11).
// Survives BeginBridgeFrame() so toasts display across frame/scene transitions; cleared on ResetBridgeState().
inline constexpr size_t kMaxQueuedAchievementToasts = 16u;
bool PushBridgeAchievementToast(const BwDx7AchievementToast* toast) noexcept;
bool PopBridgeAchievementToast(BwDx7AchievementToast& outToast) noexcept;
size_t GetQueuedAchievementToastCount() noexcept;

BridgeFrameMarkers GetBridgeFrameMarkers() noexcept;
BwDx7PauseBannerState GetBridgePauseBanner() noexcept;
std::vector<BwDx7DynamicLight> CopyBridgeSubmittedLights();
std::vector<BwDx7LootMarker> CopyBridgeSubmittedLootMarkers();
void CopyBridgeSubmittedPauseOverlay(
    std::vector<BwDx7PauseSegment>& outSegments,
    std::vector<BwDx7PauseMarker>& outMarkers
);

// Registers/unregisters the active renderer callback notified on WorldGeometryEnd / WorldEnd.
// Optional retainCb/releaseCb hooks pin userData lifetime across each accepted invocation.
// ClearBridgeBoundaryCallback (and SetBridgeBoundaryCallback when replacing an active callback)
// drains other threads' in-flight callback invocations before returning (exempting only the
// calling thread's own re-entrant depth so same-thread re-entry never deadlocks).
void SetBridgeBoundaryCallback(
    BridgeBoundaryCallback cb,
    void* userData,
    BridgeBoundaryRetainCallback retainCb = nullptr,
    BridgeBoundaryReleaseCallback releaseCb = nullptr
) noexcept;
void ClearBridgeBoundaryCallback(void* expectedUserData) noexcept;

// Resets scene mode, pass tag, csmReady, Stage 4 frame queues/markers, and any test config override.
void ResetBridgeState() noexcept;

// Test-only lightweight shadow-config override so unit tests can exercise all 4 gating
// conditions of ShouldSkipStockShadowRtt() without mutating global DX7 config files.
void SetBridgeShadowConfigOverrideForTest(bool shadowsEnabled, bool skipStockShadowRtt) noexcept;
void ClearBridgeShadowConfigOverrideForTest() noexcept;

// Test-only lightweight VFX config override for IsBridgeVfxActive() gating tests.
void SetBridgeVfxConfigOverrideForTest(bool vfxActive) noexcept;
void ClearBridgeVfxConfigOverrideForTest() noexcept;
void SetBridgeVfxWeatherConfigOverrideForTest(bool weatherEnabled) noexcept;
void ClearBridgeVfxWeatherConfigOverrideForTest() noexcept;

} // namespace bw::dx7
