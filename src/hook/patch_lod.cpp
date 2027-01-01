#include "hook/patch_lod.h"

#include "common/bw_aob.h"
#include "common/bw_logger.h"
#include "common/bw_memory.h"
#include "common/bw_signatures.h"
#include "hook/bw_game_state.h"

#include <MinHook.h>
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>

namespace bw {

namespace {

using ObjectGetActiveLodFn = void*(__thiscall*)(void* self);
using ObjectGetRenderLodFn = void*(__thiscall*)(void* self, float* outAlpha);

// Process-stable high threshold constant referenced by redirected terrain quadtree
// `fld dword ptr [disp32]` (replaces stock 25.0f when TerrainLod=0 so every visible
// quadtree node subdivides to maximum leaf depth while preserving frustum culling).
alignas(4) const float kTerrainLodDisabledThreshold = 1000000.0f;

std::atomic<bool> g_installed{false};

void* g_getActiveLodTarget = nullptr;
void* g_getRenderLodTarget = nullptr;
std::atomic<ObjectGetActiveLodFn> g_origGetActiveLod{nullptr};
std::atomic<ObjectGetRenderLodFn> g_origGetRenderLod{nullptr};

uintptr_t g_terrainLodDispAddr = 0;
uint32_t g_terrainLodOrigDisp = 0;
bool g_terrainLodPatched = false;

uintptr_t g_terrainBakeLimitImmAddr = 0;
bool g_terrainBakeLimitPatched = false;

template <typename T>
T ReadField(const void* base, size_t offset) noexcept {
    T val{};
    std::memcpy(&val, static_cast<const uint8_t*>(base) + offset, sizeof(T));
    return val;
}

template <typename T>
void WriteField(void* base, size_t offset, const T& val) noexcept {
    std::memcpy(static_cast<uint8_t*>(base) + offset, &val, sizeof(T));
}

bool HasValidLodSpan(const ObjectLodEntry* begin, const ObjectLodEntry* end) noexcept {
    if (!begin || !end || end <= begin) {
        return false;
    }
    const uintptr_t beginAddr = reinterpret_cast<uintptr_t>(begin);
    const uintptr_t endAddr = reinterpret_cast<uintptr_t>(end);
    const uintptr_t byteSpan = endAddr - beginAddr;
    if ((byteSpan % sizeof(ObjectLodEntry)) != 0u) {
        return false;
    }
    const size_t count = static_cast<size_t>(byteSpan / sizeof(ObjectLodEntry));
    return count >= 1u && count <= 32u;
}

void* __fastcall HookedObjectGetActiveLod(void* self, void* /*edx*/) {
    ObjectGetActiveLodFn orig = g_origGetActiveLod.load(std::memory_order_acquire);
    if (!orig) {
        return nullptr;
    }
    if (!self || QueryIsMultiplayerSession()) {
        return orig(self);
    }

    if (HasObjectForcedMeshOverride(self)) {
        return orig(self);
    }

    const auto* begin = ReadField<const ObjectLodEntry*>(self, k3dObjLodBeginOffset);
    const auto* end = ReadField<const ObjectLodEntry*>(self, k3dObjLodEndOffset);
    if (!HasValidLodSpan(begin, end)) {
        return orig(self);
    }

    const float cameraDist = ReadField<float>(self, k3dObjCameraDistOffset);
    const float outerMaxDist = (end - 1)->maxDist;
    if (std::isfinite(cameraDist) && std::isfinite(outerMaxDist) && cameraDist <= outerMaxDist) {
        const float zeroDist = 0.0f;
        WriteField(self, k3dObjCameraDistOffset, zeroDist);
        void* const result = orig(self);
        WriteField(self, k3dObjCameraDistOffset, cameraDist);
        return result;
    }

    return orig(self);
}

void* CallOrigGetRenderLod(void* self, float* outAlpha, void* userCtx) {
    auto orig = reinterpret_cast<ObjectGetRenderLodFn>(userCtx);
    if (!orig) {
        if (outAlpha) {
            *outAlpha = 1.0f;
        }
        return nullptr;
    }
    return orig(self, outAlpha);
}

void* __fastcall HookedObjectGetRenderLod(void* self, void* /*edx*/, float* outAlpha) {
    ObjectGetRenderLodFn orig = g_origGetRenderLod.load(std::memory_order_acquire);
    if (!orig) {
        if (outAlpha) {
            *outAlpha = 1.0f;
        }
        return nullptr;
    }
    return ResolveObjectRenderLodWithFallback(
        self,
        outAlpha,
        QueryIsMultiplayerSession(),
        &CallOrigGetRenderLod,
        reinterpret_cast<void*>(orig)
    );
}

} // namespace

bool HasObjectForcedMeshOverride(const void* obj3d) noexcept {
    if (!obj3d) {
        return false;
    }
    return ReadField<void*>(obj3d, k3dObjForcedMeshOffset) != nullptr;
}

void* ResolveObjectRenderLodWithFallback(
    void* self,
    float* outAlpha,
    bool isMultiplayer,
    ObjectRenderLodFallbackFn fallbackFn,
    void* userCtx
) noexcept {
    auto invokeFallback = [&]() -> void* {
        if (fallbackFn) {
            return fallbackFn(self, outAlpha, userCtx);
        }
        if (outAlpha) {
            *outAlpha = 1.0f;
        }
        return nullptr;
    };

    if (!self || isMultiplayer || HasObjectForcedMeshOverride(self)) {
        return invokeFallback();
    }

    const auto* begin = ReadField<const ObjectLodEntry*>(self, k3dObjLodBeginOffset);
    const auto* end = ReadField<const ObjectLodEntry*>(self, k3dObjLodEndOffset);
    if (!HasValidLodSpan(begin, end)) {
        return invokeFallback();
    }

    const float cameraDist = ReadField<float>(self, k3dObjCameraDistOffset);
    return SelectMaxDetailObjectLod(begin, end, cameraDist, outAlpha);
}

LodPatchPlan ComputeLodPatchPlan(const Config& cfg) noexcept {
    LodPatchPlan plan{};
    if (!cfg.enabled) {
        return plan;
    }
    plan.disableObjectLod = !cfg.graphics.objectLod;
    plan.disableTerrainLod = !cfg.graphics.terrainLod;
    plan.patchTerrainTileBakeLimit = plan.disableTerrainLod;
    return plan;
}

float ComputeObjectRenderLodFadeAlpha(float cameraDist, float outerMaxDist) noexcept {
    if (!std::isfinite(cameraDist) || !std::isfinite(outerMaxDist) || outerMaxDist <= 0.0f) {
        return 1.0f;
    }
    if (cameraDist > outerMaxDist) {
        return 0.0f;
    }
    const float fadeBand = outerMaxDist * 0.1f;
    if (fadeBand <= 0.0f) {
        return 1.0f;
    }
    const float alpha = 10.0f - (cameraDist / fadeBand);
    return std::clamp(alpha, 0.0f, 1.0f);
}

void* SelectMaxDetailObjectLod(
    const ObjectLodEntry* begin,
    const ObjectLodEntry* end,
    float cameraDist,
    float* outAlpha
) noexcept {
    if (outAlpha) {
        *outAlpha = 1.0f;
    }
    if (!HasValidLodSpan(begin, end)) {
        return nullptr;
    }
    if (!std::isfinite(cameraDist)) {
        return nullptr;
    }

    const float outerMaxDist = (end - 1)->maxDist;
    if (!std::isfinite(outerMaxDist) || cameraDist > outerMaxDist) {
        return nullptr;
    }

    void* const highestMesh = begin->mesh;
    if (!highestMesh) {
        return nullptr;
    }

    if (outAlpha) {
        *outAlpha = ComputeObjectRenderLodFadeAlpha(cameraDist, outerMaxDist);
    }
    return highestMesh;
}

bool VerifyTerrainLodFldSite(
    const uint8_t* fldBytes,
    size_t availableBytes,
    uint32_t expectedStockVa
) noexcept {
    if (!fldBytes || availableBytes < 6u) {
        return false;
    }
    if (fldBytes[0] != 0xD9u || fldBytes[1] != 0x05u) {
        return false;
    }
    uint32_t disp = 0;
    std::memcpy(&disp, fldBytes + 2u, sizeof(disp));
    return disp == expectedStockVa;
}

bool VerifyTerrainTileBakeLimitSite(
    const uint8_t* movBytes,
    size_t availableBytes
) noexcept {
    if (!movBytes || availableBytes < 10u) {
        return false;
    }
    static constexpr uint8_t kExpected[10] = {
        0xC7u, 0x86u, 0x18u, 0x0Cu, 0x00u, 0x00u,
        0x04u, 0x00u, 0x00u, 0x00u,
    };
    return std::memcmp(movBytes, kExpected, sizeof(kExpected)) == 0;
}

bool InstallLodPatch(const Config& cfg) {
    const LodPatchPlan plan = ComputeLodPatchPlan(cfg);
    if (!plan.disableObjectLod && !plan.disableTerrainLod && !plan.patchTerrainTileBakeLimit) {
        return false;
    }

    bool expected = false;
    if (!g_installed.compare_exchange_strong(expected, true)) {
        return true;
    }

    void* const exeBase = GetModuleHandleW(nullptr);
    bool anyActive = false;

    if (plan.disableObjectLod) {
        // Ensure multiplayer session guard bindings are resolved for network sync safety.
        ResolveGameNetworkBindings();

        const auto activeLodAddr = ScanModuleSectionUnique(
            exeBase, sig::kObjectGetActiveLod.section, sig::kObjectGetActiveLod.pattern);
        const auto renderLodAddr = ScanModuleSectionUnique(
            exeBase, sig::kObjectGetRenderLod.section, sig::kObjectGetRenderLod.pattern);

        if (!activeLodAddr || !renderLodAddr) {
            BW_LOG_WARN(
                "LodPatch: failed to resolve Object LOD signatures (Active=%d, Render=%d); leaving stock object LOD.",
                activeLodAddr.has_value() ? 1 : 0,
                renderLodAddr.has_value() ? 1 : 0
            );
        } else {
            auto installHook = [](uintptr_t addr, void* detour, void*& targetSlot, auto& origAtomic, const char* label) -> bool {
                void* const target = reinterpret_cast<void*>(addr);
                void* orig = nullptr;
                const MH_STATUS createSt = MH_CreateHook(target, detour, &orig);
                if (createSt != MH_OK) {
                    BW_LOG_ERROR("LodPatch: MH_CreateHook(%s) failed: %d", label, static_cast<int>(createSt));
                    return false;
                }
                targetSlot = target;
                using FnType = decltype(origAtomic.load());
                origAtomic.store(reinterpret_cast<FnType>(orig), std::memory_order_release);

                const MH_STATUS enableSt = MH_EnableHook(target);
                if (enableSt != MH_OK) {
                    BW_LOG_ERROR("LodPatch: MH_EnableHook(%s) failed: %d", label, static_cast<int>(enableSt));
                    return false;
                }
                return true;
            };

            if (installHook(*activeLodAddr, reinterpret_cast<void*>(&HookedObjectGetActiveLod), g_getActiveLodTarget, g_origGetActiveLod, "ObjectGetActiveLod") &&
                installHook(*renderLodAddr, reinterpret_cast<void*>(&HookedObjectGetRenderLod), g_getRenderLodTarget, g_origGetRenderLod, "ObjectGetRenderLod")) {
                anyActive = true;
                BW_LOG_INFO(
                    "LodPatch: ObjectLod disabled (max detail active; GetActiveLOD=0x%08X, GetRenderLOD=0x%08X, MP-safe).",
                    static_cast<unsigned>(*activeLodAddr),
                    static_cast<unsigned>(*renderLodAddr)
                );
            } else {
                // Roll back partial object LOD hook cleanly.
                if (g_getRenderLodTarget) {
                    MH_DisableHook(g_getRenderLodTarget);
                    MH_RemoveHook(g_getRenderLodTarget);
                    g_getRenderLodTarget = nullptr;
                }
                g_origGetRenderLod.store(nullptr, std::memory_order_release);
                if (g_getActiveLodTarget) {
                    MH_DisableHook(g_getActiveLodTarget);
                    MH_RemoveHook(g_getActiveLodTarget);
                    g_getActiveLodTarget = nullptr;
                }
                g_origGetActiveLod.store(nullptr, std::memory_order_release);
            }
        }
    }

    if (plan.disableTerrainLod) {
        const auto terrainAddr = ScanModuleSectionUnique(
            exeBase, sig::kTerrainLodThreshold.section, sig::kTerrainLodThreshold.pattern);
        if (!terrainAddr) {
            BW_LOG_WARN("LodPatch: failed to resolve Terrain LOD signature; leaving stock terrain LOD.");
        } else {
            const uintptr_t actualImageBase = reinterpret_cast<uintptr_t>(exeBase);
            const int64_t imageBaseDelta =
                static_cast<int64_t>(actualImageBase) - static_cast<int64_t>(kTerrainLodDefaultImageBase);
            const uint32_t expectedStockVa = static_cast<uint32_t>(
                static_cast<int64_t>(kTerrainLodStockRdataVa) + imageBaseDelta
            );

            const uintptr_t fldAddr = *terrainAddr + kTerrainLodFldInstrOffset;
            const uintptr_t dispAddr = *terrainAddr + kTerrainLodDispOffset;
            if (!VerifyTerrainLodFldSite(reinterpret_cast<const uint8_t*>(fldAddr), 6u, expectedStockVa)) {
                BW_LOG_WARN(
                    "LodPatch: Terrain LOD site at 0x%08X did not match expected 'fld dword ptr [0x%08X]'.",
                    static_cast<unsigned>(fldAddr),
                    static_cast<unsigned>(expectedStockVa)
                );
            } else {
                const uint32_t newDisp =
                    static_cast<uint32_t>(reinterpret_cast<uintptr_t>(&kTerrainLodDisabledThreshold));
                if (WriteMemory(dispAddr, &newDisp, sizeof(newDisp))) {
                    g_terrainLodDispAddr = dispAddr;
                    g_terrainLodOrigDisp = expectedStockVa;
                    g_terrainLodPatched = true;
                    anyActive = true;
                    BW_LOG_INFO(
                        "LodPatch: TerrainLod disabled (max quadtree detail active; disp32=0x%08X -> 0x%08X).",
                        static_cast<unsigned>(dispAddr),
                        static_cast<unsigned>(newDisp)
                    );
                } else {
                    BW_LOG_ERROR("LodPatch: failed to write Terrain LOD disp32 at 0x%08X.", static_cast<unsigned>(dispAddr));
                }
            }
        }
    }

    // Raise Y2K_LS_AreaTree per-frame 256x256 tile bake budget from 4 to 10 (using all 10
    // pre-allocated slots at [areaTree+0x0C1C]) only when terrain LOD override is enabled,
    // so rapid camera rotation doesn't stall on 16x16 fallbacks while leaving stock TerrainLod=1 untouched.
    if (plan.patchTerrainTileBakeLimit) {
        const auto bakeLimitAddr = ScanModuleSectionUnique(
            exeBase, sig::kTerrainTileBakeLimit.section, sig::kTerrainTileBakeLimit.pattern);
        if (!bakeLimitAddr) {
            BW_LOG_WARN("LodPatch: failed to resolve TerrainTileBakeLimit signature; keeping stock 4 tiles/frame.");
        } else {
            const uintptr_t movAddr = *bakeLimitAddr + kTerrainTileBakeMovInstrOffset;
            const uintptr_t immAddr = *bakeLimitAddr + kTerrainTileBakeImmOffset;
            if (!VerifyTerrainTileBakeLimitSite(reinterpret_cast<const uint8_t*>(movAddr), 10u)) {
                BW_LOG_WARN(
                    "LodPatch: TerrainTileBakeLimit site at 0x%08X did not match expected 'mov [esi+0x0C18], 4'.",
                    static_cast<unsigned>(movAddr)
                );
            } else {
                const uint32_t patchedLimit = kTerrainTileBakePatchedLimit;
                if (WriteMemory(immAddr, &patchedLimit, sizeof(patchedLimit))) {
                    g_terrainBakeLimitImmAddr = immAddr;
                    g_terrainBakeLimitPatched = true;
                    anyActive = true;
                    BW_LOG_INFO(
                        "LodPatch: TerrainTileBakeLimit raised %u -> %u tiles/frame (imm32=0x%08X).",
                        static_cast<unsigned>(kTerrainTileBakeStockLimit),
                        static_cast<unsigned>(patchedLimit),
                        static_cast<unsigned>(immAddr)
                    );
                } else {
                    BW_LOG_ERROR("LodPatch: failed to write TerrainTileBakeLimit imm32 at 0x%08X.", static_cast<unsigned>(immAddr));
                }
            }
        }
    }

    if (!anyActive) {
        g_installed.store(false, std::memory_order_release);
        return false;
    }
    return true;
}

void UninstallLodPatch() {
    if (!g_installed.exchange(false)) {
        return;
    }

    if (g_terrainBakeLimitPatched && g_terrainBakeLimitImmAddr != 0) {
        const uint32_t stockLimit = kTerrainTileBakeStockLimit;
        WriteMemory(g_terrainBakeLimitImmAddr, &stockLimit, sizeof(stockLimit));
    }
    g_terrainBakeLimitPatched = false;
    g_terrainBakeLimitImmAddr = 0;

    if (g_terrainLodPatched && g_terrainLodDispAddr != 0) {
        WriteMemory(g_terrainLodDispAddr, &g_terrainLodOrigDisp, sizeof(g_terrainLodOrigDisp));
    }
    g_terrainLodPatched = false;
    g_terrainLodDispAddr = 0;
    g_terrainLodOrigDisp = 0;

    if (g_getRenderLodTarget) {
        MH_DisableHook(g_getRenderLodTarget);
        MH_RemoveHook(g_getRenderLodTarget);
        g_getRenderLodTarget = nullptr;
    }
    g_origGetRenderLod.store(nullptr, std::memory_order_release);

    if (g_getActiveLodTarget) {
        MH_DisableHook(g_getActiveLodTarget);
        MH_RemoveHook(g_getActiveLodTarget);
        g_getActiveLodTarget = nullptr;
    }
    g_origGetActiveLod.store(nullptr, std::memory_order_release);
}

} // namespace bw
