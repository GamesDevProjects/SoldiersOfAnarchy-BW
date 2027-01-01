#include "hook/patch_dynamic_lights.h"

#include "common/bw_aob.h"
#include "common/bw_logger.h"
#include "common/bw_signatures.h"
#include "hook/bw_runtime.h"
#include "hook/patch_render_pass.h"
#include "hook/patch_vfx_bridge.h"

#include <MinHook.h>
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace bw {

namespace {

using RenderFlagMethodFn = HRESULT(__thiscall*)(void* self, uint32_t flag);
using LoadMethodFn = HRESULT(__thiscall*)(void* self, void* file);
using RenderVoidMethodFn = HRESULT(__thiscall*)(void* self);
using VoidMethodFn = void(__thiscall*)(void* self);
using TransformPointVfuncFn = void(__thiscall*)(void* node, float* pt);

constexpr size_t kNodeParentOffset = 0x34u;
constexpr size_t kNodeVfuncTransformPointSlot = 0x58u / sizeof(void*);
constexpr int kMaxHierarchyDepth = 64;

constexpr size_t kLight27VertexBaseOffset = 0x48u;
constexpr size_t kLight27DiffuseOffset = 0x54u;
constexpr size_t kLight27SpotSizeOffset = 0xB0u;
constexpr size_t kLight27VertexStride = 0x18u;

constexpr size_t kLight29DiffuseOffset = 0x54u;
constexpr size_t kLight29EffectSizeOffset = 0xA8u;

constexpr size_t kParticleWrapperSystemOffset = 0x48u;
constexpr size_t kParticleSysArrayPtrOffset = 0x0Cu;
constexpr size_t kParticleSysCountOffset = 0x24u;
constexpr size_t kParticleStride = 0x54u;
constexpr uint32_t kMaxSaneParticleCount = 4096u;
constexpr uint32_t kMaxParticleSamples = 32u;

constexpr size_t kFxCurTimeOffset = 0x38u;
constexpr size_t kFxStartTimeOffset = 0x3Cu;
constexpr size_t kFxEndTimeOffset = 0x40u;
constexpr size_t kFxQuadVertexBaseOffset = 0x50u;
constexpr size_t kFxQuadVertexStride = 0x18u;
constexpr size_t kFireShapeScaleOffset = 0xD8u;

constexpr size_t kWeaponFlashVecBeginOffset = 0xE8u;
constexpr size_t kWeaponFlashVecEndOffset = 0xECu;
constexpr size_t kWeaponFlashEntryChildOffset = 0x04u;
constexpr size_t kMaxWeaponFlashEntries = 64u;
constexpr uint64_t kWeaponFlashTtlMs = 110u;

constexpr size_t kMaxCachedLight27Colors = 1024u;
constexpr size_t kMaxTrackedWeaponFlashes = 64u;

struct ActiveWeaponFlash {
    uint32_t sourceId = 0u;
    float pos[3]{};
    uint64_t expireMs = 0u;
};

std::atomic<bool> g_installed{false};
std::atomic<uintptr_t> g_moduleBase{0u};
std::atomic<uintptr_t> g_playerLibrarySlotAddr{0u};

void* g_light27RenderTarget = nullptr;
void* g_light27LoadTarget = nullptr;
void* g_light29RenderTarget = nullptr;
void* g_particleWrapperTarget = nullptr;
void* g_fireShape01Target = nullptr;
void* g_ex01Target = nullptr;
void* g_weaponFlashTarget = nullptr;

std::atomic<RenderFlagMethodFn> g_origLight27Render{nullptr};
std::atomic<LoadMethodFn> g_origLight27Load{nullptr};
std::atomic<RenderFlagMethodFn> g_origLight29Render{nullptr};
std::atomic<RenderVoidMethodFn> g_origParticleWrapper{nullptr};
std::atomic<RenderVoidMethodFn> g_origFireShape01{nullptr};
std::atomic<RenderVoidMethodFn> g_origEx01{nullptr};
std::atomic<VoidMethodFn> g_origWeaponFlash{nullptr};

std::mutex g_cacheMutex;
std::unordered_map<const void*, uint32_t> g_light27ColorCache;
std::unordered_map<const void*, ActiveWeaponFlash> g_activeWeaponFlashes;

bool IsFinite3(const float v[3]) noexcept {
    return std::isfinite(v[0]) && std::isfinite(v[1]) && std::isfinite(v[2]);
}

bool IsDynamicLightsSceneActive() noexcept {
    const dx7_bridge::SceneMode mode = GetRenderPassBridgeClient().CurrentSceneMode();
    return mode == dx7_bridge::SceneMode::Mission ||
           mode == dx7_bridge::SceneMode::Bunker;
}

float ComputeDeterministicFlicker(uint32_t tickMs, const void* fxPtr, float amplitude) noexcept {
    const uint32_t hash = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(fxPtr) * 2654435761u);
    const float phase = static_cast<float>(tickMs) * 0.017f + static_cast<float>(hash & 0xFFu) * 0.05f;
    const float wave = 0.65f * std::sin(phase) + 0.35f * std::sin(phase * 2.37f + 1.1f);
    return std::clamp(1.0f + wave * amplitude, 0.65f, 1.35f);
}

void UnpackRgb24Normalized(
    uint32_t rawRgb,
    float defaultR,
    float defaultG,
    float defaultB,
    float outRgb[3]
) noexcept {
    const uint32_t r8 = (rawRgb >> 16) & 0xFFu;
    const uint32_t g8 = (rawRgb >> 8) & 0xFFu;
    const uint32_t b8 = rawRgb & 0xFFu;

    // Neutral retail default (0x808080) or near-black uses a natural warm tungsten tint.
    const bool isNeutralGray = (r8 == g8 && g8 == b8 && (r8 == 0x80u || r8 < 0x18u));
    if (isNeutralGray) {
        outRgb[0] = defaultR;
        outRgb[1] = defaultG;
        outRgb[2] = defaultB;
        return;
    }

    float r = static_cast<float>(r8) / 255.0f;
    float g = static_cast<float>(g8) / 255.0f;
    float b = static_cast<float>(b8) / 255.0f;
    const float peak = std::max({r, g, b});
    if (peak > 1.0e-4f) {
        const float inv = 1.0f / peak;
        outRgb[0] = std::clamp(r * inv, 0.0f, 1.0f);
        outRgb[1] = std::clamp(g * inv, 0.0f, 1.0f);
        outRgb[2] = std::clamp(b * inv, 0.0f, 1.0f);
    } else {
        outRgb[0] = defaultR;
        outRgb[1] = defaultG;
        outRgb[2] = defaultB;
    }
}

struct RawParticleSystemLightData {
    uint32_t count = 0u;
    uint32_t validSamples = 0u;
    float centroid[3]{};
    float spread = 0.0f;
    float avgRemain = 0.0f;
};

struct RawQuadFxLightSnapshot {
    uint32_t curTime = 0u;
    uint32_t startTime = 0u;
    uint32_t endTime = 0u;
    float scale = 0.0f;
    float center[3]{};
    float halfDiag = 0.0f;
};

bool ReadQuadWorldCenterAndHalfDiag(
    const uint8_t* fxBytes,
    size_t baseOffset,
    size_t stride,
    float outCenter[3],
    float& outHalfDiag
) noexcept {
    float sum[3] = {0.0f, 0.0f, 0.0f};
    float v0[3]{};
    float v2[3]{};
    for (size_t i = 0u; i < 4u; ++i) {
        float v[3]{};
        std::memcpy(v, fxBytes + baseOffset + i * stride, sizeof(v));
        if (!IsFinite3(v)) {
            return false;
        }
        sum[0] += v[0];
        sum[1] += v[1];
        sum[2] += v[2];
        if (i == 0u) std::memcpy(v0, v, sizeof(v));
        if (i == 2u) std::memcpy(v2, v, sizeof(v));
    }
    outCenter[0] = sum[0] * 0.25f;
    outCenter[1] = sum[1] * 0.25f;
    outCenter[2] = sum[2] * 0.25f;
    const float dx = v2[0] - v0[0];
    const float dy = v2[1] - v0[1];
    const float dz = v2[2] - v0[2];
    outHalfDiag = 0.5f * std::sqrt(dx * dx + dy * dy + dz * dz);
    return std::isfinite(outHalfDiag);
}

bool SafeTransformPointHierarchySeh(const void* startNode, float pt[3]) noexcept {
    if (!startNode || !pt) {
        return false;
    }
    __try {
        const void* cur = startNode;
        for (int depth = 0; cur != nullptr && depth < kMaxHierarchyDepth; ++depth) {
            const auto* const* vtable = *reinterpret_cast<const void* const* const*>(cur);
            if (!vtable) {
                return false;
            }
            const void* fnPtr = vtable[kNodeVfuncTransformPointSlot];
            if (!fnPtr) {
                return false;
            }
            auto fn = reinterpret_cast<TransformPointVfuncFn>(const_cast<void*>(fnPtr));
            fn(const_cast<void*>(cur), pt);
            cur = *reinterpret_cast<const void* const*>(
                static_cast<const uint8_t*>(cur) + kNodeParentOffset
            );
        }
        return (cur == nullptr) && IsFinite3(pt);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool TransformPointHierarchy(const void* startNode, float pt[3]) noexcept {
    if (!startNode || !pt) {
        return false;
    }
    float tmp[3] = {pt[0], pt[1], pt[2]};
    if (!SafeTransformPointHierarchySeh(startNode, tmp)) {
        return false;
    }
    std::memcpy(pt, tmp, sizeof(tmp));
    return true;
}

bool SafeReadVtableAddrSeh(const void* obj, uintptr_t& outVtableAddr) noexcept {
    outVtableAddr = 0u;
    if (!obj) {
        return false;
    }
    __try {
        outVtableAddr = reinterpret_cast<uintptr_t>(*reinterpret_cast<const void* const*>(obj));
        return outVtableAddr != 0u;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        outVtableAddr = 0u;
        return false;
    }
}

bool SafeReadLight27DiffuseSeh(const void* self, uint32_t& outRawRgb) noexcept {
    outRawRgb = 0x00808080u;
    if (!self) {
        return false;
    }
    __try {
        std::memcpy(&outRawRgb, static_cast<const uint8_t*>(self) + kLight27DiffuseOffset, sizeof(outRawRgb));
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void SafeClearLight27AlphaSeh(void* self) noexcept {
    if (!self) {
        return;
    }
    __try {
        uint8_t* diffusePtr = static_cast<uint8_t*>(self) + kLight27DiffuseOffset;
        uint32_t preColor = 0u;
        std::memcpy(&preColor, diffusePtr, sizeof(preColor));
        preColor &= 0x00FFFFFFu;
        std::memcpy(diffusePtr, &preColor, sizeof(preColor));
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

bool SafeReadLight27PostRenderSeh(
    const void* self,
    uint32_t& outRenderedDiffuse,
    float& outSpotSize,
    float outGroundCenter[3],
    float& outGroundHalfDiag
) noexcept {
    if (!self || !outGroundCenter) {
        return false;
    }
    __try {
        const auto* fxBytes = static_cast<const uint8_t*>(self);
        std::memcpy(&outRenderedDiffuse, fxBytes + kLight27DiffuseOffset, sizeof(outRenderedDiffuse));
        if (((outRenderedDiffuse >> 24u) & 0xFFu) != 0xFFu) {
            return false;
        }
        std::memcpy(&outSpotSize, fxBytes + kLight27SpotSizeOffset, sizeof(outSpotSize));
        return ReadQuadWorldCenterAndHalfDiag(
            fxBytes, kLight27VertexBaseOffset, kLight27VertexStride, outGroundCenter, outGroundHalfDiag
        );
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool SafeReadLight29FieldsSeh(const void* self, float& outEffectSize, uint32_t& outRawColorRgb) noexcept {
    if (!self) {
        return false;
    }
    __try {
        const auto* fxBytes = static_cast<const uint8_t*>(self);
        std::memcpy(&outEffectSize, fxBytes + kLight29EffectSizeOffset, sizeof(outEffectSize));
        std::memcpy(&outRawColorRgb, fxBytes + kLight29DiffuseOffset, sizeof(outRawColorRgb));
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool SafeReadQuadFxLightSnapshotSeh(
    const void* fxPtr,
    bool readScale,
    RawQuadFxLightSnapshot& out
) noexcept {
    std::memset(&out, 0, sizeof(out));
    if (!fxPtr) {
        return false;
    }
    __try {
        const auto* fxBytes = static_cast<const uint8_t*>(fxPtr);
        std::memcpy(&out.curTime, fxBytes + kFxCurTimeOffset, sizeof(out.curTime));
        std::memcpy(&out.startTime, fxBytes + kFxStartTimeOffset, sizeof(out.startTime));
        std::memcpy(&out.endTime, fxBytes + kFxEndTimeOffset, sizeof(out.endTime));
        if (readScale) {
            std::memcpy(&out.scale, fxBytes + kFireShapeScaleOffset, sizeof(out.scale));
        }
        return ReadQuadWorldCenterAndHalfDiag(
            fxBytes, kFxQuadVertexBaseOffset, kFxQuadVertexStride, out.center, out.halfDiag
        );
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        std::memset(&out, 0, sizeof(out));
        return false;
    }
}

bool SafeReadParticleSystemLightDataSeh(
    const void* particleSystemPtr,
    RawParticleSystemLightData& out
) noexcept {
    std::memset(&out, 0, sizeof(out));
    if (!particleSystemPtr) {
        return false;
    }
    __try {
        const auto* ps = static_cast<const uint8_t*>(particleSystemPtr);
        const uint8_t* particles = nullptr;
        uint32_t count = 0u;
        std::memcpy(&particles, ps + kParticleSysArrayPtrOffset, sizeof(particles));
        std::memcpy(&count, ps + kParticleSysCountOffset, sizeof(count));

        if (!particles || count == 0u || count > kMaxSaneParticleCount) {
            return false;
        }

        const uint32_t step = (count + kMaxParticleSamples - 1u) / kMaxParticleSamples;
        const uint32_t safeStep = (step > 0u) ? step : 1u;
        float sumPos[3] = {0.0f, 0.0f, 0.0f};
        float minPos[3] = {1.0e30f, 1.0e30f, 1.0e30f};
        float maxPos[3] = {-1.0e30f, -1.0e30f, -1.0e30f};
        float lifeSum = 0.0f;
        uint32_t validSamples = 0u;

        for (uint32_t i = 0u; i < count; i += safeStep) {
            const uint8_t* p = particles + static_cast<size_t>(i) * kParticleStride;
            float p0[3]{}, p1[3]{}, p3[3]{}, p2[3]{};
            uint32_t age = 0u;
            uint32_t life = 0u;
            std::memcpy(p0, p + 0x00u, sizeof(p0));
            std::memcpy(p1, p + 0x0Cu, sizeof(p1));
            std::memcpy(p3, p + 0x18u, sizeof(p3));
            std::memcpy(p2, p + 0x24u, sizeof(p2));
            std::memcpy(&age, p + 0x30u, sizeof(age));
            std::memcpy(&life, p + 0x34u, sizeof(life));

            if (!IsFinite3(p0) || !IsFinite3(p1) || !IsFinite3(p2) || !IsFinite3(p3)) {
                continue;
            }
            float t = 0.0f;
            if (life > 0u) {
                t = static_cast<float>(age) / static_cast<float>(life);
                if (t < 0.0f) t = 0.0f;
                if (t > 1.0f) t = 1.0f;
            }
            const float u = 1.0f - t;
            const float w0 = u * u * u;
            const float w1 = 3.0f * u * u * t;
            const float w2 = 3.0f * u * t * t;
            const float w3 = t * t * t;

            const float pos[3]{
                w0 * p0[0] + w1 * p1[0] + w2 * p2[0] + w3 * p3[0],
                w0 * p0[1] + w1 * p1[1] + w2 * p2[1] + w3 * p3[1],
                w0 * p0[2] + w1 * p1[2] + w2 * p2[2] + w3 * p3[2],
            };
            if (!IsFinite3(pos)) {
                continue;
            }

            sumPos[0] += pos[0];
            sumPos[1] += pos[1];
            sumPos[2] += pos[2];
            for (int a = 0; a < 3; ++a) {
                if (pos[a] < minPos[a]) minPos[a] = pos[a];
                if (pos[a] > maxPos[a]) maxPos[a] = pos[a];
            }
            lifeSum += (1.0f - t);
            ++validSamples;
        }

        if (validSamples == 0u) {
            return false;
        }

        const float invSamples = 1.0f / static_cast<float>(validSamples);
        const float cx = sumPos[0] * invSamples;
        const float cy = sumPos[1] * invSamples;
        const float cz = sumPos[2] * invSamples;
        const float ex = maxPos[0] - minPos[0];
        const float ey = maxPos[1] - minPos[1];
        const float ez = maxPos[2] - minPos[2];
        const float spread = 0.5f * std::sqrt(ex * ex + ey * ey + ez * ez);
        float avgRemain = lifeSum * invSamples;
        if (!std::isfinite(cx) || !std::isfinite(cy) || !std::isfinite(cz) ||
            !std::isfinite(spread) || !std::isfinite(avgRemain)) {
            return false;
        }
        if (avgRemain < 0.15f) avgRemain = 0.15f;
        if (avgRemain > 1.0f) avgRemain = 1.0f;

        out.count = count;
        out.validSamples = validSamples;
        out.centroid[0] = cx;
        out.centroid[1] = cy;
        out.centroid[2] = cz;
        out.spread = spread;
        out.avgRemain = avgRemain;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        std::memset(&out, 0, sizeof(out));
        return false;
    }
}

bool SafeExtractWeaponFlashActivePositionSeh(const void* weaponPtr, float outWorldPos[3]) noexcept {
    if (!weaponPtr || !outWorldPos) {
        return false;
    }
    __try {
        const auto* wBytes = static_cast<const uint8_t*>(weaponPtr);
        const uint8_t* beginPtr = nullptr;
        const uint8_t* endPtr = nullptr;
        std::memcpy(&beginPtr, wBytes + kWeaponFlashVecBeginOffset, sizeof(beginPtr));
        std::memcpy(&endPtr, wBytes + kWeaponFlashVecEndOffset, sizeof(endPtr));

        if (!beginPtr || !endPtr || endPtr <= beginPtr) {
            return false;
        }
        const uintptr_t beginAddr = reinterpret_cast<uintptr_t>(beginPtr);
        if ((beginAddr % sizeof(void*)) != 0u) {
            return false;
        }
        const uintptr_t byteSpan = static_cast<uintptr_t>(endPtr - beginPtr);
        if ((byteSpan % sizeof(void*)) != 0u) {
            return false;
        }
        const size_t count = byteSpan / sizeof(void*);
        if (count == 0u || count > kMaxWeaponFlashEntries) {
            return false;
        }

        const auto* entries = reinterpret_cast<const void* const*>(beginPtr);
        float sumPos[3] = {0.0f, 0.0f, 0.0f};
        uint32_t attachedCount = 0u;

        for (size_t i = 0u; i < count; ++i) {
            const void* entry = entries[i];
            if (!entry) {
                continue;
            }
            const void* childNode = *reinterpret_cast<const void* const*>(
                static_cast<const uint8_t*>(entry) + kWeaponFlashEntryChildOffset
            );
            if (!childNode) {
                continue;
            }
            // Retail 0x5E4B70 calls childNode->vfunc(+0x48) (0x62A460: returns [childNode+0x34] parent).
            // Non-null parent means the muzzle flash node is currently attached and visible.
            const void* parentNode = *reinterpret_cast<const void* const*>(
                static_cast<const uint8_t*>(childNode) + kNodeParentOffset
            );
            if (!parentNode) {
                continue;
            }
            float pt[3] = {0.0f, 0.0f, 0.0f};
            if (!SafeTransformPointHierarchySeh(childNode, pt)) {
                continue;
            }
            sumPos[0] += pt[0];
            sumPos[1] += pt[1];
            sumPos[2] += pt[2];
            ++attachedCount;
        }

        if (attachedCount == 0u) {
            return false;
        }
        const float inv = 1.0f / static_cast<float>(attachedCount);
        const float res[3] = {
            sumPos[0] * inv,
            sumPos[1] * inv,
            sumPos[2] * inv,
        };
        if (!IsFinite3(res)) {
            return false;
        }
        std::memcpy(outWorldPos, res, sizeof(res));
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool SafeIsWeaponFlashOwnerVisibleFromSlotSeh(
    const void* weaponPtr,
    uintptr_t playerLibSlotAddr
) noexcept {
    if (!weaponPtr || playerLibSlotAddr == 0u) {
        return false;
    }
    __try {
        const void* const playerLibrary = *reinterpret_cast<const void* const*>(playerLibSlotAddr);
        if (!playerLibrary) {
            return false;
        }
        return IsWeaponOwnerVisibleToPlayer(weaponPtr, playerLibrary);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void EmitPendingWeaponFlashesForFrame() noexcept {
    if (!IsDynamicLightsSceneActive()) {
        return;
    }
    const uint64_t nowMs = GetTickCount64();
    std::vector<BwDx7DynamicLight> toSubmit;
    {
        std::lock_guard<std::mutex> lock(g_cacheMutex);
        if (g_activeWeaponFlashes.empty()) {
            return;
        }
        toSubmit.reserve(g_activeWeaponFlashes.size());
        for (auto it = g_activeWeaponFlashes.begin(); it != g_activeWeaponFlashes.end();) {
            if (nowMs >= it->second.expireMs) {
                it = g_activeWeaponFlashes.erase(it);
                continue;
            }
            if (WasWeaponFlashHandledByVfx(it->first, nowMs)) {
                ++it;
                continue;
            }
            BwDx7DynamicLight light{};
            if (BuildWeaponFlashDynamicLight(it->first, it->second.pos, light)) {
                light.sourceId = it->second.sourceId;
                toSubmit.push_back(light);
            }
            ++it;
        }
    }

    RenderPassBridgeClient& client = GetRenderPassBridgeClient();
    for (const BwDx7DynamicLight& light : toSubmit) {
        client.SubmitLight(&light);
    }
}

void OnMissionLifecycleChange(void* previousMission, void* currentMission) {
    if (previousMission != currentMission) {
        ClearDynamicLightsRuntimeCaches();
    }
}

HRESULT __fastcall HookedLight27Load(void* self, void* /*edx*/, void* file) {
    LoadMethodFn orig = g_origLight27Load.load(std::memory_order_acquire);
    if (!orig) {
        return E_FAIL;
    }
    const HRESULT hr = orig(self, file);
    uint32_t rawRgb = 0x00808080u;
    if (SUCCEEDED(hr) && self != nullptr && SafeReadLight27DiffuseSeh(self, rawRgb)) {
        std::lock_guard<std::mutex> lock(g_cacheMutex);
        if (g_light27ColorCache.size() >= kMaxCachedLight27Colors) {
            g_light27ColorCache.clear();
        }
        g_light27ColorCache[self] = rawRgb & 0x00FFFFFFu;
    }
    return hr;
}

HRESULT __fastcall HookedLight27Render(void* self, void* /*edx*/, uint32_t flag) {
    RenderFlagMethodFn orig = g_origLight27Render.load(std::memory_order_acquire);
    if (!orig) {
        return E_FAIL;
    }
    // Clear alpha byte of [self + 0x54] pre-call: retail writes 0xFFgggggg only when it actively
    // renders, and early-returns without touching +0x54 when above the >11m ground cutoff.
    SafeClearLight27AlphaSeh(self);

    const HRESULT hr = orig(self, flag);
    if (!SUCCEEDED(hr) || !self || !IsDynamicLightsSceneActive()) {
        return hr;
    }

    uint32_t renderedDiffuse = 0u;
    float spotSize = 0.0f;
    float groundCenter[3]{};
    float groundHalfDiag = 0.0f;
    if (!SafeReadLight27PostRenderSeh(self, renderedDiffuse, spotSize, groundCenter, groundHalfDiag)) {
        return hr;
    }

    float p[3] = {0.0f, 0.0f, 0.0f};
    float q[3] = {0.0f, 1.0f, 0.0f};
    if (!TransformPointHierarchy(self, p) || !TransformPointHierarchy(self, q)) {
        return hr;
    }

    Light27HarvestInput in{};
    in.fxPtr = self;
    std::memcpy(in.pos, p, sizeof(p));
    in.dir[0] = q[0] - p[0];
    in.dir[1] = q[1] - p[1];
    in.dir[2] = q[2] - p[2];
    in.groundCenter[0] = groundCenter[0];
    in.groundCenter[1] = groundCenter[1];
    in.groundHalfExtent = groundHalfDiag;
    in.spotSize = spotSize;
    in.renderedDiffuse = renderedDiffuse;
    {
        std::lock_guard<std::mutex> lock(g_cacheMutex);
        const auto it = g_light27ColorCache.find(self);
        if (it != g_light27ColorCache.end()) {
            in.cachedDescriptorRgb = it->second;
            in.hasCachedDescriptorRgb = true;
        }
    }

    BwDx7DynamicLight light{};
    if (BuildLight27DynamicLight(in, light)) {
        GetRenderPassBridgeClient().SubmitLight(&light);
    }
    return hr;
}

HRESULT __fastcall HookedLight29Render(void* self, void* /*edx*/, uint32_t flag) {
    RenderFlagMethodFn orig = g_origLight29Render.load(std::memory_order_acquire);
    if (!orig) {
        return E_FAIL;
    }
    const HRESULT hr = orig(self, flag);
    if (!SUCCEEDED(hr) || !self || !IsDynamicLightsSceneActive()) {
        return hr;
    }

    float p[3] = {0.0f, 0.0f, 0.0f};
    if (!TransformPointHierarchy(self, p)) {
        return hr;
    }

    Light29HarvestInput in{};
    in.fxPtr = self;
    std::memcpy(in.pos, p, sizeof(p));
    if (!SafeReadLight29FieldsSeh(self, in.effectSize, in.rawColorRgb)) {
        return hr;
    }

    BwDx7DynamicLight light{};
    if (BuildLight29DynamicLight(in, light)) {
        GetRenderPassBridgeClient().SubmitLight(&light);
    }
    return hr;
}

HRESULT __fastcall HookedParticleWrapperRender(void* self, void* /*edx*/) {
    RenderVoidMethodFn orig = g_origParticleWrapper.load(std::memory_order_acquire);
    if (!orig) {
        return E_FAIL;
    }

    const uintptr_t base = g_moduleBase.load(std::memory_order_acquire);
    const bool handledByVfx = (self != nullptr) && TrySubmitParticleWrapperVfx(self, base);
    HRESULT hr = E_FAIL;
    if (handledByVfx) {
        ScopedVfxVanillaTag vfxTag(GetRenderPassBridgeClient(), true);
        hr = orig(self);
    } else {
        hr = orig(self);
    }

    if (handledByVfx || !SUCCEEDED(hr) || !self || !IsDynamicLightsSceneActive()) {
        return hr;
    }

    uintptr_t vtableAddr = 0u;
    if (!SafeReadVtableAddrSeh(self, vtableAddr) || vtableAddr <= base) {
        return hr;
    }

    const uint32_t vtableRva = static_cast<uint32_t>(vtableAddr - base);
    const ParticleLightKind kind = ClassifyParticleVtableRva(vtableRva);
    if (kind == ParticleLightKind::None) {
        return hr;
    }

    const void* particleSys = static_cast<const uint8_t*>(self) + kParticleWrapperSystemOffset;
    BwDx7DynamicLight light{};
    if (BuildParticleSystemDynamicLight(kind, self, particleSys, GetTickCount(), light)) {
        GetRenderPassBridgeClient().SubmitLight(&light);
    }
    return hr;
}

HRESULT __fastcall HookedFireShape01Render(void* self, void* /*edx*/) {
    RenderVoidMethodFn orig = g_origFireShape01.load(std::memory_order_acquire);
    if (!orig) {
        return E_FAIL;
    }

    const bool handledByVfx = (self != nullptr) && TrySubmitFireShape01Vfx(self);
    HRESULT hr = E_FAIL;
    if (handledByVfx) {
        ScopedVfxVanillaTag vfxTag(GetRenderPassBridgeClient(), true);
        hr = orig(self);
    } else {
        hr = orig(self);
    }

    if (handledByVfx || !SUCCEEDED(hr) || !self || !IsDynamicLightsSceneActive()) {
        return hr;
    }

    BwDx7DynamicLight light{};
    if (BuildFireShape01DynamicLight(self, GetTickCount(), light)) {
        GetRenderPassBridgeClient().SubmitLight(&light);
    }
    return hr;
}

HRESULT __fastcall HookedEx01Render(void* self, void* /*edx*/) {
    RenderVoidMethodFn orig = g_origEx01.load(std::memory_order_acquire);
    if (!orig) {
        return E_FAIL;
    }

    const bool handledByVfx = (self != nullptr) && TrySubmitEx01Vfx(self);
    HRESULT hr = E_FAIL;
    if (handledByVfx) {
        ScopedVfxVanillaTag vfxTag(GetRenderPassBridgeClient(), true);
        hr = orig(self);
    } else {
        hr = orig(self);
    }

    if (handledByVfx || !SUCCEEDED(hr) || !self || !IsDynamicLightsSceneActive()) {
        return hr;
    }

    BwDx7DynamicLight light{};
    if (BuildEx01DynamicLight(self, light)) {
        GetRenderPassBridgeClient().SubmitLight(&light);
    }
    return hr;
}

void __fastcall HookedWeaponFlashToggle(void* self, void* /*edx*/) {
    VoidMethodFn orig = g_origWeaponFlash.load(std::memory_order_acquire);
    if (!orig) {
        return;
    }
    orig(self);
    if (!self) {
        return;
    }

    float worldPos[3]{};
    const bool active = ExtractWeaponFlashActivePosition(self, worldPos);
    if (active) {
        QueueWeaponFlashVfxOnActivation(self, worldPos);
    }

    // Strict Fog-of-War guard: evaluate shooter visibility synchronously while self is live
    // and fail closed when PlayerLibrary or local player cannot be resolved.
    const bool visible = active && SafeIsWeaponFlashOwnerVisibleFromSlotSeh(
        self,
        g_playerLibrarySlotAddr.load(std::memory_order_acquire)
    );

    std::lock_guard<std::mutex> lock(g_cacheMutex);
    if (!visible) {
        g_activeWeaponFlashes.erase(self);
        return;
    }
    if (g_activeWeaponFlashes.size() >= kMaxTrackedWeaponFlashes &&
        g_activeWeaponFlashes.find(self) == g_activeWeaponFlashes.end()) {
        g_activeWeaponFlashes.erase(g_activeWeaponFlashes.begin());
    }
    ActiveWeaponFlash entry{};
    entry.sourceId = MakeDynamicLightSourceId(DynamicLightEmitterCategory::WeaponFlash, self);
    std::memcpy(entry.pos, worldPos, sizeof(worldPos));
    entry.expireMs = GetTickCount64() + kWeaponFlashTtlMs;
    g_activeWeaponFlashes[self] = entry;
}

} // namespace

ParticleLightKind ClassifyParticleVtableRva(uint32_t vtableRva) noexcept {
    switch (vtableRva) {
        case kVtableRvaExpPart01:    return ParticleLightKind::ExpPart01;
        case kVtableRvaFire01:       return ParticleLightKind::Fire01;
        case kVtableRvaFlameThrower: return ParticleLightKind::FlameThrower;
        default:                     return ParticleLightKind::None;
    }
}

uint32_t MakeDynamicLightSourceId(DynamicLightEmitterCategory category, const void* emitterPtr) noexcept {
    const uint32_t catBits = (static_cast<uint32_t>(category) & 0x0Fu) << 28u;
    uint32_t ptrHash = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(emitterPtr));
    ptrHash ^= (ptrHash >> 16u);
    ptrHash *= 0x45D9F3Bu;
    ptrHash ^= (ptrHash >> 16u);
    const uint32_t low28 = (ptrHash & 0x0FFFFFFFu);
    return catBits | (low28 != 0u ? low28 : 1u);
}

bool BuildLight27DynamicLight(const Light27HarvestInput& in, BwDx7DynamicLight& outLight) noexcept {
    std::memset(&outLight, 0, sizeof(outLight));
    if (!IsFinite3(in.pos) || !IsFinite3(in.dir) ||
        !std::isfinite(in.spotSize) || in.spotSize <= 0.01f || in.spotSize > 500.0f) {
        return false;
    }

    const float dirLenSq = in.dir[0] * in.dir[0] + in.dir[1] * in.dir[1] + in.dir[2] * in.dir[2];
    if (!std::isfinite(dirLenSq) || dirLenSq <= 1.0e-8f) {
        return false;
    }
    const float invLen = 1.0f / std::sqrt(dirLenSq);
    const float dx = in.dir[0] * invLen;
    const float dy = in.dir[1] * invLen;
    const float dz = in.dir[2] * invLen;

    // Retail ID27::Render (0x6916FC) skips rendering when beam points upward (dz > 0).
    if (dz > 0.0f) {
        return false;
    }

    // Retail ID27::Render writes 0xFFgggggg when brightness >= 0 (actually rendered).
    // Any alpha != 0xFF means ID27::Render skipped drawing (e.g. beam > 11 units above terrain).
    const uint32_t alpha8 = (in.renderedDiffuse >> 24u) & 0xFFu;
    if (alpha8 != 0xFFu) {
        return false;
    }
    const float renderedBright = static_cast<float>(in.renderedDiffuse & 0xFFu) / 255.0f;
    if (renderedBright <= 0.01f) {
        return false;
    }

    float beamDist = 8.0f;
    if (std::isfinite(in.groundCenter[0]) && std::isfinite(in.groundCenter[1])) {
        const float gx = in.groundCenter[0] - in.pos[0];
        const float gy = in.groundCenter[1] - in.pos[1];
        const float horiz = std::sqrt(gx * gx + gy * gy);
        if (std::isfinite(horiz)) {
            beamDist = std::clamp(horiz, 2.5f, 28.0f);
        }
    }

    const float quadRadius = (std::isfinite(in.groundHalfExtent) && in.groundHalfExtent > 0.0f)
        ? in.groundHalfExtent
        : (in.spotSize * beamDist * 0.5f);
    const float radius = std::clamp(std::max(beamDist * 1.55f, quadRadius * 2.2f), 7.0f, 36.0f);

    const float tanHalfAngle = std::clamp(in.spotSize * 0.65f, 0.30f, 1.35f);
    const float coneCos = std::clamp(1.0f / std::sqrt(1.0f + tanHalfAngle * tanHalfAngle), 0.45f, 0.94f);

    outLight.type = dx7_bridge::kDynamicLightTypeSpot;
    outLight.sourceId = MakeDynamicLightSourceId(DynamicLightEmitterCategory::Light27, in.fxPtr);
    outLight.pos[0] = in.pos[0];
    outLight.pos[1] = in.pos[1];
    outLight.pos[2] = in.pos[2];
    outLight.radius = radius;
    outLight.dir[0] = dx;
    outLight.dir[1] = dy;
    outLight.dir[2] = dz;
    outLight.coneCos = coneCos;

    if (in.hasCachedDescriptorRgb) {
        UnpackRgb24Normalized(in.cachedDescriptorRgb, 1.0f, 0.92f, 0.76f, outLight.color);
    } else {
        outLight.color[0] = 1.0f;
        outLight.color[1] = 0.92f;
        outLight.color[2] = 0.76f;
    }

    outLight.intensity = std::clamp(0.85f + renderedBright * 1.15f, 0.75f, 1.65f);
    return true;
}

bool BuildLight29DynamicLight(const Light29HarvestInput& in, BwDx7DynamicLight& outLight) noexcept {
    std::memset(&outLight, 0, sizeof(outLight));
    if (!IsFinite3(in.pos) ||
        !std::isfinite(in.effectSize) || in.effectSize <= 0.01f || in.effectSize > 500.0f) {
        return false;
    }

    outLight.type = dx7_bridge::kDynamicLightTypePoint;
    outLight.sourceId = MakeDynamicLightSourceId(DynamicLightEmitterCategory::Light29, in.fxPtr);
    outLight.pos[0] = in.pos[0];
    outLight.pos[1] = in.pos[1];
    outLight.pos[2] = in.pos[2];
    outLight.radius = std::clamp(in.effectSize * 2.5f, 4.5f, 28.0f);
    UnpackRgb24Normalized(in.rawColorRgb, 1.0f, 0.90f, 0.72f, outLight.color);
    outLight.intensity = 1.10f;
    return true;
}

bool BuildParticleSystemDynamicLight(
    ParticleLightKind kind,
    const void* fxPtr,
    const void* particleSystemPtr,
    uint32_t tickMs,
    BwDx7DynamicLight& outLight
) noexcept {
    std::memset(&outLight, 0, sizeof(outLight));
    if (kind == ParticleLightKind::None || !particleSystemPtr) {
        return false;
    }

    RawParticleSystemLightData data{};
    if (!SafeReadParticleSystemLightDataSeh(particleSystemPtr, data)) {
        return false;
    }

    outLight.type = dx7_bridge::kDynamicLightTypePoint;
    outLight.pos[0] = data.centroid[0];
    outLight.pos[1] = data.centroid[1];
    outLight.pos[2] = data.centroid[2];

    switch (kind) {
        case ParticleLightKind::ExpPart01: {
            outLight.sourceId = MakeDynamicLightSourceId(DynamicLightEmitterCategory::ExpPart01, fxPtr);
            outLight.radius = std::clamp(9.0f + data.spread * 1.4f, 9.0f, 24.0f);
            outLight.color[0] = 1.0f;
            outLight.color[1] = 0.62f;
            outLight.color[2] = 0.20f;
            outLight.intensity = std::clamp(
                (1.15f + 0.03f * static_cast<float>(data.count)) * data.avgRemain, 0.65f, 2.0f);
            return true;
        }
        case ParticleLightKind::Fire01: {
            const float flicker = ComputeDeterministicFlicker(tickMs, fxPtr, 0.16f);
            outLight.sourceId = MakeDynamicLightSourceId(DynamicLightEmitterCategory::Fire01, fxPtr);
            outLight.radius = std::clamp(6.5f + data.spread * 1.25f, 6.5f, 15.0f);
            outLight.color[0] = 1.0f;
            outLight.color[1] = 0.48f;
            outLight.color[2] = 0.14f;
            outLight.intensity = std::clamp(
                (0.80f + 0.02f * static_cast<float>(data.count)) * flicker, 0.60f, 1.40f);
            return true;
        }
        case ParticleLightKind::FlameThrower: {
            const float flicker = ComputeDeterministicFlicker(tickMs, fxPtr, 0.12f);
            outLight.sourceId = MakeDynamicLightSourceId(DynamicLightEmitterCategory::FlameThrower, fxPtr);
            outLight.radius = std::clamp(7.5f + data.spread * 1.3f, 7.5f, 17.0f);
            outLight.color[0] = 1.0f;
            outLight.color[1] = 0.56f;
            outLight.color[2] = 0.18f;
            outLight.intensity = std::clamp(
                (1.05f + 0.025f * static_cast<float>(data.count)) * flicker, 0.80f, 1.65f);
            return true;
        }
        default:
            return false;
    }
}

bool BuildFireShape01DynamicLight(const void* fxPtr, uint32_t tickMs, BwDx7DynamicLight& outLight) noexcept {
    std::memset(&outLight, 0, sizeof(outLight));
    RawQuadFxLightSnapshot snap{};
    if (!SafeReadQuadFxLightSnapshotSeh(fxPtr, /*readScale=*/true, snap)) {
        return false;
    }

    if (snap.curTime <= snap.startTime || snap.curTime > snap.endTime) {
        return false;
    }

    float fade = 1.0f;
    const uint32_t remain = snap.endTime - snap.curTime;
    if (remain < 500u) {
        fade = std::clamp(static_cast<float>(remain) / 500.0f, 0.05f, 1.0f);
    }

    const float safeScale =
        (std::isfinite(snap.scale) && snap.scale > 0.0f) ? std::clamp(snap.scale, 0.25f, 10.0f) : 1.0f;
    const float flicker = ComputeDeterministicFlicker(tickMs, fxPtr, 0.18f);

    outLight.type = dx7_bridge::kDynamicLightTypePoint;
    outLight.sourceId = MakeDynamicLightSourceId(DynamicLightEmitterCategory::FireShape01, fxPtr);
    outLight.pos[0] = snap.center[0];
    outLight.pos[1] = snap.center[1];
    outLight.pos[2] = snap.center[2];
    outLight.radius = std::clamp(7.0f + std::max(safeScale * 2.5f, snap.halfDiag * 2.0f), 7.0f, 16.0f);
    outLight.color[0] = 1.0f;
    outLight.color[1] = 0.45f;
    outLight.color[2] = 0.12f;
    outLight.intensity = std::clamp(1.10f * fade * flicker, 0.10f, 1.50f);
    return true;
}

bool BuildEx01DynamicLight(const void* fxPtr, BwDx7DynamicLight& outLight) noexcept {
    std::memset(&outLight, 0, sizeof(outLight));
    RawQuadFxLightSnapshot snap{};
    if (!SafeReadQuadFxLightSnapshotSeh(fxPtr, /*readScale=*/false, snap)) {
        return false;
    }

    float lifeFade = 1.0f;
    if (snap.endTime > snap.startTime) {
        if (snap.curTime <= snap.startTime || snap.curTime > snap.endTime) {
            return false;
        }
        const float progress =
            static_cast<float>(snap.curTime - snap.startTime) /
            static_cast<float>(snap.endTime - snap.startTime);
        lifeFade = std::clamp(1.0f - progress * 0.65f, 0.25f, 1.0f);
    }

    if (snap.halfDiag <= 0.05f) {
        return false;
    }

    outLight.type = dx7_bridge::kDynamicLightTypePoint;
    outLight.sourceId = MakeDynamicLightSourceId(DynamicLightEmitterCategory::Ex01, fxPtr);
    outLight.pos[0] = snap.center[0];
    outLight.pos[1] = snap.center[1];
    outLight.pos[2] = snap.center[2];
    outLight.radius = std::clamp(10.0f + snap.halfDiag * 3.0f, 10.0f, 24.0f);
    outLight.color[0] = 1.0f;
    outLight.color[1] = 0.68f;
    outLight.color[2] = 0.24f;
    outLight.intensity = std::clamp(1.65f * lifeFade, 0.40f, 1.85f);
    return true;
}

bool ExtractWeaponFlashActivePosition(const void* weaponPtr, float outWorldPos[3]) noexcept {
    return SafeExtractWeaponFlashActivePositionSeh(weaponPtr, outWorldPos);
}

bool BuildWeaponFlashDynamicLight(
    const void* weaponPtr,
    const float worldPos[3],
    BwDx7DynamicLight& outLight
) noexcept {
    std::memset(&outLight, 0, sizeof(outLight));
    if (!worldPos || !IsFinite3(worldPos)) {
        return false;
    }
    outLight.type = dx7_bridge::kDynamicLightTypePoint;
    outLight.sourceId = MakeDynamicLightSourceId(DynamicLightEmitterCategory::WeaponFlash, weaponPtr);
    outLight.pos[0] = worldPos[0];
    outLight.pos[1] = worldPos[1];
    outLight.pos[2] = worldPos[2];
    outLight.radius = 7.5f;
    outLight.color[0] = 1.0f;
    outLight.color[1] = 0.78f;
    outLight.color[2] = 0.35f;
    outLight.intensity = 1.25f;
    return true;
}

bool TryBuildVisibleWeaponFlashDynamicLight(
    const void* weaponPtr,
    const void* playerLibrary,
    BwDx7DynamicLight& outLight
) noexcept {
    std::memset(&outLight, 0, sizeof(outLight));
    if (!weaponPtr || !playerLibrary) {
        return false;
    }
    float worldPos[3]{};
    if (!ExtractWeaponFlashActivePosition(weaponPtr, worldPos)) {
        return false;
    }
    if (!IsWeaponOwnerVisibleToPlayer(weaponPtr, playerLibrary)) {
        return false;
    }
    return BuildWeaponFlashDynamicLight(weaponPtr, worldPos, outLight);
}

void ClearDynamicLightsRuntimeCaches() noexcept {
    std::lock_guard<std::mutex> lock(g_cacheMutex);
    g_light27ColorCache.clear();
    g_activeWeaponFlashes.clear();
}

bool IsDynamicLightsPatchInstalled() noexcept {
    return g_installed.load(std::memory_order_acquire);
}

bool InstallDynamicLightsPatch(const Config& cfg) {
    if (!cfg.enabled || !cfg.graphics.dynamicLights) {
        return false;
    }

    bool expected = false;
    if (!g_installed.compare_exchange_strong(expected, true)) {
        return true;
    }

    void* const exeBase = GetModuleHandleW(nullptr);
    g_moduleBase.store(reinterpret_cast<uintptr_t>(exeBase), std::memory_order_release);

    // Resolve global PlayerLibrary slot for FoW-safe WeaponFlash dynamic light gating.
    uintptr_t resolvedPlayerLibSlot = 0u;
    const auto playerLibMatch = ScanModuleSectionUnique(
        exeBase, sig::kPlayerLibrarySlot.section, sig::kPlayerLibrarySlot.pattern);
    const auto dataSection = FindModuleSection(exeBase, ".data");
    if (playerLibMatch && dataSection && dataSection->size >= sizeof(void*)) {
        const auto playerLibSlotVa = sig::DecodePlayerLibrarySlotVa(
            reinterpret_cast<const uint8_t*>(*playerLibMatch),
            16u
        );
        if (playerLibSlotVa) {
            const uintptr_t dataStart = reinterpret_cast<uintptr_t>(dataSection->start);
            const uintptr_t dataEnd = dataStart + dataSection->size;
            const uintptr_t maxSlotAddr = dataEnd - sizeof(void*);
            const uintptr_t slotAddr = static_cast<uintptr_t>(*playerLibSlotVa);
            if (dataEnd >= dataStart && slotAddr >= dataStart && slotAddr <= maxSlotAddr) {
                resolvedPlayerLibSlot = slotAddr;
            }
        }
    }
    g_playerLibrarySlotAddr.store(resolvedPlayerLibSlot, std::memory_order_release);
    if (resolvedPlayerLibSlot == 0u) {
        BW_LOG_WARN("DynamicLights: PlayerLibrary slot unavailable; WeaponFlash dynamic lights will fail closed for FoW safety.");
    }

    const auto light27RenderAddr =
        ScanModuleSectionUnique(exeBase, sig::kFxLight27Render.section, sig::kFxLight27Render.pattern);
    const auto light27LoadAddr =
        ScanModuleSectionUnique(exeBase, sig::kFxLight27Load.section, sig::kFxLight27Load.pattern);
    const auto light29RenderAddr =
        ScanModuleSectionUnique(exeBase, sig::kFxLight29Render.section, sig::kFxLight29Render.pattern);
    const auto particleWrapperAddr =
        ScanModuleSectionUnique(exeBase, sig::kFxParticleWrapperRender.section, sig::kFxParticleWrapperRender.pattern);
    const auto particleCallSiteAnchor =
        ScanModuleSectionUnique(exeBase, sig::kFxParticleRenderCallSite.section, sig::kFxParticleRenderCallSite.pattern);
    const auto fireShape01Addr =
        ScanModuleSectionUnique(exeBase, sig::kFxFireShape01Render.section, sig::kFxFireShape01Render.pattern);
    const auto ex01Addr =
        ScanModuleSectionUnique(exeBase, sig::kFxEx01Render.section, sig::kFxEx01Render.pattern);
    const auto weaponFlashAddr =
        ScanModuleSectionUnique(exeBase, sig::kWeaponFlashToggle.section, sig::kWeaponFlashToggle.pattern);

    if (!light27RenderAddr || !light27LoadAddr || !light29RenderAddr ||
        !particleWrapperAddr || !particleCallSiteAnchor ||
        !fireShape01Addr || !ex01Addr || !weaponFlashAddr) {
        BW_LOG_WARN(
            "DynamicLights: failed to resolve required FX signatures "
            "(L27=%d, L27Load=%d, L29=%d, Particle=%d/%d, FireShape=%d, Ex01=%d, Flash=%d).",
            light27RenderAddr.has_value() ? 1 : 0,
            light27LoadAddr.has_value() ? 1 : 0,
            light29RenderAddr.has_value() ? 1 : 0,
            particleWrapperAddr.has_value() ? 1 : 0,
            particleCallSiteAnchor.has_value() ? 1 : 0,
            fireShape01Addr.has_value() ? 1 : 0,
            ex01Addr.has_value() ? 1 : 0,
            weaponFlashAddr.has_value() ? 1 : 0
        );
        g_playerLibrarySlotAddr.store(0u, std::memory_order_release);
        g_moduleBase.store(0u, std::memory_order_release);
        g_installed.store(false, std::memory_order_release);
        return false;
    }

    auto installOne = [](uintptr_t addr, void* detour, void*& targetSlot, auto& origAtomic, const char* label) -> bool {
        void* const target = reinterpret_cast<void*>(addr);
        void* orig = nullptr;
        const MH_STATUS createSt = MH_CreateHook(target, detour, &orig);
        if (createSt != MH_OK) {
            BW_LOG_ERROR("DynamicLights: MH_CreateHook(%s) failed: %d", label, static_cast<int>(createSt));
            return false;
        }
        targetSlot = target;
        using FnType = decltype(origAtomic.load());
        origAtomic.store(reinterpret_cast<FnType>(orig), std::memory_order_release);

        const MH_STATUS enableSt = MH_EnableHook(target);
        if (enableSt != MH_OK) {
            BW_LOG_ERROR("DynamicLights: MH_EnableHook(%s) failed: %d", label, static_cast<int>(enableSt));
            return false;
        }
        return true;
    };

    ClearDynamicLightsRuntimeCaches();

    if (!installOne(*light27LoadAddr, reinterpret_cast<void*>(&HookedLight27Load), g_light27LoadTarget, g_origLight27Load, "Y2KFX_Light27::Load") ||
        !installOne(*light27RenderAddr, reinterpret_cast<void*>(&HookedLight27Render), g_light27RenderTarget, g_origLight27Render, "Y2KFX_Light27::Render") ||
        !installOne(*light29RenderAddr, reinterpret_cast<void*>(&HookedLight29Render), g_light29RenderTarget, g_origLight29Render, "Y2KFX_Light29::Render") ||
        !installOne(*particleWrapperAddr, reinterpret_cast<void*>(&HookedParticleWrapperRender), g_particleWrapperTarget, g_origParticleWrapper, "ParticleWrapper::Render") ||
        !installOne(*fireShape01Addr, reinterpret_cast<void*>(&HookedFireShape01Render), g_fireShape01Target, g_origFireShape01, "FireShape01::Render") ||
        !installOne(*ex01Addr, reinterpret_cast<void*>(&HookedEx01Render), g_ex01Target, g_origEx01, "Ex01::Render") ||
        !installOne(*weaponFlashAddr, reinterpret_cast<void*>(&HookedWeaponFlashToggle), g_weaponFlashTarget, g_origWeaponFlash, "WeaponFlash::Toggle")) {
        UninstallDynamicLightsPatch();
        return false;
    }

    RegisterMissionLifecycleCallback(&OnMissionLifecycleChange);
    SetPreWorldEndCallback(&EmitPendingWeaponFlashesForFrame);

    BW_LOG_INFO(
        "DynamicLights: FX harvesters active (L27=0x%08X, L27Load=0x%08X, L29=0x%08X, "
        "Particle=0x%08X, FireShape=0x%08X, Ex01=0x%08X, Flash=0x%08X, PlayerLibSlot=0x%08X).",
        static_cast<unsigned>(*light27RenderAddr),
        static_cast<unsigned>(*light27LoadAddr),
        static_cast<unsigned>(*light29RenderAddr),
        static_cast<unsigned>(*particleWrapperAddr),
        static_cast<unsigned>(*fireShape01Addr),
        static_cast<unsigned>(*ex01Addr),
        static_cast<unsigned>(*weaponFlashAddr),
        static_cast<unsigned>(resolvedPlayerLibSlot)
    );
    return true;
}

void UninstallDynamicLightsPatch() {
    if (!g_installed.exchange(false)) {
        return;
    }

    SetPreWorldEndCallback(nullptr);
    UnregisterMissionLifecycleCallback(&OnMissionLifecycleChange);

    auto removeOne = [](void*& targetSlot, auto& origAtomic) {
        if (targetSlot) {
            MH_DisableHook(targetSlot);
            MH_RemoveHook(targetSlot);
            targetSlot = nullptr;
        }
        origAtomic.store(nullptr, std::memory_order_release);
    };

    removeOne(g_weaponFlashTarget, g_origWeaponFlash);
    removeOne(g_ex01Target, g_origEx01);
    removeOne(g_fireShape01Target, g_origFireShape01);
    removeOne(g_particleWrapperTarget, g_origParticleWrapper);
    removeOne(g_light29RenderTarget, g_origLight29Render);
    removeOne(g_light27RenderTarget, g_origLight27Render);
    removeOne(g_light27LoadTarget, g_origLight27Load);

    ClearDynamicLightsRuntimeCaches();
    g_playerLibrarySlotAddr.store(0u, std::memory_order_release);
    g_moduleBase.store(0u, std::memory_order_release);
}

} // namespace bw
