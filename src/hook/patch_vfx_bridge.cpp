#include "hook/patch_vfx_bridge.h"

#include "common/bw_aob.h"
#include "common/bw_logger.h"
#include "common/bw_signatures.h"
#include "hook/bw_runtime.h"
#include "hook/patch_active_pause.h"
#include "hook/patch_dynamic_lights.h"
#include "hook/patch_grass_bridge.h"
#include "hook/patch_loot_highlight.h"
#include "hook/patch_render_pass.h"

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

using RenderVoidMethodFn = HRESULT(__thiscall*)(void* self);
using VoidMethodFn = void(__thiscall*)(void* self);
using TransformPointVfuncFn = void(__thiscall*)(void* node, float* pt);

// Verified RU == EN v1.1.2.178 retail FX struct offsets.
constexpr size_t kNodeParentOffset             = 0x34u;
constexpr size_t kNodeVfuncTransformPointSlot  = 0x58u / sizeof(void*);
constexpr int kMaxHierarchyDepth               = 64;

constexpr size_t kFxCurTimeOffset              = 0x38u;
constexpr size_t kFxStartTimeOffset            = 0x3Cu;
constexpr size_t kFxEndTimeOffset              = 0x40u;
constexpr size_t kFxQuadVertexBaseOffset       = 0x50u;
constexpr size_t kFxQuadVertexStride           = 0x18u;
constexpr size_t kFireShapeScaleOffset         = 0xD8u;

constexpr size_t kParticleWrapperSystemOffset  = 0x48u;
constexpr size_t kParticleSysArrayPtrOffset    = 0x0Cu;
constexpr size_t kParticleSysCountOffset       = 0x24u;
constexpr size_t kParticleStride               = 0x54u;
constexpr uint32_t kMaxSaneParticleCount       = 4096u;
constexpr uint32_t kMaxParticleSamples         = 64u;

constexpr size_t kTracerDiffuseOffset          = 0x48u + 0x0Cu; // First FVF 0x142 vertex diffuse (0x54)
constexpr size_t kTracerP0Offset               = 0xC0u;
constexpr size_t kTracerP1Offset               = 0xCCu;
constexpr size_t kTracerWidthOffset            = 0xD8u;

constexpr size_t kMaxPendingWeaponFlashes      = 64u;
constexpr size_t kMaxHandledEx01Keys           = 512u;

constexpr uint32_t kClassHashEx01              = dx7_bridge::HashVfxClassIdAscii("ex01", 4u);
constexpr uint32_t kClassHashFireShape01       = dx7_bridge::HashVfxClassIdAscii("fireshape01", 11u);
constexpr uint32_t kClassHashExpPart01         = dx7_bridge::HashVfxClassIdAscii("exppart01", 9u);
constexpr uint32_t kClassHashExpSmoke01        = dx7_bridge::HashVfxClassIdAscii("expsmoke01", 10u);
constexpr uint32_t kClassHashExplosionJunk     = dx7_bridge::HashVfxClassIdAscii("explosionjunk", 13u);
constexpr uint32_t kClassHashShellHit          = dx7_bridge::HashVfxClassIdAscii("shellhit", 8u);
constexpr uint32_t kClassHashFire01            = dx7_bridge::HashVfxClassIdAscii("fire01", 6u);
constexpr uint32_t kClassHashFlameThrower      = dx7_bridge::HashVfxClassIdAscii("flamethrower", 12u);
constexpr uint32_t kClassHashRocketSmoke       = dx7_bridge::HashVfxClassIdAscii("rocketsmoke", 11u);
constexpr uint32_t kClassHashBulletHit         = dx7_bridge::HashVfxClassIdAscii("bullethit", 9u);
constexpr uint32_t kClassHashBulletHitLs       = dx7_bridge::HashVfxClassIdAscii("bullethitls", 11u);
constexpr uint32_t kClassHashTracerAmmo        = dx7_bridge::HashVfxClassIdAscii("tracerammo", 10u);
constexpr uint32_t kClassHashTracerUnborn      = dx7_bridge::HashVfxClassIdAscii("tracerunborn", 12u);
constexpr uint32_t kClassHashWeaponFlash       = dx7_bridge::HashVfxClassIdAscii("weaponflash", 11u);
constexpr uint32_t kClassHashSmoke01           = dx7_bridge::HashVfxClassIdAscii("smoke01", 7u);
constexpr uint32_t kClassHashSmoke03           = dx7_bridge::HashVfxClassIdAscii("smoke03", 7u);
constexpr uint32_t kClassHashGasCloud          = dx7_bridge::HashVfxClassIdAscii("gascloud", 8u);
constexpr uint32_t kClassHashVehicleSmoke01    = dx7_bridge::HashVfxClassIdAscii("vehiclesmoke01", 14u);
constexpr uint32_t kClassHashVehicleSmoke02    = dx7_bridge::HashVfxClassIdAscii("vehiclesmoke02", 14u);
constexpr uint32_t kClassHashBloodSplash       = dx7_bridge::HashVfxClassIdAscii("bloodsplash", 11u);
constexpr uint32_t kClassHashFlyingJunk        = dx7_bridge::HashVfxClassIdAscii("flyingjunk", 10u);

constexpr uint32_t kWave2BMinTintChannel       = 64u; // skips retail VehicleSmoke01 (0x32270E, max=50) & VehicleSmoke02 (0x262626, max=38) ctor defaults

bool IsWave2BSustainedClass(VfxParticleClass kind) noexcept {
    switch (kind) {
        case VfxParticleClass::Smoke01:
        case VfxParticleClass::Smoke03:
        case VfxParticleClass::GasCloud:
        case VfxParticleClass::VehicleSmoke01:
        case VfxParticleClass::VehicleSmoke02:
            return true;
        default:
            return false;
    }
}

bool IsWave2BOneShotClass(VfxParticleClass kind) noexcept {
    return (kind == VfxParticleClass::BloodSplash) ||
           (kind == VfxParticleClass::FlyingJunk);
}

bool AllowsWave2BBaseSmokeTint(VfxParticleClass kind) noexcept {
    switch (kind) {
        case VfxParticleClass::Smoke01:
        case VfxParticleClass::Smoke03:
        case VfxParticleClass::VehicleSmoke01:
        case VfxParticleClass::VehicleSmoke02:
            return true;
        default:
            return false;
    }
}

struct PendingWeaponFlashVfx {
    const void* weaponPtr = nullptr;
    uint32_t shotSequence = 0u;
    float pos[3]{};
    uint64_t queuedMs = 0u;
};

struct RawQuadFxSnapshot {
    uint32_t curTime = 0u;
    uint32_t startTime = 0u;
    uint32_t endTime = 0u;
    float quadVerts[4][3]{};
    float scale = 0.0f;
    uintptr_t vtableAddr = 0u;
};

struct RawTracerSnapshot {
    float p0[3]{};
    float p1[3]{};
    float width = 0.0f;
    uint32_t diffuse = 0u;
};

struct RawParticleSummary {
    uint32_t startTime = 0u;
    uint32_t count = 0u;
    uint32_t validSamples = 0u;
    float centroid[3]{};
    float spread = 0.0f;
    bool hasYoungest = false;
    float youngestPos[3]{};
    float youngestTangent[3]{};
    bool hasBaseSmokeParams = false;
    uint32_t effectColorRgb = 0u;
    float effectSize = 0.0f;
};

struct RawWeatherFxSnapshot {
    int32_t dropCount = 0;
    float velPerMs[3]{};
    uint8_t isStreakMode = 0u;
    float dropHalfSize = 0.0f;
    float boxSize = 0.0f;
    float center[3]{};
};

std::atomic<bool> g_installed{false};
std::atomic<bool> g_vfxWeatherEnabled{false};
std::atomic<uintptr_t> g_moduleBase{0u};
std::atomic<uintptr_t> g_playerLibrarySlotAddr{0u};
std::atomic<uint32_t> g_weaponFlashShotSeq{0u};

void* g_tracerAmmoTarget = nullptr;
void* g_bulletHitTarget = nullptr;
void* g_bulletHitLsTarget = nullptr;
void* g_weatherRainTarget = nullptr;

// Optional fallback hooks installed ONLY when DynamicLights is disabled so VFX still works
// with DynamicLights=0 and zero MinHook double-hooking when DynamicLights=1.
void* g_fallbackEx01Target = nullptr;
void* g_fallbackFireShape01Target = nullptr;
void* g_fallbackParticleWrapperTarget = nullptr;
void* g_fallbackWeaponFlashTarget = nullptr;

std::atomic<RenderVoidMethodFn> g_origTracerAmmo{nullptr};
std::atomic<RenderVoidMethodFn> g_origBulletHit{nullptr};
std::atomic<RenderVoidMethodFn> g_origBulletHitLs{nullptr};
std::atomic<RenderVoidMethodFn> g_origWeatherRainRender{nullptr};
std::atomic<RenderVoidMethodFn> g_origFallbackEx01{nullptr};
std::atomic<RenderVoidMethodFn> g_origFallbackFireShape01{nullptr};
std::atomic<RenderVoidMethodFn> g_origFallbackParticleWrapper{nullptr};
std::atomic<VoidMethodFn> g_origFallbackWeaponFlash{nullptr};

