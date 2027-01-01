#include "hook/patch_render_pass.h"

#include "common/bw_aob.h"
#include "common/bw_logger.h"
#include "common/bw_signatures.h"

#include <MinHook.h>

#include <array>
#include <atomic>

namespace bw {

namespace {

using RenderMethodFn = HRESULT(__thiscall*)(void* self);

HMODULE DefaultQueryDdrawModule() noexcept {
    return GetModuleHandleA("ddraw.dll");
}

FARPROC DefaultBridgeProcLookup(HMODULE module, const char* procName) noexcept {
    return GetProcAddress(module, procName);
}

bool IsWorldSceneMode(dx7_bridge::SceneMode mode) noexcept {
    return mode == dx7_bridge::SceneMode::Mission ||
           mode == dx7_bridge::SceneMode::Bunker;
}

std::atomic<bool> g_installed{false};

void* g_missionRenderTarget = nullptr;
void* g_bunkerRenderTarget = nullptr;
void* g_startRenderTarget = nullptr;
void* g_landscapeRenderTarget = nullptr;
void* g_stockShadowRttGenTarget = nullptr;
void* g_landscapeRenderPass2Target = nullptr;
void* g_guiRenderTarget = nullptr;
void* g_missionSelectorRenderTarget = nullptr;

std::atomic<RenderMethodFn> g_origMissionRender{nullptr};
std::atomic<RenderMethodFn> g_origBunkerRender{nullptr};
std::atomic<RenderMethodFn> g_origStartRender{nullptr};
std::atomic<RenderMethodFn> g_origLandscapeRender{nullptr};
std::atomic<RenderMethodFn> g_origStockShadowRttGen{nullptr};
std::atomic<RenderMethodFn> g_origLandscapeRenderPass2{nullptr};
std::atomic<RenderMethodFn> g_origGuiRender{nullptr};
std::atomic<RenderMethodFn> g_origMissionSelectorRender{nullptr};

RenderPassBridgeClient g_bridgeClient;
std::atomic<PreWorldEndCallback> g_preWorldEndCallback{nullptr};
std::atomic<PreWorldEndLootCallback> g_preWorldEndLootCallback{nullptr};
std::atomic<PreWorldEndPauseCallback> g_preWorldEndPauseCallback{nullptr};

constexpr size_t kMaxPreWorldGeometryEndCallbacks = 8u;
std::mutex g_preWorldGeoEndCallbacksMutex;
std::array<PreWorldGeometryEndCallback, kMaxPreWorldGeometryEndCallbacks> g_preWorldGeoEndCallbacks{};
size_t g_preWorldGeoEndCallbackCount = 0u;

void InvokePreWorldGeometryEndCallbacks(dx7_bridge::SceneMode mode) noexcept {
    std::array<PreWorldGeometryEndCallback, kMaxPreWorldGeometryEndCallbacks> snapshot{};
    size_t count = 0u;
    {
        std::lock_guard<std::mutex> lock(g_preWorldGeoEndCallbacksMutex);
        count = g_preWorldGeoEndCallbackCount;
        for (size_t i = 0u; i < count; ++i) {
            snapshot[i] = g_preWorldGeoEndCallbacks[i];
        }
    }
    for (size_t i = 0u; i < count; ++i) {
        if (snapshot[i]) {
            snapshot[i](mode);
        }
    }
}

HRESULT __fastcall HookedMissionRender(void* self, void* /*edx*/) {
    RenderMethodFn orig = g_origMissionRender.load(std::memory_order_acquire);
    return InvokeMissionRenderWithBridge(g_bridgeClient, self, orig);
}

HRESULT __fastcall HookedBunkerRender(void* self, void* /*edx*/) {
    RenderMethodFn orig = g_origBunkerRender.load(std::memory_order_acquire);
    return InvokeBunkerRenderWithBridge(g_bridgeClient, self, orig);
}

HRESULT __fastcall HookedStartRender(void* self, void* /*edx*/) {
    RenderMethodFn orig = g_origStartRender.load(std::memory_order_acquire);
    if (!orig) {
        return E_FAIL;
    }
    ScopedSceneMode scope(g_bridgeClient, dx7_bridge::SceneMode::Start);
    return orig(self);
}

HRESULT __fastcall HookedLandscapeRender(void* self, void* /*edx*/) {
    RenderMethodFn orig = g_origLandscapeRender.load(std::memory_order_acquire);
    if (!orig) {
        return E_FAIL;
    }
    ScopedPassTag scope(g_bridgeClient, dx7_bridge::PassTag::LandscapeTerrain);
    return orig(self);
}

HRESULT __fastcall HookedStockShadowRttGen(void* self, void* /*edx*/) {
    RenderMethodFn orig = g_origStockShadowRttGen.load(std::memory_order_acquire);
    return InvokeStockShadowRttGenWithBridge(g_bridgeClient, self, orig);
}

HRESULT __fastcall HookedLandscapeRenderPass2(void* self, void* /*edx*/) {
    RenderMethodFn orig = g_origLandscapeRenderPass2.load(std::memory_order_acquire);
    return InvokeLandscapeRenderPass2WithBridge(g_bridgeClient, self, orig);
}

HRESULT __fastcall HookedGuiRender(void* self, void* /*edx*/) {
    RenderMethodFn orig = g_origGuiRender.load(std::memory_order_acquire);
    return InvokeGuiRenderWithBridge(g_bridgeClient, self, orig);
}

HRESULT __fastcall HookedMissionSelectorRender(void* self, void* /*edx*/) {
    RenderMethodFn orig = g_origMissionSelectorRender.load(std::memory_order_acquire);
    return InvokeMissionSelectorRenderWithBridge(g_bridgeClient, self, orig);
}

} // namespace

RenderPassBridgeClient& GetRenderPassBridgeClient() noexcept {
    return g_bridgeClient;
}

void SetPreWorldEndCallback(PreWorldEndCallback cb) noexcept {
    g_preWorldEndCallback.store(cb, std::memory_order_release);
}

void SetPreWorldEndLootCallback(PreWorldEndLootCallback cb) noexcept {
    g_preWorldEndLootCallback.store(cb, std::memory_order_release);
}

void SetPreWorldEndPauseCallback(PreWorldEndPauseCallback cb) noexcept {
    g_preWorldEndPauseCallback.store(cb, std::memory_order_release);
}

bool RegisterPreWorldGeometryEndCallback(PreWorldGeometryEndCallback cb) noexcept {
    if (!cb) {
        return false;
    }
    std::lock_guard<std::mutex> lock(g_preWorldGeoEndCallbacksMutex);
    for (size_t i = 0u; i < g_preWorldGeoEndCallbackCount; ++i) {
        if (g_preWorldGeoEndCallbacks[i] == cb) {
            return true;
        }
    }
    if (g_preWorldGeoEndCallbackCount >= kMaxPreWorldGeometryEndCallbacks) {
        return false;
    }
    g_preWorldGeoEndCallbacks[g_preWorldGeoEndCallbackCount++] = cb;
    return true;
}

void UnregisterPreWorldGeometryEndCallback(PreWorldGeometryEndCallback cb) noexcept {
    if (!cb) {
        return;
    }
    std::lock_guard<std::mutex> lock(g_preWorldGeoEndCallbacksMutex);
    for (size_t i = 0u; i < g_preWorldGeoEndCallbackCount; ++i) {
        if (g_preWorldGeoEndCallbacks[i] == cb) {
            for (size_t j = i + 1u; j < g_preWorldGeoEndCallbackCount; ++j) {
                g_preWorldGeoEndCallbacks[j - 1u] = g_preWorldGeoEndCallbacks[j];
            }
            g_preWorldGeoEndCallbacks[--g_preWorldGeoEndCallbackCount] = nullptr;
            break;
        }
    }
}

Dx7BridgeDispatch ResolveDx7BridgeExportsWithLookup(
    HMODULE ddrawModule,
    BridgeProcLookupFn lookup
) noexcept {
    Dx7BridgeDispatch dispatch{};
    if (!ddrawModule || !lookup) {
        return dispatch;
    }
    dispatch.setSceneMode = reinterpret_cast<dx7_bridge::SetSceneModeFn>(
        lookup(ddrawModule, dx7_bridge::kExportSetSceneMode));
    dispatch.setPassTag = reinterpret_cast<dx7_bridge::SetPassTagFn>(
        lookup(ddrawModule, dx7_bridge::kExportSetPassTag));
    dispatch.shouldSkipStockShadowRtt = reinterpret_cast<dx7_bridge::ShouldSkipStockShadowRttFn>(
        lookup(ddrawModule, dx7_bridge::kExportShouldSkipStockShadowRtt));

    const auto getAbiVersion = reinterpret_cast<dx7_bridge::GetAbiVersionFn>(
        lookup(ddrawModule, dx7_bridge::kExportGetAbiVersion));
    const uint32_t abiVersion = getAbiVersion ? getAbiVersion() : 0u;
    if (dx7_bridge::IsStage4BridgeAbiCompatible(abiVersion)) {
        dispatch.markWorldGeometryEnd = reinterpret_cast<dx7_bridge::MarkWorldGeometryEndFn>(
            lookup(ddrawModule, dx7_bridge::kExportMarkWorldGeometryEnd));
        dispatch.markWorldEnd = reinterpret_cast<dx7_bridge::MarkWorldEndFn>(
            lookup(ddrawModule, dx7_bridge::kExportMarkWorldEnd));
        dispatch.submitLight = reinterpret_cast<dx7_bridge::SubmitLightFn>(
            lookup(ddrawModule, dx7_bridge::kExportSubmitLight));
        dispatch.submitLootMarkers = reinterpret_cast<dx7_bridge::SubmitLootMarkersFn>(
            lookup(ddrawModule, dx7_bridge::kExportSubmitLootMarkers));
        dispatch.setPauseBanner = reinterpret_cast<dx7_bridge::SetPauseBannerFn>(
            lookup(ddrawModule, dx7_bridge::kExportSetPauseBanner));
        dispatch.submitPauseOverlay = reinterpret_cast<dx7_bridge::SubmitPauseOverlayFn>(
            lookup(ddrawModule, dx7_bridge::kExportSubmitPauseOverlay));
        if (dx7_bridge::IsStage5BridgeAbiCompatible(abiVersion)) {
            dispatch.setSimTime = reinterpret_cast<dx7_bridge::SetSimTimeFn>(
                lookup(ddrawModule, dx7_bridge::kExportSetSimTime));
            dispatch.submitGrassBenders = reinterpret_cast<dx7_bridge::SubmitGrassBendersFn>(
                lookup(ddrawModule, dx7_bridge::kExportSubmitGrassBenders));
        }
        if (dx7_bridge::IsStage6BridgeAbiCompatible(abiVersion)) {
            dispatch.setModelTag = reinterpret_cast<dx7_bridge::SetModelTagFn>(
                lookup(ddrawModule, dx7_bridge::kExportSetModelTag));
            dispatch.tagTextureSurface = reinterpret_cast<dx7_bridge::TagTextureSurfaceFn>(
                lookup(ddrawModule, dx7_bridge::kExportTagTextureSurface));
        }
        if (dx7_bridge::IsStage56BridgeAbiCompatible(abiVersion)) {
            dispatch.setMapBounds = reinterpret_cast<dx7_bridge::SetMapBoundsFn>(
                lookup(ddrawModule, dx7_bridge::kExportSetMapBounds));
            dispatch.submitBlastStamps = reinterpret_cast<dx7_bridge::SubmitBlastStampsFn>(
                lookup(ddrawModule, dx7_bridge::kExportSubmitBlastStamps));
            dispatch.clearBlastMask = reinterpret_cast<dx7_bridge::ClearBlastMaskFn>(
                lookup(ddrawModule, dx7_bridge::kExportClearBlastMask));
            dispatch.saveBlastMask = reinterpret_cast<dx7_bridge::SaveBlastMaskFn>(
                lookup(ddrawModule, dx7_bridge::kExportSaveBlastMask));
            dispatch.loadBlastMask = reinterpret_cast<dx7_bridge::LoadBlastMaskFn>(
                lookup(ddrawModule, dx7_bridge::kExportLoadBlastMask));
        }
        if (dx7_bridge::IsCacheClearBridgeAbiCompatible(abiVersion)) {
            dispatch.clearAssetCaches = reinterpret_cast<dx7_bridge::ClearAssetCachesFn>(
                lookup(ddrawModule, dx7_bridge::kExportClearAssetCaches));
        }
        if (dx7_bridge::IsStage8BridgeAbiCompatible(abiVersion)) {
            dispatch.submitSkinnedChar = reinterpret_cast<dx7_bridge::SubmitSkinnedCharFn>(
                lookup(ddrawModule, dx7_bridge::kExportSubmitSkinnedChar));
            dispatch.evalCharSocket = reinterpret_cast<dx7_bridge::EvalCharSocketFn>(
                lookup(ddrawModule, dx7_bridge::kExportEvalCharSocket));
        }
        if (dx7_bridge::IsStage8CharTagBridgeAbiCompatible(abiVersion)) {
            dispatch.setCharVanillaTag = reinterpret_cast<dx7_bridge::SetCharVanillaTagFn>(
                lookup(ddrawModule, dx7_bridge::kExportSetCharVanillaTag));
            dispatch.isDualPassRecording = reinterpret_cast<dx7_bridge::IsDualPassRecordingFn>(
                lookup(ddrawModule, dx7_bridge::kExportIsDualPassRecording));
        }
        if (dx7_bridge::IsStage9VfxBridgeAbiCompatible(abiVersion)) {
            dispatch.submitVfxEvent = reinterpret_cast<dx7_bridge::SubmitVfxEventFn>(
                lookup(ddrawModule, dx7_bridge::kExportSubmitVfxEvent));
            dispatch.submitVfxEmitter = reinterpret_cast<dx7_bridge::SubmitVfxEmitterFn>(
                lookup(ddrawModule, dx7_bridge::kExportSubmitVfxEmitter));
            dispatch.setVfxVanillaTag = reinterpret_cast<dx7_bridge::SetVfxVanillaTagFn>(
                lookup(ddrawModule, dx7_bridge::kExportSetVfxVanillaTag));
            dispatch.isVfxActive = reinterpret_cast<dx7_bridge::IsVfxActiveFn>(
                lookup(ddrawModule, dx7_bridge::kExportIsVfxActive));
        }
        if (dx7_bridge::IsStage9WeatherBridgeAbiCompatible(abiVersion)) {
            dispatch.submitWeather = reinterpret_cast<dx7_bridge::SubmitWeatherFn>(
                lookup(ddrawModule, dx7_bridge::kExportSubmitWeather));
        }
        if (dx7_bridge::IsAchievementsBridgeAbiCompatible(abiVersion)) {
            dispatch.pushAchievementToast = reinterpret_cast<dx7_bridge::PushAchievementToastFn>(
                lookup(ddrawModule, dx7_bridge::kExportPushAchievementToast));
        }
    } else if (dispatch.HasAnyExport() || getAbiVersion != nullptr) {
        BW_LOG_WARN(
            "RenderPass: ddraw.dll bridge ABI version %u < %u; disabling Stage 4 bridge exports while keeping Stage 1-3 active.",
            static_cast<unsigned>(abiVersion),
            static_cast<unsigned>(dx7_bridge::kBwDx7BridgeAbiVersionStage4)
        );
    }
    return dispatch;
}

Dx7BridgeDispatch ResolveDx7BridgeExports(HMODULE ddrawModule) noexcept {
    return ResolveDx7BridgeExportsWithLookup(ddrawModule, &DefaultBridgeProcLookup);
}

RenderPassBridgeClient::RenderPassBridgeClient() noexcept
    : moduleQuery_(&DefaultQueryDdrawModule),
      exportResolve_(&ResolveDx7BridgeExports) {}

RenderPassBridgeClient::RenderPassBridgeClient(
    ModuleQueryFn moduleQuery,
    ExportResolveFn exportResolve
) noexcept
    : moduleQuery_(moduleQuery ? moduleQuery : &DefaultQueryDdrawModule),
      exportResolve_(exportResolve ? exportResolve : &ResolveDx7BridgeExports) {}

Dx7BridgeDispatch RenderPassBridgeClient::RefreshAndGet() const noexcept {
    HMODULE const cur = moduleQuery_();
    if (cur == nullptr) {
        if (cachedModule_.load(std::memory_order_acquire) != nullptr) {
            std::lock_guard<std::mutex> lock(resolveMutex_);
            if (cachedModule_.load(std::memory_order_relaxed) != nullptr) {
                fnSetSceneMode_.store(nullptr, std::memory_order_release);
                fnSetPassTag_.store(nullptr, std::memory_order_release);
                fnShouldSkipStockShadowRtt_.store(nullptr, std::memory_order_release);
                fnMarkWorldGeometryEnd_.store(nullptr, std::memory_order_release);
                fnMarkWorldEnd_.store(nullptr, std::memory_order_release);
                fnSubmitLight_.store(nullptr, std::memory_order_release);
                fnSubmitLootMarkers_.store(nullptr, std::memory_order_release);
                fnSetPauseBanner_.store(nullptr, std::memory_order_release);
                fnSubmitPauseOverlay_.store(nullptr, std::memory_order_release);
                fnSetSimTime_.store(nullptr, std::memory_order_release);
                fnSubmitGrassBenders_.store(nullptr, std::memory_order_release);
                fnSetModelTag_.store(nullptr, std::memory_order_release);
                fnTagTextureSurface_.store(nullptr, std::memory_order_release);
                fnSetMapBounds_.store(nullptr, std::memory_order_release);
                fnSubmitBlastStamps_.store(nullptr, std::memory_order_release);
                fnClearBlastMask_.store(nullptr, std::memory_order_release);
                fnSaveBlastMask_.store(nullptr, std::memory_order_release);
                fnLoadBlastMask_.store(nullptr, std::memory_order_release);
                fnClearAssetCaches_.store(nullptr, std::memory_order_release);
                fnSubmitSkinnedChar_.store(nullptr, std::memory_order_release);
                fnEvalCharSocket_.store(nullptr, std::memory_order_release);
                fnSetCharVanillaTag_.store(nullptr, std::memory_order_release);
                fnIsDualPassRecording_.store(nullptr, std::memory_order_release);
                fnSubmitVfxEvent_.store(nullptr, std::memory_order_release);
                fnSubmitVfxEmitter_.store(nullptr, std::memory_order_release);
                fnSetVfxVanillaTag_.store(nullptr, std::memory_order_release);
                fnIsVfxActive_.store(nullptr, std::memory_order_release);
                fnSubmitWeather_.store(nullptr, std::memory_order_release);
                fnPushAchievementToast_.store(nullptr, std::memory_order_release);
                cachedModule_.store(nullptr, std::memory_order_release);
            }
        }
        return Dx7BridgeDispatch{};
    }

    if (cachedModule_.load(std::memory_order_acquire) != cur) {
        std::lock_guard<std::mutex> lock(resolveMutex_);
        if (cachedModule_.load(std::memory_order_relaxed) != cur) {
            const Dx7BridgeDispatch resolved = exportResolve_(cur);
            fnSetSceneMode_.store(resolved.setSceneMode, std::memory_order_release);
            fnSetPassTag_.store(resolved.setPassTag, std::memory_order_release);
            fnShouldSkipStockShadowRtt_.store(resolved.shouldSkipStockShadowRtt, std::memory_order_release);
            fnMarkWorldGeometryEnd_.store(resolved.markWorldGeometryEnd, std::memory_order_release);
            fnMarkWorldEnd_.store(resolved.markWorldEnd, std::memory_order_release);
            fnSubmitLight_.store(resolved.submitLight, std::memory_order_release);
            fnSubmitLootMarkers_.store(resolved.submitLootMarkers, std::memory_order_release);
            fnSetPauseBanner_.store(resolved.setPauseBanner, std::memory_order_release);
            fnSubmitPauseOverlay_.store(resolved.submitPauseOverlay, std::memory_order_release);
            fnSetSimTime_.store(resolved.setSimTime, std::memory_order_release);
            fnSubmitGrassBenders_.store(resolved.submitGrassBenders, std::memory_order_release);
            fnSetModelTag_.store(resolved.setModelTag, std::memory_order_release);
            fnTagTextureSurface_.store(resolved.tagTextureSurface, std::memory_order_release);
            fnSetMapBounds_.store(resolved.setMapBounds, std::memory_order_release);
            fnSubmitBlastStamps_.store(resolved.submitBlastStamps, std::memory_order_release);
            fnClearBlastMask_.store(resolved.clearBlastMask, std::memory_order_release);
            fnSaveBlastMask_.store(resolved.saveBlastMask, std::memory_order_release);
            fnLoadBlastMask_.store(resolved.loadBlastMask, std::memory_order_release);
            fnClearAssetCaches_.store(resolved.clearAssetCaches, std::memory_order_release);
            fnSubmitSkinnedChar_.store(resolved.submitSkinnedChar, std::memory_order_release);
            fnEvalCharSocket_.store(resolved.evalCharSocket, std::memory_order_release);
            fnSetCharVanillaTag_.store(resolved.setCharVanillaTag, std::memory_order_release);
            fnIsDualPassRecording_.store(resolved.isDualPassRecording, std::memory_order_release);
            fnSubmitVfxEvent_.store(resolved.submitVfxEvent, std::memory_order_release);
            fnSubmitVfxEmitter_.store(resolved.submitVfxEmitter, std::memory_order_release);
            fnSetVfxVanillaTag_.store(resolved.setVfxVanillaTag, std::memory_order_release);
            fnIsVfxActive_.store(resolved.isVfxActive, std::memory_order_release);
            fnSubmitWeather_.store(resolved.submitWeather, std::memory_order_release);
            fnPushAchievementToast_.store(resolved.pushAchievementToast, std::memory_order_release);
            resolveCount_.fetch_add(1u, std::memory_order_relaxed);
            cachedModule_.store(cur, std::memory_order_release);
        }
    }

    return Dx7BridgeDispatch{
        fnSetSceneMode_.load(std::memory_order_acquire),
        fnSetPassTag_.load(std::memory_order_acquire),
        fnShouldSkipStockShadowRtt_.load(std::memory_order_acquire),
        fnMarkWorldGeometryEnd_.load(std::memory_order_acquire),
        fnMarkWorldEnd_.load(std::memory_order_acquire),
        fnSubmitLight_.load(std::memory_order_acquire),
        fnSubmitLootMarkers_.load(std::memory_order_acquire),
        fnSetPauseBanner_.load(std::memory_order_acquire),
        fnSubmitPauseOverlay_.load(std::memory_order_acquire),
        fnSetSimTime_.load(std::memory_order_acquire),
        fnSubmitGrassBenders_.load(std::memory_order_acquire),
        fnSetModelTag_.load(std::memory_order_acquire),
        fnTagTextureSurface_.load(std::memory_order_acquire),
        fnSetMapBounds_.load(std::memory_order_acquire),
        fnSubmitBlastStamps_.load(std::memory_order_acquire),
        fnClearBlastMask_.load(std::memory_order_acquire),
        fnSaveBlastMask_.load(std::memory_order_acquire),
        fnLoadBlastMask_.load(std::memory_order_acquire),
        fnClearAssetCaches_.load(std::memory_order_acquire),
        fnSubmitSkinnedChar_.load(std::memory_order_acquire),
        fnEvalCharSocket_.load(std::memory_order_acquire),
        fnSetCharVanillaTag_.load(std::memory_order_acquire),
        fnIsDualPassRecording_.load(std::memory_order_acquire),
        fnSubmitVfxEvent_.load(std::memory_order_acquire),
        fnSubmitVfxEmitter_.load(std::memory_order_acquire),
        fnSetVfxVanillaTag_.load(std::memory_order_acquire),
        fnIsVfxActive_.load(std::memory_order_acquire),
        fnSubmitWeather_.load(std::memory_order_acquire),
        fnPushAchievementToast_.load(std::memory_order_acquire),
    };
}

void RenderPassBridgeClient::Reset() noexcept {
    std::lock_guard<std::mutex> lock(resolveMutex_);
    fnSetSceneMode_.store(nullptr, std::memory_order_release);
    fnSetPassTag_.store(nullptr, std::memory_order_release);
    fnShouldSkipStockShadowRtt_.store(nullptr, std::memory_order_release);
    fnMarkWorldGeometryEnd_.store(nullptr, std::memory_order_release);
    fnMarkWorldEnd_.store(nullptr, std::memory_order_release);
    fnSubmitLight_.store(nullptr, std::memory_order_release);
    fnSubmitLootMarkers_.store(nullptr, std::memory_order_release);
    fnSetPauseBanner_.store(nullptr, std::memory_order_release);
    fnSubmitPauseOverlay_.store(nullptr, std::memory_order_release);
    fnSetSimTime_.store(nullptr, std::memory_order_release);
    fnSubmitGrassBenders_.store(nullptr, std::memory_order_release);
    fnSetModelTag_.store(nullptr, std::memory_order_release);
    fnTagTextureSurface_.store(nullptr, std::memory_order_release);
    fnSetMapBounds_.store(nullptr, std::memory_order_release);
    fnSubmitBlastStamps_.store(nullptr, std::memory_order_release);
    fnClearBlastMask_.store(nullptr, std::memory_order_release);
    fnSaveBlastMask_.store(nullptr, std::memory_order_release);
    fnLoadBlastMask_.store(nullptr, std::memory_order_release);
    fnClearAssetCaches_.store(nullptr, std::memory_order_release);
    fnSubmitSkinnedChar_.store(nullptr, std::memory_order_release);
    fnEvalCharSocket_.store(nullptr, std::memory_order_release);
    fnSetCharVanillaTag_.store(nullptr, std::memory_order_release);
    fnIsDualPassRecording_.store(nullptr, std::memory_order_release);
    fnSubmitVfxEvent_.store(nullptr, std::memory_order_release);
    fnSubmitVfxEmitter_.store(nullptr, std::memory_order_release);
    fnSetVfxVanillaTag_.store(nullptr, std::memory_order_release);
    fnIsVfxActive_.store(nullptr, std::memory_order_release);
    fnSubmitWeather_.store(nullptr, std::memory_order_release);
    fnPushAchievementToast_.store(nullptr, std::memory_order_release);
    cachedModule_.store(nullptr, std::memory_order_release);
    resolveCount_.store(0u, std::memory_order_release);
    currentSceneMode_.store(static_cast<uint32_t>(dx7_bridge::SceneMode::Unknown), std::memory_order_release);
    currentPassTag_.store(static_cast<uint32_t>(dx7_bridge::PassTag::Default), std::memory_order_release);
    currentModelTag_.store(0u, std::memory_order_release);
    currentCharVanillaTag_.store(false, std::memory_order_release);
    currentVfxVanillaTag_.store(false, std::memory_order_release);
    worldGeometryEndFired_.store(false, std::memory_order_release);
    worldEndFired_.store(false, std::memory_order_release);
}

dx7_bridge::SceneMode RenderPassBridgeClient::PushSceneMode(dx7_bridge::SceneMode mode) noexcept {
    const uint32_t prevRaw =
        currentSceneMode_.exchange(static_cast<uint32_t>(mode), std::memory_order_acq_rel);
    const Dx7BridgeDispatch d = RefreshAndGet();
    if (d.setSceneMode) {
        d.setSceneMode(static_cast<uint32_t>(mode));
    }
    if (mode != dx7_bridge::SceneMode::Mission && d.setPauseBanner) {
        const BwDx7PauseBannerState off{};
        d.setPauseBanner(&off);
    }
    return dx7_bridge::SanitizeSceneMode(prevRaw);
}

void RenderPassBridgeClient::RestoreSceneMode(dx7_bridge::SceneMode previous) noexcept {
    currentSceneMode_.store(static_cast<uint32_t>(previous), std::memory_order_release);
    const Dx7BridgeDispatch d = RefreshAndGet();
    if (d.setSceneMode) {
        d.setSceneMode(static_cast<uint32_t>(previous));
    }
}

dx7_bridge::PassTag RenderPassBridgeClient::PushPassTag(dx7_bridge::PassTag tag) noexcept {
    const uint32_t prevRaw =
        currentPassTag_.exchange(static_cast<uint32_t>(tag), std::memory_order_acq_rel);
    const Dx7BridgeDispatch d = RefreshAndGet();
    if (d.setPassTag) {
        d.setPassTag(static_cast<uint32_t>(tag));
    }
    return dx7_bridge::SanitizePassTag(prevRaw);
}

void RenderPassBridgeClient::RestorePassTag(dx7_bridge::PassTag previous) noexcept {
    currentPassTag_.store(static_cast<uint32_t>(previous), std::memory_order_release);
    const Dx7BridgeDispatch d = RefreshAndGet();
    if (d.setPassTag) {
        d.setPassTag(static_cast<uint32_t>(previous));
    }
}

bool RenderPassBridgeClient::ShouldSkipStockShadowRtt() noexcept {
    const Dx7BridgeDispatch d = RefreshAndGet();
    if (!d.shouldSkipStockShadowRtt) {
        return false;
    }
    return d.shouldSkipStockShadowRtt() != 0u;
}

void RenderPassBridgeClient::BeginWorldRenderFrame() noexcept {
    worldGeometryEndFired_.store(false, std::memory_order_release);
    worldEndFired_.store(false, std::memory_order_release);
}

bool RenderPassBridgeClient::NotifyWorldGeometryEndOnce() noexcept {
    const dx7_bridge::SceneMode mode = CurrentSceneMode();
    if (!IsWorldSceneMode(mode)) {
        return false;
    }
    bool expected = false;
    if (!worldGeometryEndFired_.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) {
        return false;
    }
    if (this == &g_bridgeClient) {
        InvokePreWorldGeometryEndCallbacks(mode);
    }
    const Dx7BridgeDispatch d = RefreshAndGet();
    if (d.markWorldGeometryEnd) {
        d.markWorldGeometryEnd();
    }
    return true;
}

bool RenderPassBridgeClient::NotifyWorldEndOnce() noexcept {
    const dx7_bridge::SceneMode mode = CurrentSceneMode();
    if (!IsWorldSceneMode(mode)) {
        return false;
    }
    if (!worldGeometryEndFired_.load(std::memory_order_acquire)) {
        return false;
    }
    bool expected = false;
    if (!worldEndFired_.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) {
        return false;
    }
    if (this == &g_bridgeClient) {
        if (PreWorldEndCallback cb = g_preWorldEndCallback.load(std::memory_order_acquire)) {
            cb();
        }
        if (PreWorldEndLootCallback lootCb = g_preWorldEndLootCallback.load(std::memory_order_acquire)) {
            lootCb(mode);
        }
        if (PreWorldEndPauseCallback pauseCb = g_preWorldEndPauseCallback.load(std::memory_order_acquire)) {
            pauseCb(mode);
        }
    }
    const Dx7BridgeDispatch d = RefreshAndGet();
    if (d.markWorldEnd) {
        d.markWorldEnd();
    }
    return true;
}

void RenderPassBridgeClient::SubmitLight(const BwDx7DynamicLight* light) noexcept {
    if (!light) {
        return;
    }
    const Dx7BridgeDispatch d = RefreshAndGet();
    if (d.submitLight) {
        d.submitLight(light);
    }
}

void RenderPassBridgeClient::SubmitLootMarkers(const BwDx7LootMarker* markers, uint32_t count) noexcept {
    const Dx7BridgeDispatch d = RefreshAndGet();
    if (d.submitLootMarkers) {
        d.submitLootMarkers(markers, count);
    }
}

void RenderPassBridgeClient::SetPauseBanner(const BwDx7PauseBannerState* state) noexcept {
    const Dx7BridgeDispatch d = RefreshAndGet();
    if (d.setPauseBanner) {
        d.setPauseBanner(state);
    }
}

void RenderPassBridgeClient::SubmitPauseOverlay(
    const BwDx7PauseSegment* segments,
    uint32_t segmentCount,
    const BwDx7PauseMarker* markers,
    uint32_t markerCount
) noexcept {
    const Dx7BridgeDispatch d = RefreshAndGet();
    if (d.submitPauseOverlay) {
        d.submitPauseOverlay(segments, segmentCount, markers, markerCount);
    }
}

void RenderPassBridgeClient::SetSimTime(float simTimeSec) noexcept {
    const Dx7BridgeDispatch d = RefreshAndGet();
    if (d.setSimTime) {
        d.setSimTime(simTimeSec);
    }
}

void RenderPassBridgeClient::SubmitGrassBenders(const BwDx7GrassBender* benders, uint32_t count) noexcept {
    const Dx7BridgeDispatch d = RefreshAndGet();
    if (d.submitGrassBenders) {
        d.submitGrassBenders(benders, count);
    }
}

uint32_t RenderPassBridgeClient::PushModelTag(uint32_t modelTagHash) noexcept {
    const uint32_t prev = currentModelTag_.exchange(modelTagHash, std::memory_order_acq_rel);
    const Dx7BridgeDispatch d = RefreshAndGet();
    if (d.setModelTag) {
        d.setModelTag(modelTagHash);
    }
    return prev;
}

void RenderPassBridgeClient::RestoreModelTag(uint32_t previousHash) noexcept {
    currentModelTag_.store(previousHash, std::memory_order_release);
    const Dx7BridgeDispatch d = RefreshAndGet();
    if (d.setModelTag) {
        d.setModelTag(previousHash);
    }
}

void RenderPassBridgeClient::TagTextureSurface(void* ddsSurface7, const char* vfsPath) noexcept {
    if (!ddsSurface7 || !vfsPath || vfsPath[0] == '\0') {
        return;
    }
    const Dx7BridgeDispatch d = RefreshAndGet();
    if (d.tagTextureSurface) {
        d.tagTextureSurface(ddsSurface7, vfsPath);
    }
}

void RenderPassBridgeClient::SetMapBounds(float worldWidth, float worldHeight) noexcept {
    const Dx7BridgeDispatch d = RefreshAndGet();
    if (d.setMapBounds) {
        d.setMapBounds(worldWidth, worldHeight);
    }
}

void RenderPassBridgeClient::SubmitBlastStamps(const BwDx7BlastStamp* stamps, uint32_t count) noexcept {
    if (!stamps || count == 0u) {
        return;
    }
    const Dx7BridgeDispatch d = RefreshAndGet();
    if (d.submitBlastStamps) {
        d.submitBlastStamps(stamps, count);
    }
}

void RenderPassBridgeClient::ClearBlastMask() noexcept {
    const Dx7BridgeDispatch d = RefreshAndGet();
    if (d.clearBlastMask) {
        d.clearBlastMask();
    }
}

bool RenderPassBridgeClient::SaveBlastMask(const wchar_t* sidecarPath) noexcept {
    if (!sidecarPath || sidecarPath[0] == L'\0') {
        return false;
    }
    const Dx7BridgeDispatch d = RefreshAndGet();
    return d.saveBlastMask ? (d.saveBlastMask(sidecarPath) != 0u) : false;
}

bool RenderPassBridgeClient::LoadBlastMask(const wchar_t* sidecarPath) noexcept {
    if (!sidecarPath || sidecarPath[0] == L'\0') {
        return false;
    }
    const Dx7BridgeDispatch d = RefreshAndGet();
    return d.loadBlastMask ? (d.loadBlastMask(sidecarPath) != 0u) : false;
}

void RenderPassBridgeClient::ClearAssetCaches() const noexcept {
    const Dx7BridgeDispatch d = RefreshAndGet();
    if (d.clearAssetCaches) {
        d.clearAssetCaches();
    }
}

bool RenderPassBridgeClient::SubmitSkinnedChar(const BwSkinnedCharDrawDesc* desc) const noexcept {
    if (!desc || desc->structSize != sizeof(BwSkinnedCharDrawDesc)) {
        return false;
    }
    const Dx7BridgeDispatch d = RefreshAndGet();
    return d.submitSkinnedChar ? (d.submitSkinnedChar(desc) != 0) : false;
}

bool RenderPassBridgeClient::EvalCharSocket(
    uint64_t entityKey,
    uint32_t rigId,
    uint32_t animStemHash,
    float floatFrame,
    uint32_t socketId,
    float outMatrix16[16]
) const noexcept {
    if (!outMatrix16) {
        return false;
    }
    const Dx7BridgeDispatch d = RefreshAndGet();
    return d.evalCharSocket
        ? (d.evalCharSocket(entityKey, rigId, animStemHash, floatFrame, socketId, outMatrix16) != 0)
        : false;
}

bool RenderPassBridgeClient::PushCharVanillaTag(bool enabled) noexcept {
    const bool prev = currentCharVanillaTag_.exchange(enabled, std::memory_order_acq_rel);
    const Dx7BridgeDispatch d = RefreshAndGet();
    if (d.setCharVanillaTag) {
        d.setCharVanillaTag(enabled ? 1u : 0u);
    }
    return prev;
}

void RenderPassBridgeClient::RestoreCharVanillaTag(bool previous) noexcept {
    currentCharVanillaTag_.store(previous, std::memory_order_release);
    const Dx7BridgeDispatch d = RefreshAndGet();
    if (d.setCharVanillaTag) {
        d.setCharVanillaTag(previous ? 1u : 0u);
    }
}

bool RenderPassBridgeClient::IsDualPassRecording() const noexcept {
    const Dx7BridgeDispatch d = RefreshAndGet();
    if (!d.setCharVanillaTag || !d.isDualPassRecording) {
        return false;
    }
    return d.isDualPassRecording() != 0u;
}

bool RenderPassBridgeClient::IsVfxActive() const noexcept {
    const Dx7BridgeDispatch d = RefreshAndGet();
    if (!d.isVfxActive) {
        return false;
    }
    return d.isVfxActive() != 0u;
}

bool RenderPassBridgeClient::SubmitVfxEvent(const BwDx7VfxEvent& evt) const noexcept {
    if (evt.structSize != sizeof(BwDx7VfxEvent)) {
        return false;
    }
    const Dx7BridgeDispatch d = RefreshAndGet();
    return d.submitVfxEvent ? (d.submitVfxEvent(&evt) != 0u) : false;
}

bool RenderPassBridgeClient::SubmitVfxEmitter(const BwDx7VfxEmitter& emitter) const noexcept {
    if (emitter.structSize != sizeof(BwDx7VfxEmitter)) {
        return false;
    }
    const Dx7BridgeDispatch d = RefreshAndGet();
    return d.submitVfxEmitter ? (d.submitVfxEmitter(&emitter) != 0u) : false;
}

bool RenderPassBridgeClient::SubmitWeather(const BwDx7WeatherState& state) const noexcept {
    if (state.structSize != sizeof(BwDx7WeatherState)) {
        return false;
    }
    const Dx7BridgeDispatch d = RefreshAndGet();
    return d.submitWeather ? (d.submitWeather(&state) != 0u) : false;
}

bool RenderPassBridgeClient::PushAchievementToast(const BwDx7AchievementToast& toast) const noexcept {
    if (toast.structSize != sizeof(BwDx7AchievementToast)) {
        return false;
    }
    const Dx7BridgeDispatch d = RefreshAndGet();
    return d.pushAchievementToast ? (d.pushAchievementToast(&toast) != 0u) : false;
}

void RenderPassBridgeClient::SetVfxVanillaTag(bool enabled) noexcept {
    currentVfxVanillaTag_.store(enabled, std::memory_order_release);
    const Dx7BridgeDispatch d = RefreshAndGet();
    if (d.setVfxVanillaTag) {
        d.setVfxVanillaTag(enabled ? 1u : 0u);
    }
}

bool RenderPassBridgeClient::PushVfxVanillaTag(bool enabled) noexcept {
    const bool prev = currentVfxVanillaTag_.exchange(enabled, std::memory_order_acq_rel);
    const Dx7BridgeDispatch d = RefreshAndGet();
    if (d.setVfxVanillaTag) {
        d.setVfxVanillaTag(enabled ? 1u : 0u);
    }
    return prev;
}

void RenderPassBridgeClient::RestoreVfxVanillaTag(bool previous) noexcept {
    currentVfxVanillaTag_.store(previous, std::memory_order_release);
    const Dx7BridgeDispatch d = RefreshAndGet();
    if (d.setVfxVanillaTag) {
        d.setVfxVanillaTag(previous ? 1u : 0u);
    }
}

dx7_bridge::SceneMode RenderPassBridgeClient::CurrentSceneMode() const noexcept {
    return dx7_bridge::SanitizeSceneMode(currentSceneMode_.load(std::memory_order_acquire));
}

dx7_bridge::PassTag RenderPassBridgeClient::CurrentPassTag() const noexcept {
    return dx7_bridge::SanitizePassTag(currentPassTag_.load(std::memory_order_acquire));
}

bool RenderPassBridgeClient::HasWorldGeometryEndFired() const noexcept {
    return worldGeometryEndFired_.load(std::memory_order_acquire);
}

bool RenderPassBridgeClient::HasWorldEndFired() const noexcept {
    return worldEndFired_.load(std::memory_order_acquire);
}

uint32_t RenderPassBridgeClient::ResolveCountForTest() const noexcept {
    return resolveCount_.load(std::memory_order_acquire);
}

HRESULT InvokeStockShadowRttGenWithBridge(
    RenderPassBridgeClient& client,
    void* self,
    HRESULT(__thiscall* orig)(void*)
) noexcept {
    if (client.ShouldSkipStockShadowRtt()) {
        return S_OK;
    }
    if (!orig) {
        return E_FAIL;
    }
    ScopedPassTag scope(client, dx7_bridge::PassTag::Default);
    return orig(self);
}

HRESULT InvokeMissionRenderWithBridge(
    RenderPassBridgeClient& client,
    void* self,
    HRESULT(__thiscall* orig)(void*)
) noexcept {
    if (!orig) {
        return E_FAIL;
    }
    client.BeginWorldRenderFrame();
    ScopedSceneMode scope(client, dx7_bridge::SceneMode::Mission);
    const HRESULT hr = orig(self);
    if (SUCCEEDED(hr)) {
        // Fallback when both CY2KGUI::Render and MissionSelectorRender were skipped.
        client.NotifyWorldEndOnce();
    }
    return hr;
}

HRESULT InvokeBunkerRenderWithBridge(
    RenderPassBridgeClient& client,
    void* self,
    HRESULT(__thiscall* orig)(void*)
) noexcept {
    if (!orig) {
        return E_FAIL;
    }
    client.BeginWorldRenderFrame();
    ScopedSceneMode scope(client, dx7_bridge::SceneMode::Bunker);
    const HRESULT hr = orig(self);
    if (SUCCEEDED(hr)) {
        // Only fires if CLandscape::RenderPass2 ran (excludes UI-only bunker modes 2 and 4).
        client.NotifyWorldEndOnce();
    }
    return hr;
}

HRESULT InvokeLandscapeRenderPass2WithBridge(
    RenderPassBridgeClient& client,
    void* self,
    HRESULT(__thiscall* orig)(void*)
) noexcept {
    if (!orig) {
        return E_FAIL;
    }
    const HRESULT hr = orig(self);
    if (SUCCEEDED(hr)) {
        client.NotifyWorldGeometryEndOnce();
    }
    return hr;
}

HRESULT InvokeGuiRenderWithBridge(
    RenderPassBridgeClient& client,
    void* self,
    HRESULT(__thiscall* orig)(void*)
) noexcept {
    if (!orig) {
        return E_FAIL;
    }
    // Fires strictly before 2D GUI rendering (and only after WorldGeometryEnd ran in this frame,
    // automatically skipping Start menu and UI-only Bunker modes 2/4).
    client.NotifyWorldEndOnce();
    return orig(self);
}

HRESULT InvokeMissionSelectorRenderWithBridge(
    RenderPassBridgeClient& client,
    void* self,
    HRESULT(__thiscall* orig)(void*)
) noexcept {
    if (!orig) {
        return E_FAIL;
    }
    // Handles hidden-GUI Mission frames ([mission+0x38] == 0) where CY2KGUI::Render is skipped.
    if (client.CurrentSceneMode() == dx7_bridge::SceneMode::Mission) {
        client.NotifyWorldEndOnce();
    }
    return orig(self);
}

bool InstallRenderPassPatch(const Config& cfg) {
    if (!cfg.enabled) {
        return false;
    }

    bool expected = false;
    if (!g_installed.compare_exchange_strong(expected, true)) {
        return true;
    }

    void* const exeBase = GetModuleHandleW(nullptr);
    const auto missionAddr =
        ScanModuleSectionUnique(exeBase, sig::kMissionRender.section, sig::kMissionRender.pattern);
    const auto bunkerAddr =
        ScanModuleSectionUnique(exeBase, sig::kBunkerRender.section, sig::kBunkerRender.pattern);
    const auto startAddr =
        ScanModuleSectionUnique(exeBase, sig::kStartRender.section, sig::kStartRender.pattern);
    const auto landscapeAddr =
        ScanModuleSectionUnique(exeBase, sig::kLandscapeRender.section, sig::kLandscapeRender.pattern);
    const auto shadowRttAddr =
        ScanModuleSectionUnique(exeBase, sig::kStockShadowRttGen.section, sig::kStockShadowRttGen.pattern);
    const auto landscapePass2Addr =
        ScanModuleSectionUnique(exeBase, sig::kLandscapeRenderPass2.section, sig::kLandscapeRenderPass2.pattern);
    const auto guiRenderAddr =
        ScanModuleSectionUnique(exeBase, sig::kGuiRender.section, sig::kGuiRender.pattern);
    const auto missionSelectorAddr =
        ScanModuleSectionUnique(exeBase, sig::kMissionSelectorRender.section, sig::kMissionSelectorRender.pattern);

    const auto missionWorldGeoEndAnchor = ScanModuleSectionUnique(
        exeBase, sig::kMissionWorldGeometryEnd.section, sig::kMissionWorldGeometryEnd.pattern);
    const auto missionWorldEndAnchor = ScanModuleSectionUnique(
        exeBase, sig::kMissionWorldEnd.section, sig::kMissionWorldEnd.pattern);
    const auto bunkerWorldGeoEndAnchor = ScanModuleSectionUnique(
        exeBase, sig::kBunkerWorldGeometryEnd.section, sig::kBunkerWorldGeometryEnd.pattern);
    const auto bunkerWorldEndAnchor = ScanModuleSectionUnique(
        exeBase, sig::kBunkerWorldEnd.section, sig::kBunkerWorldEnd.pattern);

    if (!missionAddr || !bunkerAddr || !startAddr || !landscapeAddr || !shadowRttAddr ||
        !landscapePass2Addr || !guiRenderAddr || !missionSelectorAddr ||
        !missionWorldGeoEndAnchor || !missionWorldEndAnchor ||
        !bunkerWorldGeoEndAnchor || !bunkerWorldEndAnchor) {
        BW_LOG_WARN(
            "RenderPass: failed to resolve required signatures "
            "(MISSION=%d, BUNKER=%d, START=%d, LANDSCAPE=%d, SHADOW_RTT=%d, "
            "PASS2=%d, GUI=%d, SELECTOR=%d, ANCHORS=%d/%d/%d/%d).",
            missionAddr.has_value() ? 1 : 0,
            bunkerAddr.has_value() ? 1 : 0,
            startAddr.has_value() ? 1 : 0,
            landscapeAddr.has_value() ? 1 : 0,
            shadowRttAddr.has_value() ? 1 : 0,
            landscapePass2Addr.has_value() ? 1 : 0,
            guiRenderAddr.has_value() ? 1 : 0,
            missionSelectorAddr.has_value() ? 1 : 0,
            missionWorldGeoEndAnchor.has_value() ? 1 : 0,
            missionWorldEndAnchor.has_value() ? 1 : 0,
            bunkerWorldGeoEndAnchor.has_value() ? 1 : 0,
            bunkerWorldEndAnchor.has_value() ? 1 : 0
        );
        g_installed.store(false, std::memory_order_release);
        return false;
    }

    auto installOne = [](uintptr_t addr, void* detour, void*& targetSlot, auto& origAtomic, const char* label) -> bool {
        void* const target = reinterpret_cast<void*>(addr);
        void* orig = nullptr;
        const MH_STATUS createSt = MH_CreateHook(target, detour, &orig);
        if (createSt != MH_OK) {
            BW_LOG_ERROR("RenderPass: MH_CreateHook(%s) failed: %d", label, static_cast<int>(createSt));
            return false;
        }
        targetSlot = target;
        using FnType = decltype(origAtomic.load());
        origAtomic.store(reinterpret_cast<FnType>(orig), std::memory_order_release);

        const MH_STATUS enableSt = MH_EnableHook(target);
        if (enableSt != MH_OK) {
            BW_LOG_ERROR("RenderPass: MH_EnableHook(%s) failed: %d", label, static_cast<int>(enableSt));
            return false;
        }
        return true;
    };

    g_bridgeClient.Reset();

    if (!installOne(*missionAddr, reinterpret_cast<void*>(&HookedMissionRender), g_missionRenderTarget, g_origMissionRender, "CY2KMission::Render") ||
        !installOne(*bunkerAddr, reinterpret_cast<void*>(&HookedBunkerRender), g_bunkerRenderTarget, g_origBunkerRender, "CY2KBunker::Render") ||
        !installOne(*startAddr, reinterpret_cast<void*>(&HookedStartRender), g_startRenderTarget, g_origStartRender, "CY2KStart::Render") ||
        !installOne(*landscapeAddr, reinterpret_cast<void*>(&HookedLandscapeRender), g_landscapeRenderTarget, g_origLandscapeRender, "CLandscape::Render") ||
        !installOne(*shadowRttAddr, reinterpret_cast<void*>(&HookedStockShadowRttGen), g_stockShadowRttGenTarget, g_origStockShadowRttGen, "StockShadowRttGen") ||
        !installOne(*landscapePass2Addr, reinterpret_cast<void*>(&HookedLandscapeRenderPass2), g_landscapeRenderPass2Target, g_origLandscapeRenderPass2, "CLandscape::RenderPass2") ||
        !installOne(*guiRenderAddr, reinterpret_cast<void*>(&HookedGuiRender), g_guiRenderTarget, g_origGuiRender, "CY2KGUI::Render") ||
        !installOne(*missionSelectorAddr, reinterpret_cast<void*>(&HookedMissionSelectorRender), g_missionSelectorRenderTarget, g_origMissionSelectorRender, "MissionSelectorRender")) {
        UninstallRenderPassPatch();
        return false;
    }

    const Dx7BridgeDispatch initialBridge = g_bridgeClient.RefreshAndGet();
    BW_LOG_INFO(
        "RenderPass: active (Mission=0x%08X, Bunker=0x%08X, Start=0x%08X, Landscape=0x%08X, "
        "ShadowRtt=0x%08X, Pass2=0x%08X, Gui=0x%08X, Selector=0x%08X, bridge=%s).",
        static_cast<unsigned>(*missionAddr),
        static_cast<unsigned>(*bunkerAddr),
        static_cast<unsigned>(*startAddr),
        static_cast<unsigned>(*landscapeAddr),
        static_cast<unsigned>(*shadowRttAddr),
        static_cast<unsigned>(*landscapePass2Addr),
        static_cast<unsigned>(*guiRenderAddr),
        static_cast<unsigned>(*missionSelectorAddr),
        initialBridge.HasAnyExport() ? "detected" : "pending/inactive"
    );
    return true;
}

void UninstallRenderPassPatch() {
    if (!g_installed.exchange(false)) {
        return;
    }

    auto removeOne = [](void*& targetSlot, auto& origAtomic) {
        if (targetSlot) {
            MH_DisableHook(targetSlot);
            MH_RemoveHook(targetSlot);
            targetSlot = nullptr;
        }
        origAtomic.store(nullptr, std::memory_order_release);
    };

    removeOne(g_missionSelectorRenderTarget, g_origMissionSelectorRender);
    removeOne(g_guiRenderTarget, g_origGuiRender);
    removeOne(g_landscapeRenderPass2Target, g_origLandscapeRenderPass2);
    removeOne(g_stockShadowRttGenTarget, g_origStockShadowRttGen);
    removeOne(g_landscapeRenderTarget, g_origLandscapeRender);
    removeOne(g_startRenderTarget, g_origStartRender);
    removeOne(g_bunkerRenderTarget, g_origBunkerRender);
    removeOne(g_missionRenderTarget, g_origMissionRender);
    g_bridgeClient.Reset();
}

} // namespace bw
