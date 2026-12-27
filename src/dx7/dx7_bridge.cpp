#include "dx7/dx7_bridge.h"

#include "dx7/dx7_config.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <mutex>

namespace bw::dx7 {

namespace {

std::atomic<uint32_t> g_sceneMode{static_cast<uint32_t>(dx7_bridge::SceneMode::Unknown)};
std::atomic<uint32_t> g_passTag{static_cast<uint32_t>(dx7_bridge::PassTag::Default)};
std::atomic<bool> g_csmReady{false};

std::atomic<bool> g_shadowConfigOverrideActive{false};
std::atomic<bool> g_shadowOverrideEnabled{false};
std::atomic<bool> g_shadowOverrideSkipStockShadowRtt{false};

std::atomic<bool> g_worldGeometryEndMarked{false};
std::atomic<bool> g_worldEndMarked{false};
std::atomic<uint64_t> g_worldGeometryEndCount{0u};
std::atomic<uint64_t> g_worldEndCount{0u};

std::mutex g_stage4DataMutex;
std::vector<BwDx7DynamicLight> g_submittedLights;
std::vector<BwDx7LootMarker> g_submittedLootMarkers;

std::mutex g_boundaryCbMutex;
BridgeBoundaryCallback g_boundaryCb = nullptr;
void* g_boundaryCbUserData = nullptr;

bool IsFiniteVec3(const float v[3]) noexcept {
    return std::isfinite(v[0]) && std::isfinite(v[1]) && std::isfinite(v[2]);
}

void NotifyBoundaryCallback(BridgeBoundaryEvent evt) noexcept {
    BridgeBoundaryCallback cb = nullptr;
    void* userData = nullptr;
    {
        std::lock_guard<std::mutex> lock(g_boundaryCbMutex);
        cb = g_boundaryCb;
        userData = g_boundaryCbUserData;
    }
    if (cb) {
        cb(evt, userData);
    }
}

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

void BeginBridgeFrame() noexcept {
    g_worldGeometryEndMarked.store(false, std::memory_order_release);
    g_worldEndMarked.store(false, std::memory_order_release);
    std::lock_guard<std::mutex> lock(g_stage4DataMutex);
    g_submittedLights.clear();
    g_submittedLootMarkers.clear();
}

void MarkBridgeWorldGeometryEnd() noexcept {
    g_worldGeometryEndMarked.store(true, std::memory_order_release);
    g_worldGeometryEndCount.fetch_add(1u, std::memory_order_relaxed);
    NotifyBoundaryCallback(BridgeBoundaryEvent::WorldGeometryEnd);
}

void MarkBridgeWorldEnd() noexcept {
    g_worldEndMarked.store(true, std::memory_order_release);
    g_worldEndCount.fetch_add(1u, std::memory_order_relaxed);
    NotifyBoundaryCallback(BridgeBoundaryEvent::WorldEnd);
}

void SubmitBridgeLight(const BwDx7DynamicLight* light) noexcept {
    if (!light) {
        return;
    }
    if (light->type != dx7_bridge::kDynamicLightTypePoint &&
        light->type != dx7_bridge::kDynamicLightTypeSpot) {
        return;
    }
    if (!IsFiniteVec3(light->pos) ||
        !IsFiniteVec3(light->color) ||
        !std::isfinite(light->radius) ||
        light->radius <= 0.0f ||
        !std::isfinite(light->intensity) ||
        light->intensity <= 0.0f) {
        return;
    }

    BwDx7DynamicLight sanitized = *light;
    if (sanitized.type == dx7_bridge::kDynamicLightTypeSpot) {
        if (!IsFiniteVec3(sanitized.dir) || !std::isfinite(sanitized.coneCos)) {
            return;
        }
        const float lenSq =
            sanitized.dir[0] * sanitized.dir[0] +
            sanitized.dir[1] * sanitized.dir[1] +
            sanitized.dir[2] * sanitized.dir[2];
        if (!std::isfinite(lenSq) || lenSq <= 1.0e-8f) {
            return;
        }
        const float invLen = 1.0f / std::sqrt(lenSq);
        sanitized.dir[0] *= invLen;
        sanitized.dir[1] *= invLen;
        sanitized.dir[2] *= invLen;
        sanitized.coneCos = std::clamp(sanitized.coneCos, -1.0f, 1.0f);
    }

    std::lock_guard<std::mutex> lock(g_stage4DataMutex);
    if (g_submittedLights.size() >= dx7_bridge::kMaxSubmittedDynamicLights) {
        return;
    }
    g_submittedLights.push_back(sanitized);
}

void SubmitBridgeLootMarkers(const BwDx7LootMarker* markers, uint32_t count) noexcept {
    std::lock_guard<std::mutex> lock(g_stage4DataMutex);
    g_submittedLootMarkers.clear();
    if (!markers || count == 0u) {
        return;
    }

    const uint32_t capped = std::min(count, dx7_bridge::kMaxSubmittedLootMarkers);
    g_submittedLootMarkers.reserve(capped);
    for (uint32_t i = 0u; i < capped; ++i) {
        const BwDx7LootMarker& m = markers[i];
        if (!IsFiniteVec3(m.pos)) {
            continue;
        }
        if (m.kind != dx7_bridge::kLootMarkerKindItem &&
            m.kind != dx7_bridge::kLootMarkerKindCrate) {
            continue;
        }
        g_submittedLootMarkers.push_back(m);
    }
}

BridgeFrameMarkers GetBridgeFrameMarkers() noexcept {
    BridgeFrameMarkers out{};
    out.worldGeometryEndMarked = g_worldGeometryEndMarked.load(std::memory_order_acquire);
    out.worldEndMarked = g_worldEndMarked.load(std::memory_order_acquire);
    out.worldGeometryEndCount = g_worldGeometryEndCount.load(std::memory_order_acquire);
    out.worldEndCount = g_worldEndCount.load(std::memory_order_acquire);
    return out;
}

std::vector<BwDx7DynamicLight> CopyBridgeSubmittedLights() {
    std::lock_guard<std::mutex> lock(g_stage4DataMutex);
    return g_submittedLights;
}

std::vector<BwDx7LootMarker> CopyBridgeSubmittedLootMarkers() {
    std::lock_guard<std::mutex> lock(g_stage4DataMutex);
    return g_submittedLootMarkers;
}

void SetBridgeBoundaryCallback(BridgeBoundaryCallback cb, void* userData) noexcept {
    std::lock_guard<std::mutex> lock(g_boundaryCbMutex);
    g_boundaryCb = cb;
    g_boundaryCbUserData = userData;
}

void ClearBridgeBoundaryCallback(void* expectedUserData) noexcept {
    std::lock_guard<std::mutex> lock(g_boundaryCbMutex);
    if (expectedUserData == nullptr || g_boundaryCbUserData == expectedUserData) {
        g_boundaryCb = nullptr;
        g_boundaryCbUserData = nullptr;
    }
}

void ResetBridgeState() noexcept {
    g_sceneMode.store(static_cast<uint32_t>(dx7_bridge::SceneMode::Unknown), std::memory_order_release);
    g_passTag.store(static_cast<uint32_t>(dx7_bridge::PassTag::Default), std::memory_order_release);
    g_csmReady.store(false, std::memory_order_release);
    g_worldGeometryEndMarked.store(false, std::memory_order_release);
    g_worldEndMarked.store(false, std::memory_order_release);
    g_worldGeometryEndCount.store(0u, std::memory_order_release);
    g_worldEndCount.store(0u, std::memory_order_release);
    {
        std::lock_guard<std::mutex> lock(g_stage4DataMutex);
        g_submittedLights.clear();
        g_submittedLootMarkers.clear();
    }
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