std::mutex g_weaponFlashMutex;
std::vector<PendingWeaponFlashVfx> g_pendingWeaponFlashes;
std::unordered_map<const void*, uint64_t> g_vfxHandledWeaponFlashes;

std::mutex g_handledEx01Mutex;
uint64_t g_handledEx01Ring[kMaxHandledEx01Keys]{};
uint32_t g_handledEx01Cursor = 0u;
uint32_t g_handledEx01Count = 0u;

void RecordHandledEx01Key(uint64_t eventKey) noexcept {
    if (eventKey == 0u) {
        return;
    }
    std::lock_guard<std::mutex> lock(g_handledEx01Mutex);
    for (uint32_t i = 0u; i < g_handledEx01Count; ++i) {
        if (g_handledEx01Ring[i] == eventKey) {
            return;
        }
    }
    g_handledEx01Ring[g_handledEx01Cursor] = eventKey;
    g_handledEx01Cursor = (g_handledEx01Cursor + 1u) % static_cast<uint32_t>(kMaxHandledEx01Keys);
    if (g_handledEx01Count < static_cast<uint32_t>(kMaxHandledEx01Keys)) {
        ++g_handledEx01Count;
    }
}

bool HasHandledEx01Key(uint64_t eventKey) noexcept {
    if (eventKey == 0u) {
        return false;
    }
    std::lock_guard<std::mutex> lock(g_handledEx01Mutex);
    for (uint32_t i = 0u; i < g_handledEx01Count; ++i) {
        if (g_handledEx01Ring[i] == eventKey) {
            return true;
        }
    }
    return false;
}

