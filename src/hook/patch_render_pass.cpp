#include "hook/patch_render_pass.h"

#include "common/bw_aob.h"
#include "common/bw_logger.h"
#include "common/bw_signatures.h"

#include <MinHook.h>

#include <atomic>

namespace bw {

namespace {

using RenderMethodFn = HRESULT(__thiscall*)(void* self);

HMODULE DefaultQueryDdrawModule() noexcept {
    return GetModuleHandleA("ddraw.dll");
}

std::atomic<bool> g_installed{false};

void* g_missionRenderTarget = nullptr;
void* g_bunkerRenderTarget = nullptr;
void* g_startRenderTarget = nullptr;
void* g_landscapeRenderTarget = nullptr;
void* g_stockShadowRttGenTarget = nullptr;

std::atomic<RenderMethodFn> g_origMissionRender{nullptr};
std::atomic<RenderMethodFn> g_origBunkerRender{nullptr};
std::atomic<RenderMethodFn> g_origStartRender{nullptr};
std::atomic<RenderMethodFn> g_origLandscapeRender{nullptr};
std::atomic<RenderMethodFn> g_origStockShadowRttGen{nullptr};

RenderPassBridgeClient g_bridgeClient;

HRESULT __fastcall HookedMissionRender(void* self, void* /*edx*/) {
    RenderMethodFn orig = g_origMissionRender.load(std::memory_order_acquire);
    if (!orig) {
        return E_FAIL;
    }
    ScopedSceneMode scope(g_bridgeClient, dx7_bridge::SceneMode::Mission);
    return orig(self);
}

HRESULT __fastcall HookedBunkerRender(void* self, void* /*edx*/) {
    RenderMethodFn orig = g_origBunkerRender.load(std::memory_order_acquire);
    if (!orig) {
        return E_FAIL;
    }
    ScopedSceneMode scope(g_bridgeClient, dx7_bridge::SceneMode::Bunker);
    return orig(self);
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

} // namespace

Dx7BridgeDispatch ResolveDx7BridgeExports(HMODULE ddrawModule) noexcept {
    Dx7BridgeDispatch dispatch{};
    if (!ddrawModule) {
        return dispatch;
    }
    dispatch.setSceneMode = reinterpret_cast<dx7_bridge::SetSceneModeFn>(
        GetProcAddress(ddrawModule, dx7_bridge::kExportSetSceneMode));
    dispatch.setPassTag = reinterpret_cast<dx7_bridge::SetPassTagFn>(
        GetProcAddress(ddrawModule, dx7_bridge::kExportSetPassTag));
    dispatch.shouldSkipStockShadowRtt = reinterpret_cast<dx7_bridge::ShouldSkipStockShadowRttFn>(
        GetProcAddress(ddrawModule, dx7_bridge::kExportShouldSkipStockShadowRtt));
    return dispatch;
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

Dx7BridgeDispatch RenderPassBridgeClient::RefreshAndGet() noexcept {
    HMODULE const cur = moduleQuery_();
    if (cur == nullptr) {
        if (cachedModule_.load(std::memory_order_acquire) != nullptr) {
            std::lock_guard<std::mutex> lock(resolveMutex_);
            if (cachedModule_.load(std::memory_order_relaxed) != nullptr) {
                fnSetSceneMode_.store(nullptr, std::memory_order_release);
                fnSetPassTag_.store(nullptr, std::memory_order_release);
                fnShouldSkipStockShadowRtt_.store(nullptr, std::memory_order_release);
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
            resolveCount_.fetch_add(1u, std::memory_order_relaxed);
            cachedModule_.store(cur, std::memory_order_release);
        }
    }

    return Dx7BridgeDispatch{
        fnSetSceneMode_.load(std::memory_order_acquire),
        fnSetPassTag_.load(std::memory_order_acquire),
        fnShouldSkipStockShadowRtt_.load(std::memory_order_acquire),
    };
}

void RenderPassBridgeClient::Reset() noexcept {
    std::lock_guard<std::mutex> lock(resolveMutex_);
    fnSetSceneMode_.store(nullptr, std::memory_order_release);
    fnSetPassTag_.store(nullptr, std::memory_order_release);
    fnShouldSkipStockShadowRtt_.store(nullptr, std::memory_order_release);
    cachedModule_.store(nullptr, std::memory_order_release);
    resolveCount_.store(0u, std::memory_order_release);
    currentSceneMode_.store(static_cast<uint32_t>(dx7_bridge::SceneMode::Unknown), std::memory_order_release);
    currentPassTag_.store(static_cast<uint32_t>(dx7_bridge::PassTag::Default), std::memory_order_release);
}

dx7_bridge::SceneMode RenderPassBridgeClient::PushSceneMode(dx7_bridge::SceneMode mode) noexcept {
    const uint32_t prevRaw =
        currentSceneMode_.exchange(static_cast<uint32_t>(mode), std::memory_order_acq_rel);
    const Dx7BridgeDispatch d = RefreshAndGet();
    if (d.setSceneMode) {
        d.setSceneMode(static_cast<uint32_t>(mode));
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

dx7_bridge::SceneMode RenderPassBridgeClient::CurrentSceneMode() const noexcept {
    return dx7_bridge::SanitizeSceneMode(currentSceneMode_.load(std::memory_order_acquire));
}

dx7_bridge::PassTag RenderPassBridgeClient::CurrentPassTag() const noexcept {
    return dx7_bridge::SanitizePassTag(currentPassTag_.load(std::memory_order_acquire));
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

    if (!missionAddr || !bunkerAddr || !startAddr || !landscapeAddr || !shadowRttAddr) {
        BW_LOG_WARN(
            "RenderPass: failed to resolve required signatures (MISSION=%d, BUNKER=%d, START=%d, LANDSCAPE=%d, SHADOW_RTT=%d).",
            missionAddr.has_value() ? 1 : 0,
            bunkerAddr.has_value() ? 1 : 0,
            startAddr.has_value() ? 1 : 0,
            landscapeAddr.has_value() ? 1 : 0,
            shadowRttAddr.has_value() ? 1 : 0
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
        !installOne(*shadowRttAddr, reinterpret_cast<void*>(&HookedStockShadowRttGen), g_stockShadowRttGenTarget, g_origStockShadowRttGen, "StockShadowRttGen")) {
        UninstallRenderPassPatch();
        return false;
    }

    const Dx7BridgeDispatch initialBridge = g_bridgeClient.RefreshAndGet();
    BW_LOG_INFO(
        "RenderPass: active (Mission=0x%08X, Bunker=0x%08X, Start=0x%08X, Landscape=0x%08X, ShadowRtt=0x%08X, bridge=%s).",
        static_cast<unsigned>(*missionAddr),
        static_cast<unsigned>(*bunkerAddr),
        static_cast<unsigned>(*startAddr),
        static_cast<unsigned>(*landscapeAddr),
        static_cast<unsigned>(*shadowRttAddr),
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

    removeOne(g_stockShadowRttGenTarget, g_origStockShadowRttGen);
    removeOne(g_landscapeRenderTarget, g_origLandscapeRender);
    removeOne(g_startRenderTarget, g_origStartRender);
    removeOne(g_bunkerRenderTarget, g_origBunkerRender);
    removeOne(g_missionRenderTarget, g_origMissionRender);
    g_bridgeClient.Reset();
}

} // namespace bw
