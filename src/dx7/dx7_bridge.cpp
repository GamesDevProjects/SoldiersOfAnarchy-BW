#include "dx7/dx7_bridge.h"

#include "dx7/dx7_config.h"

#include <atomic>

namespace bw::dx7 {

namespace {

std::atomic<uint32_t> g_sceneMode{static_cast<uint32_t>(dx7_bridge::SceneMode::Unknown)};
std::atomic<uint32_t> g_passTag{static_cast<uint32_t>(dx7_bridge::PassTag::Default)};
std::atomic<bool> g_csmReady{false};

std::atomic<bool> g_shadowConfigOverrideActive{false};
std::atomic<bool> g_shadowOverrideEnabled{false};
std::atomic<bool> g_shadowOverrideSkipStockShadowRtt{false};

} // namespace

void SetBridgeSceneMode(uint32_t mode) noexcept {
    const dx7_bridge::SceneMode sanitized = dx7_bridge::SanitizeSceneMode(mode);
    g_sceneMode.store(static_cast<uint32_t>(sanitized), std::memory_order_release);
}

dx7_bridge::SceneMode GetBridgeSceneMode() noexcept {
    return dx7_bridge::SanitizeSceneMode(g_sceneMode.load(std::memory_order_acquire));
}

void SetBridgePassTag(uint32_t tag) noexcept {
    const dx7_bridge::PassTag sanitized = dx7_bridge::SanitizePassTag(tag);
    g_passTag.store(static_cast<uint32_t>(sanitized), std::memory_order_release);
}

dx7_bridge::PassTag GetBridgePassTag() noexcept {
    return dx7_bridge::SanitizePassTag(g_passTag.load(std::memory_order_acquire));
}

void SetBridgeCsmReady(bool ready) noexcept {
    g_csmReady.store(ready, std::memory_order_release);
}

bool IsBridgeCsmReady() noexcept {
    return g_csmReady.load(std::memory_order_acquire);
}

bool IsBridgeCsmActive() {
    if (GetBridgeSceneMode() != dx7_bridge::SceneMode::Mission) {
        return false;
    }
    if (!IsBridgeCsmReady()) {
        return false;
    }

    if (g_shadowConfigOverrideActive.load(std::memory_order_acquire)) {
        return g_shadowOverrideEnabled.load(std::memory_order_acquire);
    }

    const Dx7Config cfg = GetDx7Config();
    return cfg.shadows.enabled;
}

bool ShouldSkipStockShadowRtt() {
    // Fast lock-free checks first so non-Mission or pre-CSM calls avoid touching config mutex.
    if (GetBridgeSceneMode() != dx7_bridge::SceneMode::Mission) {
        return false;
    }
    if (!IsBridgeCsmReady()) {
        return false;
    }

    if (g_shadowConfigOverrideActive.load(std::memory_order_acquire)) {
        return g_shadowOverrideEnabled.load(std::memory_order_acquire) &&
               g_shadowOverrideSkipStockShadowRtt.load(std::memory_order_acquire);
    }

    const Dx7Config cfg = GetDx7Config();
    return cfg.shadows.enabled && cfg.shadows.skipStockShadowRtt;
}

void ResetBridgeState() noexcept {
    g_sceneMode.store(static_cast<uint32_t>(dx7_bridge::SceneMode::Unknown), std::memory_order_release);
    g_passTag.store(static_cast<uint32_t>(dx7_bridge::PassTag::Default), std::memory_order_release);
    g_csmReady.store(false, std::memory_order_release);
    ClearBridgeShadowConfigOverrideForTest();
}

void SetBridgeShadowConfigOverrideForTest(bool shadowsEnabled, bool skipStockShadowRtt) noexcept {
    g_shadowOverrideEnabled.store(shadowsEnabled, std::memory_order_release);
    g_shadowOverrideSkipStockShadowRtt.store(skipStockShadowRtt, std::memory_order_release);
    g_shadowConfigOverrideActive.store(true, std::memory_order_release);
}

void ClearBridgeShadowConfigOverrideForTest() noexcept {
    g_shadowConfigOverrideActive.store(false, std::memory_order_release);
    g_shadowOverrideEnabled.store(false, std::memory_order_release);
    g_shadowOverrideSkipStockShadowRtt.store(false, std::memory_order_release);
}

} // namespace bw::dx7