bool SafeIsWeaponOwnerVisibleFromSlotSeh(const void* weaponPtr, uintptr_t playerLibSlotAddr) noexcept {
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

bool IsFinite3(const float v[3]) noexcept {
    return std::isfinite(v[0]) && std::isfinite(v[1]) && std::isfinite(v[2]);
}

bool Normalize3(const float in[3], float out[3]) noexcept {
    if (!IsFinite3(in)) {
        return false;
    }
    const float lenSq = in[0] * in[0] + in[1] * in[1] + in[2] * in[2];
    if (!std::isfinite(lenSq) || lenSq <= 1.0e-8f) {
        return false;
    }
    const float invLen = 1.0f / std::sqrt(lenSq);
    out[0] = in[0] * invLen;
    out[1] = in[1] * invLen;
    out[2] = in[2] * invLen;
    return true;
}

bool IsVfxBridgeMissionActive(const RenderPassBridgeClient& bridge) noexcept {
    return bridge.CurrentSceneMode() == dx7_bridge::SceneMode::Mission &&
           bridge.IsVfxActive();
}

bool SafeReadVtableAddrSeh(const void* self, uintptr_t& outVtableAddr) noexcept {
    outVtableAddr = 0u;
    if (!self) {
        return false;
    }
    __try {
        outVtableAddr = reinterpret_cast<uintptr_t>(*reinterpret_cast<const void* const*>(self));
        return outVtableAddr != 0u;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        outVtableAddr = 0u;
        return false;
    }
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
        return IsFinite3(pt);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool SafeReadQuadFxSnapshotSeh(const void* fxPtr, bool readFireScale, RawQuadFxSnapshot& out) noexcept {
    if (!fxPtr) {
        return false;
    }
    __try {
        const auto* bytes = static_cast<const uint8_t*>(fxPtr);
        out.vtableAddr = reinterpret_cast<uintptr_t>(*reinterpret_cast<const void* const*>(fxPtr));
        std::memcpy(&out.curTime, bytes + kFxCurTimeOffset, sizeof(out.curTime));
        std::memcpy(&out.startTime, bytes + kFxStartTimeOffset, sizeof(out.startTime));
        std::memcpy(&out.endTime, bytes + kFxEndTimeOffset, sizeof(out.endTime));
        for (size_t i = 0u; i < 4u; ++i) {
            std::memcpy(
                out.quadVerts[i],
                bytes + kFxQuadVertexBaseOffset + i * kFxQuadVertexStride,
                sizeof(float) * 3u
            );
        }
        if (readFireScale) {
            std::memcpy(&out.scale, bytes + kFireShapeScaleOffset, sizeof(out.scale));
        } else {
            out.scale = 0.0f;
        }
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool SafeReadTracerSnapshotSeh(const void* fxPtr, RawTracerSnapshot& out) noexcept {
    if (!fxPtr) {
        return false;
    }
    __try {
        const auto* bytes = static_cast<const uint8_t*>(fxPtr);
        std::memcpy(out.p0, bytes + kTracerP0Offset, sizeof(out.p0));
        std::memcpy(out.p1, bytes + kTracerP1Offset, sizeof(out.p1));
        std::memcpy(&out.width, bytes + kTracerWidthOffset, sizeof(out.width));
        std::memcpy(&out.diffuse, bytes + kTracerDiffuseOffset, sizeof(out.diffuse));
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool SafeReadWeatherFxSnapshotSeh(const void* weatherFxPtr, RawWeatherFxSnapshot& out) noexcept {
    if (!weatherFxPtr) {
        return false;
    }
    __try {
        const auto* bytes = static_cast<const uint8_t*>(weatherFxPtr);
        std::memcpy(&out.dropCount, bytes + kVfxWeatherDropCountOffset, sizeof(out.dropCount));
        if (out.dropCount <= 0 || out.dropCount > kVfxWeatherMaxDropCount) {
            return false;
        }
        std::memcpy(out.velPerMs, bytes + kVfxWeatherVelPerMsOffset, sizeof(out.velPerMs));
        std::memcpy(&out.isStreakMode, bytes + kVfxWeatherIsStreakModeOffset, sizeof(out.isStreakMode));
        std::memcpy(&out.dropHalfSize, bytes + kVfxWeatherDropHalfSizeOffset, sizeof(out.dropHalfSize));
        std::memcpy(&out.boxSize, bytes + kVfxWeatherBoxSizeOffset, sizeof(out.boxSize));

        if (!IsFinite3(out.velPerMs) ||
            !std::isfinite(out.dropHalfSize) || out.dropHalfSize <= 0.0f ||
            !std::isfinite(out.boxSize) || out.boxSize <= 0.0f) {
            return false;
        }

        out.center[0] = 0.0f;
        out.center[1] = 0.0f;
        out.center[2] = 0.0f;

        const float* positions = nullptr;
        std::memcpy(&positions, bytes + kVfxWeatherPositionsPtrOffset, sizeof(positions));
        if (positions != nullptr) {
            const int32_t maxScan = std::min<int32_t>(out.dropCount, 64);
            double sumX = 0.0;
            double sumY = 0.0;
            double sumZ = 0.0;
            int32_t validCount = 0;
            for (int32_t i = 0; i < maxScan; ++i) {
                float p[3]{};
                std::memcpy(p, positions + static_cast<size_t>(i) * 3u, sizeof(p));
                if (IsFinite3(p) &&
                    std::fabs(p[0]) < 1.0e6f &&
                    std::fabs(p[1]) < 1.0e6f &&
                    std::fabs(p[2]) < 1.0e6f) {
                    sumX += static_cast<double>(p[0]);
                    sumY += static_cast<double>(p[1]);
                    sumZ += static_cast<double>(p[2]);
                    ++validCount;
                }
            }
            if (validCount > 0) {
                const double invCount = 1.0 / static_cast<double>(validCount);
                out.center[0] = static_cast<float>(sumX * invCount);
                out.center[1] = static_cast<float>(sumY * invCount);
                out.center[2] = static_cast<float>(sumZ * invCount);
            }
        }
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool SafeSampleWeatherTerrainGridSeh(
    const void* landscapeWorld,
    BwDx7WeatherState& state
) noexcept {
    if (!landscapeWorld) {
        return false;
    }
    __try {
        constexpr uint32_t kDim = dx7_bridge::kWeatherTerrainGridDim;
        constexpr float kInvSteps = 1.0f / static_cast<float>(kDim - 1u);
        const float cx = state.terrainCenterX;
        const float cy = state.terrainCenterY;
        const float halfExt = state.terrainHalfExtent;
        const float span = 2.0f * halfExt;

        const float centerZ = SamplePauseTerrainHeight(landscapeWorld, cx, cy, 0.0f);
        const float fallbackZ = std::isfinite(centerZ) ? centerZ : 0.0f;
        state.terrainFallbackZ = fallbackZ;

        for (uint32_t iy = 0u; iy < kDim; ++iy) {
            const float wy = (cy - halfExt) + (static_cast<float>(iy) * kInvSteps) * span;
            for (uint32_t ix = 0u; ix < kDim; ++ix) {
                const float wx = (cx - halfExt) + (static_cast<float>(ix) * kInvSteps) * span;
                const float h = SamplePauseTerrainHeight(landscapeWorld, wx, wy, fallbackZ);
                state.terrainZ[iy * kDim + ix] = std::isfinite(h) ? h : fallbackZ;
            }
        }
        state.flags |= dx7_bridge::kWeatherFlagHasTerrainGrid;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        state.flags &= ~dx7_bridge::kWeatherFlagHasTerrainGrid;
        return false;
    }
}

bool ComputeQuadCenterAndHalfDiag(
    const float verts[4][3],
    float outCenter[3],
    float& outHalfDiag
) noexcept {
    float sum[3] = {0.0f, 0.0f, 0.0f};
    for (size_t i = 0u; i < 4u; ++i) {
        if (!IsFinite3(verts[i])) {
            return false;
        }
        sum[0] += verts[i][0];
        sum[1] += verts[i][1];
        sum[2] += verts[i][2];
    }
    outCenter[0] = sum[0] * 0.25f;
    outCenter[1] = sum[1] * 0.25f;
    outCenter[2] = sum[2] * 0.25f;
    const float dx = verts[2][0] - verts[0][0];
    const float dy = verts[2][1] - verts[0][1];
    const float dz = verts[2][2] - verts[0][2];
    outHalfDiag = 0.5f * std::sqrt(dx * dx + dy * dy + dz * dz);
    return std::isfinite(outHalfDiag);
}

bool SafeSummarizeParticleSystemSeh(
    const void* fxPtr,
    const void* particleSystemPtr,
    bool needLeadParticle,
    bool readBaseSmokeParams,
    RawParticleSummary& out
) noexcept {
    if (!fxPtr || !particleSystemPtr) {
        return false;
    }
    __try {
        const auto* fxBytes = static_cast<const uint8_t*>(fxPtr);
        std::memcpy(&out.startTime, fxBytes + kFxStartTimeOffset, sizeof(out.startTime));
        if (readBaseSmokeParams) {
            std::memcpy(&out.effectColorRgb, fxBytes + kVfxBaseSmokeColorRgbOffset, sizeof(out.effectColorRgb));
            std::memcpy(&out.effectSize, fxBytes + kVfxBaseSmokeSizeOffset, sizeof(out.effectSize));
            out.hasBaseSmokeParams = true;
        }

        const auto* ps = static_cast<const uint8_t*>(particleSystemPtr);
        const uint8_t* particles = nullptr;
        uint32_t count = 0u;
        std::memcpy(&particles, ps + kParticleSysArrayPtrOffset, sizeof(particles));
        std::memcpy(&count, ps + kParticleSysCountOffset, sizeof(count));

        if (!particles || count == 0u || count > kMaxSaneParticleCount) {
            return false;
        }
        out.count = count;

        const uint32_t step = needLeadParticle
            ? ((count <= 128u) ? 1u : std::max<uint32_t>(1u, (count + kMaxParticleSamples - 1u) / kMaxParticleSamples))
            : std::max<uint32_t>(1u, (count + kMaxParticleSamples - 1u) / kMaxParticleSamples);

        float sumPos[3] = {0.0f, 0.0f, 0.0f};
        float minPos[3] = {1.0e30f, 1.0e30f, 1.0e30f};
        float maxPos[3] = {-1.0e30f, -1.0e30f, -1.0e30f};
        uint32_t validSamples = 0u;
        uint32_t minAge = 0xFFFFFFFFu;
        bool foundYoungest = false;
        float youngestPos[3]{};
        float youngestTan[3]{};

        auto evalIndex = [&](uint32_t i, bool contributeToCentroid) {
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
                return;
            }
            const float t = (life > 0u)
                ? std::clamp(static_cast<float>(age) / static_cast<float>(life), 0.0f, 1.0f)
                : 0.0f;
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
                return;
            }

            if (contributeToCentroid) {
                sumPos[0] += pos[0];
                sumPos[1] += pos[1];
                sumPos[2] += pos[2];
                for (int a = 0; a < 3; ++a) {
                    minPos[a] = std::min(minPos[a], pos[a]);
                    maxPos[a] = std::max(maxPos[a], pos[a]);
                }
                ++validSamples;
            }

            if (needLeadParticle && (!foundYoungest || age <= minAge)) {
                minAge = age;
                foundYoungest = true;
                std::memcpy(youngestPos, pos, sizeof(youngestPos));
                youngestTan[0] = p1[0] - p0[0];
                youngestTan[1] = p1[1] - p0[1];
                youngestTan[2] = p1[2] - p0[2];
            }
        };

        for (uint32_t i = 0u; i < count; i += step) {
            evalIndex(i, true);
        }
        // For RocketSmoke / FlameThrower with large particle counts, also inspect the newest tail
        // slots so the lead missile/nozzle particle is never skipped by strided sampling.
        if (needLeadParticle && step > 1u) {
            const uint32_t tailStart = (count > 8u) ? (count - 8u) : 0u;
            for (uint32_t i = tailStart; i < count; ++i) {
                evalIndex(i, false);
            }
        }

        if (validSamples == 0u) {
            return false;
        }
        const float invSamples = 1.0f / static_cast<float>(validSamples);
        out.validSamples = validSamples;
        out.centroid[0] = sumPos[0] * invSamples;
        out.centroid[1] = sumPos[1] * invSamples;
        out.centroid[2] = sumPos[2] * invSamples;
        const float ex = maxPos[0] - minPos[0];
        const float ey = maxPos[1] - minPos[1];
        const float ez = maxPos[2] - minPos[2];
        out.spread = 0.5f * std::sqrt(ex * ex + ey * ey + ez * ez);
        out.hasYoungest = foundYoungest;
        if (foundYoungest) {
            std::memcpy(out.youngestPos, youngestPos, sizeof(youngestPos));
            std::memcpy(out.youngestTangent, youngestTan, sizeof(youngestTan));
        }
        return std::isfinite(out.spread);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool TrySubmitBulletHitVfx(void* self, bool isLandscape) noexcept {
    if (!self || !g_installed.load(std::memory_order_acquire)) {
        return false;
    }
    RenderPassBridgeClient& bridge = GetRenderPassBridgeClient();
    if (!IsVfxBridgeMissionActive(bridge)) {
        return false;
    }
    BwDx7VfxEvent evt{};
    if (!BuildBulletHitVfxEvent(self, isLandscape, evt)) {
        return false;
    }
    return bridge.SubmitVfxEvent(evt);
}

bool TrySubmitTracerAmmoVfx(void* self) noexcept {
    if (!self || !g_installed.load(std::memory_order_acquire)) {
        return false;
    }
    RenderPassBridgeClient& bridge = GetRenderPassBridgeClient();
    if (!IsVfxBridgeMissionActive(bridge)) {
        return false;
    }
    BwDx7VfxEmitter emitter{};
    if (!BuildTracerAmmoVfxEmitter(self, emitter)) {
        return false;
    }
    return bridge.SubmitVfxEmitter(emitter);
}

HRESULT __fastcall HookedTracerAmmoRender(void* self, void* /*edx*/) {
    RenderVoidMethodFn orig = g_origTracerAmmo.load(std::memory_order_acquire);
    if (!orig) {
        return E_FAIL;
    }
    if (self != nullptr && TrySubmitTracerAmmoVfx(self)) {
        ScopedVfxVanillaTag vfxTag(GetRenderPassBridgeClient(), true);
        return orig(self);
    }
    return orig(self);
}

HRESULT __fastcall HookedBulletHitRender(void* self, void* /*edx*/) {
    RenderVoidMethodFn orig = g_origBulletHit.load(std::memory_order_acquire);
    if (!orig) {
        return E_FAIL;
    }
    if (self != nullptr && TrySubmitBulletHitVfx(self, /*isLandscape=*/false)) {
        ScopedVfxVanillaTag vfxTag(GetRenderPassBridgeClient(), true);
        return orig(self);
    }
    return orig(self);
}

HRESULT __fastcall HookedBulletHitLsRender(void* self, void* /*edx*/) {
    RenderVoidMethodFn orig = g_origBulletHitLs.load(std::memory_order_acquire);
    if (!orig) {
        return E_FAIL;
    }
    if (self != nullptr && TrySubmitBulletHitVfx(self, /*isLandscape=*/true)) {
        ScopedVfxVanillaTag vfxTag(GetRenderPassBridgeClient(), true);
        return orig(self);
    }
    return orig(self);
}

HRESULT __fastcall HookedWeatherRainRender(void* self, void* /*edx*/) {
    RenderVoidMethodFn orig = g_origWeatherRainRender.load(std::memory_order_acquire);
    if (!orig) {
        return E_FAIL;
    }
    if (self != nullptr &&
        g_installed.load(std::memory_order_acquire) &&
        TrySubmitWeatherVfxWithClient(
            self,
            GetObservedLandscapeWorld(),
            g_vfxWeatherEnabled.load(std::memory_order_acquire),
            GetRenderPassBridgeClient())) {
        ScopedVfxVanillaTag vfxTag(GetRenderPassBridgeClient(), true);
        return orig(self);
    }
    return orig(self);
}

HRESULT __fastcall HookedFallbackEx01Render(void* self, void* /*edx*/) {
    RenderVoidMethodFn orig = g_origFallbackEx01.load(std::memory_order_acquire);
    if (!orig) {
        return E_FAIL;
    }
    if (self != nullptr && TrySubmitEx01Vfx(self)) {
        ScopedVfxVanillaTag vfxTag(GetRenderPassBridgeClient(), true);
        return orig(self);
    }
    return orig(self);
}

HRESULT __fastcall HookedFallbackFireShape01Render(void* self, void* /*edx*/) {
    RenderVoidMethodFn orig = g_origFallbackFireShape01.load(std::memory_order_acquire);
    if (!orig) {
        return E_FAIL;
    }
    if (self != nullptr && TrySubmitFireShape01Vfx(self)) {
        ScopedVfxVanillaTag vfxTag(GetRenderPassBridgeClient(), true);
        return orig(self);
    }
    return orig(self);
}

HRESULT __fastcall HookedFallbackParticleWrapperRender(void* self, void* /*edx*/) {
    RenderVoidMethodFn orig = g_origFallbackParticleWrapper.load(std::memory_order_acquire);
    if (!orig) {
        return E_FAIL;
    }
    const uintptr_t base = g_moduleBase.load(std::memory_order_acquire);
    if (self != nullptr && TrySubmitParticleWrapperVfx(self, base)) {
        ScopedVfxVanillaTag vfxTag(GetRenderPassBridgeClient(), true);
        return orig(self);
    }
    return orig(self);
}

void __fastcall HookedFallbackWeaponFlashToggle(void* self, void* /*edx*/) {
    VoidMethodFn orig = g_origFallbackWeaponFlash.load(std::memory_order_acquire);
    if (!orig) {
        return;
    }
    orig(self);
    if (!self) {
        return;
    }
    float worldPos[3]{};
    if (ExtractWeaponFlashActivePosition(self, worldPos)) {
        QueueWeaponFlashVfxOnActivation(self, worldPos);
    }
}

void OnPreWorldGeometryEndVfx(dx7_bridge::SceneMode mode) noexcept {
    if (!g_installed.load(std::memory_order_acquire)) {
        return;
    }
    if (mode != dx7_bridge::SceneMode::Mission) {
        ClearVfxBridgeRuntimeCaches();
        return;
    }
    FlushPendingWeaponFlashVfxEvents(GetRenderPassBridgeClient());
}

void OnMissionLifecycleChangeVfx(void* previousMission, void* currentMission) {
    if (previousMission != currentMission) {
        ClearVfxBridgeRuntimeCaches();
    }
}

} // namespace

VfxParticleClassification ClassifyVfxParticleVtableRva(uint32_t vtableRva) noexcept {
    switch (vtableRva) {
        case kVfxVtableRvaExpPart01:
            return {VfxParticleClass::ExpPart01, "exppart01", kClassHashExpPart01, false};
        case kVfxVtableRvaExpSmoke01:
            return {VfxParticleClass::ExpSmoke01, "expsmoke01", kClassHashExpSmoke01, false};
        case kVfxVtableRvaExplosionJunk:
            return {VfxParticleClass::ExplosionJunk, "explosionjunk", kClassHashExplosionJunk, false};
        case kVfxVtableRvaShellHit:
            return {VfxParticleClass::ShellHit, "shellhit", kClassHashShellHit, false};
        case kVfxVtableRvaFire01:
            return {VfxParticleClass::Fire01, "fire01", kClassHashFire01, true};
        case kVfxVtableRvaFlameThrower:
            return {VfxParticleClass::FlameThrower, "flamethrower", kClassHashFlameThrower, true};
        case kVfxVtableRvaRocketSmoke1:
        case kVfxVtableRvaRocketSmoke2:
            return {VfxParticleClass::RocketSmoke, "rocketsmoke", kClassHashRocketSmoke, true};
        case kVfxVtableRvaSmoke01:
            return {VfxParticleClass::Smoke01, "smoke01", kClassHashSmoke01, true};
        case kVfxVtableRvaSmoke03:
            return {VfxParticleClass::Smoke03, "smoke03", kClassHashSmoke03, true};
        case kVfxVtableRvaGasCloud:
            return {VfxParticleClass::GasCloud, "gascloud", kClassHashGasCloud, true};
        case kVfxVtableRvaVehicleSmoke01:
            return {VfxParticleClass::VehicleSmoke01, "vehiclesmoke01", kClassHashVehicleSmoke01, true};
        case kVfxVtableRvaVehicleSmoke02:
            return {VfxParticleClass::VehicleSmoke02, "vehiclesmoke02", kClassHashVehicleSmoke02, true};
        case kVfxVtableRvaBloodSplash:
            return {VfxParticleClass::BloodSplash, "bloodsplash", kClassHashBloodSplash, false};
        case kVfxVtableRvaFlyingJunk:
            return {VfxParticleClass::FlyingJunk, "flyingjunk", kClassHashFlyingJunk, false};
        default:
            return {};
    }
}

bool IsTracerColorUnborn(uint32_t diffuseArgb) noexcept {
    const uint32_t r = (diffuseArgb >> 16u) & 0xFFu;
    const uint32_t b = diffuseArgb & 0xFFu;
    return b > (r + 40u);
}

uint32_t ClassifyTracerClassIdHash(uint32_t diffuseArgb) noexcept {
    return IsTracerColorUnborn(diffuseArgb) ? kClassHashTracerUnborn : kClassHashTracerAmmo;
}

uint64_t MakeVfxOneShotEventKey(const void* fxPtr, uint32_t startTime) noexcept {
    const uint64_t key =
        static_cast<uint64_t>(reinterpret_cast<uintptr_t>(fxPtr)) ^
        (static_cast<uint64_t>(startTime) << 32u);
    return (key != 0u) ? key : 1u;
}

bool BuildEx01VfxEvent(const void* fxPtr, BwDx7VfxEvent& outEvent) noexcept {
    std::memset(&outEvent, 0, sizeof(outEvent));
    RawQuadFxSnapshot snap{};
    if (!SafeReadQuadFxSnapshotSeh(fxPtr, /*readFireScale=*/false, snap)) {
        return false;
    }
    if (snap.endTime > snap.startTime) {
        if (snap.curTime <= snap.startTime || snap.curTime > snap.endTime) {
            return false;
        }
    }

    float center[3]{};
    float halfDiag = 0.0f;
    if (!ComputeQuadCenterAndHalfDiag(snap.quadVerts, center, halfDiag)) {
        return false;
    }
    if (halfDiag <= 0.05f) {
        return false;
    }

    outEvent.structSize = sizeof(BwDx7VfxEvent);
    outEvent.eventKey = MakeVfxOneShotEventKey(fxPtr, snap.startTime);
    outEvent.classIdHash = kClassHashEx01;
    outEvent.flags = 0u;
    outEvent.origin[0] = center[0];
    outEvent.origin[1] = center[1];
    outEvent.origin[2] = center[2];
    outEvent.forward[0] = 0.0f;
    outEvent.forward[1] = 0.0f;
    outEvent.forward[2] = 1.0f;
    outEvent.scale = std::clamp(halfDiag, 0.25f, 25.0f);
    outEvent.startTimeSec = static_cast<float>(snap.startTime) * 0.001f;
    outEvent.colorRgb = 0u;
    return true;
}

bool BuildFireShape01VfxEmitter(const void* fxPtr, BwDx7VfxEmitter& outEmitter) noexcept {
    std::memset(&outEmitter, 0, sizeof(outEmitter));
    RawQuadFxSnapshot snap{};
    if (!SafeReadQuadFxSnapshotSeh(fxPtr, /*readFireScale=*/true, snap)) {
        return false;
    }
    if (snap.curTime <= snap.startTime || snap.curTime > snap.endTime) {
        return false;
    }

    float center[3] = {0.0f, 0.0f, 0.0f};
    bool hasCenter = false;
    if (snap.vtableAddr != 0u) {
        hasCenter = SafeTransformPointHierarchySeh(fxPtr, center);
    }
    if (!hasCenter) {
        float halfDiag = 0.0f;
        if (!ComputeQuadCenterAndHalfDiag(snap.quadVerts, center, halfDiag) || halfDiag <= 0.005f) {
            return false;
        }
    }

    const uint64_t emitterKey = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(fxPtr));
    if (emitterKey == 0u) {
        return false;
    }

    const float safeScale = (std::isfinite(snap.scale) && snap.scale > 0.0f)
        ? std::clamp(snap.scale, 0.25f, 10.0f)
        : 1.0f;

    outEmitter.structSize = sizeof(BwDx7VfxEmitter);
    outEmitter.emitterKey = emitterKey;
    outEmitter.classIdHash = kClassHashFireShape01;
    outEmitter.flags = 0u;
    outEmitter.origin[0] = center[0];
    outEmitter.origin[1] = center[1];
    outEmitter.origin[2] = center[2];
    outEmitter.endPos[0] = center[0];
    outEmitter.endPos[1] = center[1];
    outEmitter.endPos[2] = center[2];
    outEmitter.forward[0] = 0.0f;
    outEmitter.forward[1] = 0.0f;
    outEmitter.forward[2] = 1.0f;
    outEmitter.scale = safeScale;
    outEmitter.colorRgb = 0u;
    return true;
}

bool BuildBulletHitVfxEvent(const void* fxPtr, bool isLandscape, BwDx7VfxEvent& outEvent) noexcept {
    std::memset(&outEvent, 0, sizeof(outEvent));
    RawQuadFxSnapshot snap{};
    if (!SafeReadQuadFxSnapshotSeh(fxPtr, /*readFireScale=*/false, snap)) {
        return false;
    }
    if (snap.curTime <= snap.startTime || snap.curTime > snap.endTime) {
        return false;
    }

    float center[3]{};
    float halfDiag = 0.0f;
    if (!ComputeQuadCenterAndHalfDiag(snap.quadVerts, center, halfDiag)) {
        return false;
    }
    if (halfDiag <= 0.005f) {
        return false;
    }

    outEvent.structSize = sizeof(BwDx7VfxEvent);
    outEvent.eventKey = MakeVfxOneShotEventKey(fxPtr, snap.startTime);
    outEvent.classIdHash = isLandscape ? kClassHashBulletHitLs : kClassHashBulletHit;
    outEvent.flags = 0u;
    outEvent.origin[0] = center[0];
    outEvent.origin[1] = center[1];
    outEvent.origin[2] = center[2];
    outEvent.forward[0] = 0.0f;
    outEvent.forward[1] = 0.0f;
    outEvent.forward[2] = 1.0f;
    outEvent.scale = std::clamp(halfDiag, 0.6f, 2.0f);
    outEvent.startTimeSec = static_cast<float>(snap.startTime) * 0.001f;
    outEvent.colorRgb = 0u;
    return true;
}

bool BuildTracerAmmoVfxEmitter(const void* fxPtr, BwDx7VfxEmitter& outEmitter) noexcept {
    std::memset(&outEmitter, 0, sizeof(outEmitter));
    RawTracerSnapshot snap{};
    if (!SafeReadTracerSnapshotSeh(fxPtr, snap)) {
        return false;
    }
    if (!IsFinite3(snap.p0) || !IsFinite3(snap.p1)) {
        return false;
    }

    const float delta[3] = {
        snap.p1[0] - snap.p0[0],
        snap.p1[1] - snap.p0[1],
        snap.p1[2] - snap.p0[2],
    };
    float fwd[3]{};
    if (!Normalize3(delta, fwd)) {
        return false;
    }

    const uint64_t emitterKey = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(fxPtr));
    if (emitterKey == 0u) {
        return false;
    }

    const float scale = (std::isfinite(snap.width) && snap.width > 0.01f)
        ? std::clamp(snap.width / 0.22f, 0.5f, 3.0f)
        : 1.0f;
    const uint32_t rawRgb = snap.diffuse & 0x00FFFFFFu;

    outEmitter.structSize = sizeof(BwDx7VfxEmitter);
    outEmitter.emitterKey = emitterKey;
    outEmitter.classIdHash = ClassifyTracerClassIdHash(snap.diffuse);
    outEmitter.flags =
        dx7_bridge::kVfxFlagHasEndPos |
        dx7_bridge::kVfxFlagHasForward |
        dx7_bridge::kVfxFlagHasColorRgb;
    outEmitter.origin[0] = snap.p0[0];
    outEmitter.origin[1] = snap.p0[1];
    outEmitter.origin[2] = snap.p0[2];
    outEmitter.endPos[0] = snap.p1[0];
    outEmitter.endPos[1] = snap.p1[1];
    outEmitter.endPos[2] = snap.p1[2];
    outEmitter.forward[0] = fwd[0];
    outEmitter.forward[1] = fwd[1];
    outEmitter.forward[2] = fwd[2];
    outEmitter.scale = scale;
    outEmitter.colorRgb = (rawRgb != 0u) ? rawRgb : 0x00FFFFFFu;
    return true;
}

bool BuildParticleWrapperVfxEvent(
    VfxParticleClassification cls,
    const void* fxPtr,
    const void* particleSystemPtr,
    BwDx7VfxEvent& outEvent
) noexcept {
    std::memset(&outEvent, 0, sizeof(outEvent));
    if (cls.kind == VfxParticleClass::None || cls.isSustained || cls.classIdHash == 0u) {
        return false;
    }

    const bool readBaseSmokeParams = IsWave2BOneShotClass(cls.kind);
    RawParticleSummary sum{};
    if (!SafeSummarizeParticleSystemSeh(fxPtr, particleSystemPtr, /*needLeadParticle=*/false, readBaseSmokeParams, sum)) {
        return false;
    }

    float scale = 1.0f;
    if (readBaseSmokeParams && sum.hasBaseSmokeParams &&
        std::isfinite(sum.effectSize) && sum.effectSize > 0.05f) {
        scale = std::clamp(sum.effectSize, 0.5f, 2.2f);
    }

    outEvent.structSize = sizeof(BwDx7VfxEvent);
    outEvent.eventKey = MakeVfxOneShotEventKey(fxPtr, sum.startTime);
    outEvent.classIdHash = cls.classIdHash;
    outEvent.flags = 0u;
    outEvent.origin[0] = sum.centroid[0];
    outEvent.origin[1] = sum.centroid[1];
    outEvent.origin[2] = sum.centroid[2];
    outEvent.forward[0] = 0.0f;
    outEvent.forward[1] = 0.0f;
    outEvent.forward[2] = 1.0f;
    outEvent.scale = scale;
    outEvent.startTimeSec = static_cast<float>(sum.startTime) * 0.001f;
    outEvent.colorRgb = 0u;
    return true;
}

bool BuildParticleWrapperVfxEmitter(
    VfxParticleClassification cls,
    const void* fxPtr,
    const void* particleSystemPtr,
    BwDx7VfxEmitter& outEmitter
) noexcept {
    std::memset(&outEmitter, 0, sizeof(outEmitter));
    if (cls.kind == VfxParticleClass::None || !cls.isSustained || cls.classIdHash == 0u) {
        return false;
    }

    const uint64_t emitterKey = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(fxPtr));
    if (emitterKey == 0u) {
        return false;
    }

    const bool isWave2BSustained = IsWave2BSustainedClass(cls.kind);
    const bool needLead =
        (cls.kind == VfxParticleClass::RocketSmoke) ||
        (cls.kind == VfxParticleClass::FlameThrower) ||
        isWave2BSustained;
    RawParticleSummary sum{};
    if (!SafeSummarizeParticleSystemSeh(fxPtr, particleSystemPtr, needLead, isWave2BSustained, sum)) {
        return false;
    }

    outEmitter.structSize = sizeof(BwDx7VfxEmitter);
    outEmitter.emitterKey = emitterKey;
    outEmitter.classIdHash = cls.classIdHash;
    outEmitter.flags = 0u;
    outEmitter.forward[0] = 0.0f;
    outEmitter.forward[1] = 0.0f;
    outEmitter.forward[2] = 1.0f;
    outEmitter.scale = 1.0f;
    outEmitter.colorRgb = 0u;

    if (cls.kind == VfxParticleClass::RocketSmoke) {
        const float* leadPos = sum.hasYoungest ? sum.youngestPos : sum.centroid;
        outEmitter.origin[0] = leadPos[0];
        outEmitter.origin[1] = leadPos[1];
        outEmitter.origin[2] = leadPos[2];
        const float travel[3] = {
            leadPos[0] - sum.centroid[0],
            leadPos[1] - sum.centroid[1],
            leadPos[2] - sum.centroid[2],
        };
        float fwd[3]{};
        if (Normalize3(travel, fwd)) {
            outEmitter.forward[0] = fwd[0];
            outEmitter.forward[1] = fwd[1];
            outEmitter.forward[2] = fwd[2];
            outEmitter.flags |= dx7_bridge::kVfxFlagHasForward;
        }
    } else if (cls.kind == VfxParticleClass::FlameThrower) {
        const float* nozzlePos = sum.hasYoungest ? sum.youngestPos : sum.centroid;
        outEmitter.origin[0] = nozzlePos[0];
        outEmitter.origin[1] = nozzlePos[1];
        outEmitter.origin[2] = nozzlePos[2];
        const float jetDir[3] = {
            sum.centroid[0] - nozzlePos[0],
            sum.centroid[1] - nozzlePos[1],
            sum.centroid[2] - nozzlePos[2],
        };
        float fwd[3]{};
        if (Normalize3(jetDir, fwd) || (sum.hasYoungest && Normalize3(sum.youngestTangent, fwd))) {
            outEmitter.forward[0] = fwd[0];
            outEmitter.forward[1] = fwd[1];
            outEmitter.forward[2] = fwd[2];
            outEmitter.flags |= dx7_bridge::kVfxFlagHasForward;
        }
    } else if (isWave2BSustained) {
        const float* emitPos = sum.hasYoungest ? sum.youngestPos : sum.centroid;
        outEmitter.origin[0] = emitPos[0];
        outEmitter.origin[1] = emitPos[1];
        outEmitter.origin[2] = emitPos[2];
        if (sum.hasBaseSmokeParams && std::isfinite(sum.effectSize) && sum.effectSize > 0.05f) {
            outEmitter.scale = std::clamp(sum.effectSize, 0.45f, 2.5f);
        } else {
            outEmitter.scale = 1.0f;
        }
        if (AllowsWave2BBaseSmokeTint(cls.kind) &&
            sum.hasBaseSmokeParams &&
            sum.effectColorRgb != 0u &&
            sum.effectColorRgb <= 0x00FFFFFFu) {
            const uint32_t r = (sum.effectColorRgb >> 16u) & 0xFFu;
            const uint32_t g = (sum.effectColorRgb >> 8u) & 0xFFu;
            const uint32_t b = sum.effectColorRgb & 0xFFu;
            const uint32_t maxCh = std::max(r, std::max(g, b));
            if (maxCh >= kWave2BMinTintChannel) {
                outEmitter.colorRgb = sum.effectColorRgb;
                outEmitter.flags |= dx7_bridge::kVfxFlagHasColorRgb;
            }
        }
    } else {
        outEmitter.origin[0] = sum.centroid[0];
        outEmitter.origin[1] = sum.centroid[1];
        outEmitter.origin[2] = sum.centroid[2];
        outEmitter.scale = std::clamp(0.85f + sum.spread * 0.20f, 0.75f, 2.5f);
    }

    outEmitter.endPos[0] = outEmitter.origin[0];
    outEmitter.endPos[1] = outEmitter.origin[1];
    outEmitter.endPos[2] = outEmitter.origin[2];
    return true;
}

bool BuildWeaponFlashVfxEvent(
    const void* weaponPtr,
    uint32_t shotSequence,
    const float worldPos[3],
    BwDx7VfxEvent& outEvent
) noexcept {
    std::memset(&outEvent, 0, sizeof(outEvent));
    if (!weaponPtr || !worldPos || !IsFinite3(worldPos)) {
        return false;
    }

    outEvent.structSize = sizeof(BwDx7VfxEvent);
    outEvent.eventKey = MakeVfxOneShotEventKey(weaponPtr, shotSequence);
    outEvent.classIdHash = kClassHashWeaponFlash;
    outEvent.flags = 0u;
    outEvent.origin[0] = worldPos[0];
    outEvent.origin[1] = worldPos[1];
    outEvent.origin[2] = worldPos[2];
    outEvent.forward[0] = 0.0f;
    outEvent.forward[1] = 0.0f;
    outEvent.forward[2] = 1.0f;
    outEvent.scale = 0.65f; // Maps to muzzle_rifle in [0.0, 0.75) by default.
    outEvent.startTimeSec = 0.0f;
    outEvent.colorRgb = 0u;
    return true;
}

bool BuildWeatherState(
    const void* weatherFxPtr,
    const void* landscapeWorld,
    BwDx7WeatherState& outState
) noexcept {
    std::memset(&outState, 0, sizeof(outState));
    RawWeatherFxSnapshot snap{};
    if (!SafeReadWeatherFxSnapshotSeh(weatherFxPtr, snap)) {
        return false;
    }

    const float windSec[3] = {
        snap.velPerMs[0] * 1000.0f,
        snap.velPerMs[1] * 1000.0f,
        snap.velPerMs[2] * 1000.0f,
    };
    if (!IsFinite3(windSec)) {
        return false;
    }

    outState.structSize = sizeof(BwDx7WeatherState);
    outState.weatherType = (snap.isStreakMode != 0u)
        ? dx7_bridge::kWeatherTypeRain
        : dx7_bridge::kWeatherTypeSnow;
    outState.flags = dx7_bridge::kWeatherFlagHasWindVel;
    outState.intensity = std::clamp(static_cast<float>(snap.dropCount) / 1000.0f, 0.35f, 1.5f);
    outState.windVel[0] = windSec[0];
    outState.windVel[1] = windSec[1];
    outState.windVel[2] = windSec[2];
    outState.terrainCenterX = snap.center[0];
    outState.terrainCenterY = snap.center[1];
    outState.terrainHalfExtent = dx7_bridge::kWeatherDefaultTerrainHalfExtent;
    outState.terrainFallbackZ = 0.0f;

    if (landscapeWorld != nullptr) {
        (void)SafeSampleWeatherTerrainGridSeh(landscapeWorld, outState);
    }
    return true;
}

bool TrySubmitWeatherVfxWithClient(
    void* self,
    const void* landscapeWorld,
    bool vfxWeatherEnabled,
    RenderPassBridgeClient& bridge
) noexcept {
    if (!self || !vfxWeatherEnabled) {
        return false;
    }
    if (!IsVfxBridgeMissionActive(bridge)) {
        return false;
    }
    BwDx7WeatherState state{};
    if (!BuildWeatherState(self, landscapeWorld, state)) {
        return false;
    }
    return bridge.SubmitWeather(state);
}

bool IsWeaponOwnerVisibleToPlayer(const void* weaponPtr, const void* playerLibrary) noexcept {
    if (!weaponPtr || !playerLibrary) {
        return false;
    }
    __try {
        const void* const localPlayer = ResolveLocalPlayer(playerLibrary);
        if (!localPlayer) {
            return false;
        }

        const auto* const weaponBytes = static_cast<const uint8_t*>(weaponPtr);
        const void* owner = nullptr;
        std::memcpy(&owner, weaponBytes + kVfxWeaponOwnerOffset, sizeof(owner));
        if (!owner) {
            return false;
        }

        const void* visObj = owner;
        const auto* const ownerBytes = static_cast<const uint8_t*>(owner);
        uint32_t classType = 0u;
        std::memcpy(&classType, ownerBytes + kVfxBasicObjClassTypeOffset, sizeof(classType));
        if (classType == kVfxBasicObjClassTypeChar) {
            const void* boardedVeh = nullptr;
            std::memcpy(&boardedVeh, ownerBytes + kVfxCharBoardedVehicleOffset, sizeof(boardedVeh));
            if (boardedVeh != nullptr) {
                visObj = boardedVeh;
            }
        }

        const auto* const visBytes = static_cast<const uint8_t*>(visObj);
        uint8_t isActive = 0u;
        uint8_t isVisible = 0u;
        std::memcpy(&isActive, visBytes + kVfxBasicObjActiveFlagOffset, sizeof(isActive));
        std::memcpy(&isVisible, visBytes + kVfxBasicObjVisibleFlagOffset, sizeof(isVisible));
        if (isActive == 0u || isVisible == 0u) {
            return false;
        }

        RetailVisibilityList visList{};
        std::memcpy(&visList, visBytes + kVfxBasicObjVisibilityListOffset, sizeof(visList));
        if (!VisibilityListContains(&visList, localPlayer)) {
            return false;
        }

        const void* renderItem = nullptr;
        std::memcpy(&renderItem, visBytes + kVfxBasicObjRenderItemOffset, sizeof(renderItem));
        if (!renderItem) {
            return false;
        }

        float fadeAlpha = 0.0f;
        std::memcpy(
            &fadeAlpha,
            static_cast<const uint8_t*>(renderItem) + kVfxRenderItemFadeAlphaOffset,
            sizeof(fadeAlpha)
        );
        if (!std::isfinite(fadeAlpha) || fadeAlpha <= kVfxMinVisibleFadeAlpha) {
            return false;
        }

        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool TrySubmitEx01VfxWithClient(void* self, RenderPassBridgeClient& bridge) noexcept {
    if (!self || !IsVfxBridgeMissionActive(bridge)) {
        return false;
    }

    RawQuadFxSnapshot snap{};
    if (!SafeReadQuadFxSnapshotSeh(self, /*readFireScale=*/false, snap)) {
        return false;
    }

    // Retail Combo::Render invokes Ex01::Render even after curTime > endTime while a longer-lived
    // sibling keeps the Combo alive, and Ex01::Render does not early-out on curTime > endTime.
    // Keep already-handled Ex01 instances tagged so their lingering final UV frame never pops back
    // into Pass B, without spawning a late explosion for never-seen expired instances.
    if (snap.endTime > snap.startTime && snap.curTime > snap.endTime) {
        const uint64_t eventKey = MakeVfxOneShotEventKey(self, snap.startTime);
        return HasHandledEx01Key(eventKey);
    }

    BwDx7VfxEvent evt{};
    if (!BuildEx01VfxEvent(self, evt)) {
        return false;
    }
    if (bridge.SubmitVfxEvent(evt)) {
        RecordHandledEx01Key(evt.eventKey);
        return true;
    }
    return false;
}

bool TrySubmitEx01Vfx(void* self) noexcept {
    if (!self || !g_installed.load(std::memory_order_acquire)) {
        return false;
    }
    return TrySubmitEx01VfxWithClient(self, GetRenderPassBridgeClient());
}

bool TrySubmitFireShape01Vfx(void* self) noexcept {
    if (!self || !g_installed.load(std::memory_order_acquire)) {
        return false;
    }
    RenderPassBridgeClient& bridge = GetRenderPassBridgeClient();
    if (!IsVfxBridgeMissionActive(bridge)) {
        return false;
    }
    BwDx7VfxEmitter emitter{};
    if (!BuildFireShape01VfxEmitter(self, emitter)) {
        return false;
    }
    return bridge.SubmitVfxEmitter(emitter);
}

bool TrySubmitParticleWrapperVfx(void* self, uintptr_t moduleBase) noexcept {
    if (!self || !g_installed.load(std::memory_order_acquire)) {
        return false;
    }
    RenderPassBridgeClient& bridge = GetRenderPassBridgeClient();
    if (!IsVfxBridgeMissionActive(bridge)) {
        return false;
    }

    uintptr_t vtableAddr = 0u;
    if (!SafeReadVtableAddrSeh(self, vtableAddr) || vtableAddr <= moduleBase) {
        return false;
    }

    const uint32_t vtableRva = static_cast<uint32_t>(vtableAddr - moduleBase);
    const VfxParticleClassification cls = ClassifyVfxParticleVtableRva(vtableRva);
    if (cls.kind == VfxParticleClass::None) {
        return false;
    }

    const void* particleSys = static_cast<const uint8_t*>(self) + kParticleWrapperSystemOffset;
    if (cls.isSustained) {
        BwDx7VfxEmitter emitter{};
        if (!BuildParticleWrapperVfxEmitter(cls, self, particleSys, emitter)) {
            return false;
        }
        return bridge.SubmitVfxEmitter(emitter);
    }

    BwDx7VfxEvent evt{};
    if (!BuildParticleWrapperVfxEvent(cls, self, particleSys, evt)) {
        return false;
    }
    return bridge.SubmitVfxEvent(evt);
}

bool EnqueueValidatedWeaponFlashVfxAt(
    const void* weaponPtr,
    const float worldPos[3],
    uint64_t nowMs
) noexcept {
    if (!weaponPtr || !worldPos || !IsFinite3(worldPos)) {
        return false;
    }
    const uint32_t seq = g_weaponFlashShotSeq.fetch_add(1u, std::memory_order_relaxed) + 1u;
    std::lock_guard<std::mutex> lock(g_weaponFlashMutex);
    if (g_pendingWeaponFlashes.size() >= kMaxPendingWeaponFlashes) {
        g_pendingWeaponFlashes.erase(g_pendingWeaponFlashes.begin());
    }
    PendingWeaponFlashVfx item{};
    item.weaponPtr = weaponPtr;
    item.shotSequence = seq;
    std::memcpy(item.pos, worldPos, sizeof(item.pos));
    item.queuedMs = nowMs;
    g_pendingWeaponFlashes.push_back(item);
    return true;
}

bool QueueWeaponFlashVfxWithPlayerLibraryAt(
    const void* weaponPtr,
    const void* playerLibrary,
    const float worldPos[3],
    uint64_t nowMs
) noexcept {
    if (!weaponPtr || !worldPos || !IsFinite3(worldPos)) {
        return false;
    }
    if (!IsWeaponOwnerVisibleToPlayer(weaponPtr, playerLibrary)) {
        return false;
    }
    return EnqueueValidatedWeaponFlashVfxAt(weaponPtr, worldPos, nowMs);
}

void QueueWeaponFlashVfxOnActivation(const void* weaponPtr, const float worldPos[3]) noexcept {
    if (!weaponPtr || !worldPos || !IsFinite3(worldPos) || !g_installed.load(std::memory_order_acquire)) {
        return;
    }
    // Strict Fog-of-War guard: WeaponFlashToggle (0x5E4B70) runs during Mission::Tick for all
    // weapons on the map, including hidden enemies in FoW. Evaluate visibility synchronously
    // while weaponPtr is live and fail closed unless owner is visible.
    const uintptr_t playerLibSlot = g_playerLibrarySlotAddr.load(std::memory_order_acquire);
    if (!SafeIsWeaponOwnerVisibleFromSlotSeh(weaponPtr, playerLibSlot)) {
        return;
    }
    (void)EnqueueValidatedWeaponFlashVfxAt(weaponPtr, worldPos, GetTickCount64());
}

void FlushPendingWeaponFlashVfxEventsAt(RenderPassBridgeClient& bridge, uint64_t nowMs) noexcept {
    std::vector<PendingWeaponFlashVfx> local;
    {
        std::lock_guard<std::mutex> lock(g_weaponFlashMutex);
        if (g_pendingWeaponFlashes.empty()) {
            return;
        }
        local.swap(g_pendingWeaponFlashes);
    }

    if (!IsVfxBridgeMissionActive(bridge)) {
        return;
    }

    const uint64_t handledExpireMs =
        (nowMs <= (UINT64_MAX - kVfxWeaponFlashTtlMs))
            ? (nowMs + kVfxWeaponFlashTtlMs)
            : UINT64_MAX;

    for (const PendingWeaponFlashVfx& item : local) {
        // Drop stale flashes queued before a stall/minimize without ever dereferencing
        // item.weaponPtr (FoW visibility was already evaluated synchronously at Tick time).
        if (nowMs < item.queuedMs || (nowMs - item.queuedMs) >= kVfxWeaponFlashTtlMs) {
            continue;
        }
        BwDx7VfxEvent evt{};
        if (!BuildWeaponFlashVfxEvent(item.weaponPtr, item.shotSequence, item.pos, evt)) {
            continue;
        }
        if (bridge.SubmitVfxEvent(evt)) {
            std::lock_guard<std::mutex> lock(g_weaponFlashMutex);
            if (g_vfxHandledWeaponFlashes.size() >= kMaxPendingWeaponFlashes &&
                g_vfxHandledWeaponFlashes.find(item.weaponPtr) == g_vfxHandledWeaponFlashes.end()) {
                for (auto it = g_vfxHandledWeaponFlashes.begin(); it != g_vfxHandledWeaponFlashes.end();) {
                    if (nowMs >= it->second) {
                        it = g_vfxHandledWeaponFlashes.erase(it);
                    } else {
                        ++it;
                    }
                }
                if (g_vfxHandledWeaponFlashes.size() >= kMaxPendingWeaponFlashes) {
                    g_vfxHandledWeaponFlashes.erase(g_vfxHandledWeaponFlashes.begin());
                }
            }
            g_vfxHandledWeaponFlashes[item.weaponPtr] = handledExpireMs;
        }
    }
}

void FlushPendingWeaponFlashVfxEvents(RenderPassBridgeClient& bridge) noexcept {
    FlushPendingWeaponFlashVfxEventsAt(bridge, GetTickCount64());
}

bool WasWeaponFlashHandledByVfx(const void* weaponPtr, uint64_t nowMs) noexcept {
    if (!weaponPtr || !g_installed.load(std::memory_order_acquire)) {
        return false;
    }
    std::lock_guard<std::mutex> lock(g_weaponFlashMutex);
    const auto it = g_vfxHandledWeaponFlashes.find(weaponPtr);
    if (it == g_vfxHandledWeaponFlashes.end()) {
        return false;
    }
    if (nowMs >= it->second) {
        g_vfxHandledWeaponFlashes.erase(it);
        return false;
    }
    return true;
}

void ClearVfxBridgeRuntimeCaches() noexcept {
    {
        std::lock_guard<std::mutex> lock(g_weaponFlashMutex);
        g_pendingWeaponFlashes.clear();
        g_vfxHandledWeaponFlashes.clear();
    }
    {
        std::lock_guard<std::mutex> lock(g_handledEx01Mutex);
        std::memset(g_handledEx01Ring, 0, sizeof(g_handledEx01Ring));
        g_handledEx01Cursor = 0u;
        g_handledEx01Count = 0u;
    }
}

bool IsVfxBridgeInstalled() noexcept {
    return g_installed.load(std::memory_order_acquire);
}

bool InstallVfxBridgePatch(const Config& cfg) {
    if (!cfg.enabled || !cfg.graphics.hdContent) {
        return false;
    }

    bool expected = false;
    if (!g_installed.compare_exchange_strong(expected, true)) {
        return true;
    }

    void* const exeBase = GetModuleHandleW(nullptr);
    g_moduleBase.store(reinterpret_cast<uintptr_t>(exeBase), std::memory_order_release);

    // Resolve global PlayerLibrary slot for FoW-safe WeaponFlash owner visibility gating.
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
        BW_LOG_WARN("VfxBridge: PlayerLibrary slot unavailable; WeaponFlash VFX will fail closed for FoW safety.");
    }

    const auto tracerAmmoAddr =
        ScanModuleSectionUnique(exeBase, sig::kTracerAmmoRender.section, sig::kTracerAmmoRender.pattern);
    const auto bulletHitAddr =
        ScanModuleSectionUnique(exeBase, sig::kBulletHitRender.section, sig::kBulletHitRender.pattern);
    const auto bulletHitLsAddr =
        ScanModuleSectionUnique(exeBase, sig::kBulletHitLsRender.section, sig::kBulletHitLsRender.pattern);
    const auto weatherRainAddr =
        ScanModuleSectionUnique(exeBase, sig::kWeatherRainRender.section, sig::kWeatherRainRender.pattern);

    if (!tracerAmmoAddr || !bulletHitAddr || !bulletHitLsAddr) {
        BW_LOG_WARN(
            "VfxBridge: failed to resolve Wave 1 VFX signatures (TracerAmmo=%d, BulletHit=%d, BulletHitLS=%d).",
            tracerAmmoAddr.has_value() ? 1 : 0,
            bulletHitAddr.has_value() ? 1 : 0,
            bulletHitLsAddr.has_value() ? 1 : 0
        );
        g_moduleBase.store(0u, std::memory_order_release);
        g_installed.store(false, std::memory_order_release);
        return false;
    }

    const bool needFallbackSharedHooks = !IsDynamicLightsPatchInstalled();
    std::optional<uintptr_t> ex01Addr;
    std::optional<uintptr_t> fireShape01Addr;
    std::optional<uintptr_t> particleWrapperAddr;
    std::optional<uintptr_t> weaponFlashAddr;
    if (needFallbackSharedHooks) {
        ex01Addr = ScanModuleSectionUnique(exeBase, sig::kFxEx01Render.section, sig::kFxEx01Render.pattern);
        fireShape01Addr = ScanModuleSectionUnique(exeBase, sig::kFxFireShape01Render.section, sig::kFxFireShape01Render.pattern);
        particleWrapperAddr = ScanModuleSectionUnique(exeBase, sig::kFxParticleWrapperRender.section, sig::kFxParticleWrapperRender.pattern);
        weaponFlashAddr = ScanModuleSectionUnique(exeBase, sig::kWeaponFlashToggle.section, sig::kWeaponFlashToggle.pattern);
        if (!ex01Addr || !fireShape01Addr || !particleWrapperAddr || !weaponFlashAddr) {
            BW_LOG_WARN(
                "VfxBridge: failed to resolve fallback shared FX signatures "
                "(Ex01=%d, FireShape=%d, Particle=%d, Flash=%d).",
                ex01Addr.has_value() ? 1 : 0,
                fireShape01Addr.has_value() ? 1 : 0,
                particleWrapperAddr.has_value() ? 1 : 0,
                weaponFlashAddr.has_value() ? 1 : 0
            );
            g_moduleBase.store(0u, std::memory_order_release);
            g_installed.store(false, std::memory_order_release);
            return false;
        }
    }

    auto installOne = [](uintptr_t addr, void* detour, void*& targetSlot, auto& origAtomic, const char* label) -> bool {
        void* const target = reinterpret_cast<void*>(addr);
        void* orig = nullptr;
        const MH_STATUS createSt = MH_CreateHook(target, detour, &orig);
        if (createSt != MH_OK) {
            BW_LOG_ERROR("VfxBridge: MH_CreateHook(%s) failed: %d", label, static_cast<int>(createSt));
            return false;
        }
        targetSlot = target;
        using FnType = decltype(origAtomic.load());
        origAtomic.store(reinterpret_cast<FnType>(orig), std::memory_order_release);

        const MH_STATUS enableSt = MH_EnableHook(target);
        if (enableSt != MH_OK) {
            BW_LOG_ERROR("VfxBridge: MH_EnableHook(%s) failed: %d", label, static_cast<int>(enableSt));
            MH_RemoveHook(target);
            targetSlot = nullptr;
            origAtomic.store(nullptr, std::memory_order_release);
            return false;
        }
        return true;
    };

    ClearVfxBridgeRuntimeCaches();
    g_vfxWeatherEnabled.store(cfg.graphics.vfxWeather, std::memory_order_release);

    if (!installOne(*tracerAmmoAddr, reinterpret_cast<void*>(&HookedTracerAmmoRender), g_tracerAmmoTarget, g_origTracerAmmo, "TracerAmmo::Render") ||
        !installOne(*bulletHitAddr, reinterpret_cast<void*>(&HookedBulletHitRender), g_bulletHitTarget, g_origBulletHit, "BulletHit::Render") ||
        !installOne(*bulletHitLsAddr, reinterpret_cast<void*>(&HookedBulletHitLsRender), g_bulletHitLsTarget, g_origBulletHitLs, "BulletHitLS::Render")) {
        UninstallVfxBridgePatch();
        return false;
    }

    uintptr_t installedWeatherAddr = 0u;
    if (cfg.graphics.vfxWeather) {
        if (weatherRainAddr) {
            if (installOne(*weatherRainAddr, reinterpret_cast<void*>(&HookedWeatherRainRender), g_weatherRainTarget, g_origWeatherRainRender, "CDXAWeatherFX_Rain::Render")) {
                installedWeatherAddr = *weatherRainAddr;
            }
        } else {
            BW_LOG_WARN("VfxBridge: failed to resolve kWeatherRainRender; Wave 2 weather overhaul disabled (vanilla weather active).");
        }
    }

    if (needFallbackSharedHooks) {
        if (!installOne(*ex01Addr, reinterpret_cast<void*>(&HookedFallbackEx01Render), g_fallbackEx01Target, g_origFallbackEx01, "Ex01::Render(Vfx)") ||
            !installOne(*fireShape01Addr, reinterpret_cast<void*>(&HookedFallbackFireShape01Render), g_fallbackFireShape01Target, g_origFallbackFireShape01, "FireShape01::Render(Vfx)") ||
            !installOne(*particleWrapperAddr, reinterpret_cast<void*>(&HookedFallbackParticleWrapperRender), g_fallbackParticleWrapperTarget, g_origFallbackParticleWrapper, "ParticleWrapper::Render(Vfx)") ||
            !installOne(*weaponFlashAddr, reinterpret_cast<void*>(&HookedFallbackWeaponFlashToggle), g_fallbackWeaponFlashTarget, g_origFallbackWeaponFlash, "WeaponFlash::Toggle(Vfx)")) {
            UninstallVfxBridgePatch();
            return false;
        }
    }

    InstallMissionTracker();
    RegisterMissionLifecycleCallback(&OnMissionLifecycleChangeVfx);
    RegisterPreWorldGeometryEndCallback(&OnPreWorldGeometryEndVfx);

    BW_LOG_INFO(
        "VfxBridge: Wave 1+2 FX hooks active (TracerAmmo=0x%08X, BulletHit=0x%08X, BulletHitLS=0x%08X, WeatherRain=0x%08X, VfxWeather=%d, PlayerLibSlot=0x%08X, SharedViaDynLights=%d).",
        static_cast<unsigned>(*tracerAmmoAddr),
        static_cast<unsigned>(*bulletHitAddr),
        static_cast<unsigned>(*bulletHitLsAddr),
        static_cast<unsigned>(installedWeatherAddr),
        cfg.graphics.vfxWeather ? 1 : 0,
        static_cast<unsigned>(resolvedPlayerLibSlot),
        needFallbackSharedHooks ? 0 : 1
    );
    return true;
}

void UninstallVfxBridgePatch() {
    if (!g_installed.exchange(false)) {
        return;
    }

    UnregisterPreWorldGeometryEndCallback(&OnPreWorldGeometryEndVfx);
    UnregisterMissionLifecycleCallback(&OnMissionLifecycleChangeVfx);

    auto removeOne = [](void*& targetSlot, auto& origAtomic) {
        if (targetSlot) {
            MH_DisableHook(targetSlot);
            MH_RemoveHook(targetSlot);
            targetSlot = nullptr;
        }
        origAtomic.store(nullptr, std::memory_order_release);
    };

    removeOne(g_fallbackWeaponFlashTarget, g_origFallbackWeaponFlash);
    removeOne(g_fallbackParticleWrapperTarget, g_origFallbackParticleWrapper);
    removeOne(g_fallbackFireShape01Target, g_origFallbackFireShape01);
    removeOne(g_fallbackEx01Target, g_origFallbackEx01);
    removeOne(g_weatherRainTarget, g_origWeatherRainRender);
    removeOne(g_bulletHitLsTarget, g_origBulletHitLs);
    removeOne(g_bulletHitTarget, g_origBulletHit);
    removeOne(g_tracerAmmoTarget, g_origTracerAmmo);

    ClearVfxBridgeRuntimeCaches();
    g_vfxWeatherEnabled.store(false, std::memory_order_release);
    g_playerLibrarySlotAddr.store(0u, std::memory_order_release);
    g_moduleBase.store(0u, std::memory_order_release);
}

} // namespace bw
