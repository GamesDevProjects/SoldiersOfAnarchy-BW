#pragma once

#include "common/bw_config.h"

#include <cstddef>
#include <cstdint>

namespace bw {

// Verified CY2K3DObject runtime layout offsets (RU = EN v1.1.2.178, 0x6E15F0 / 0x6E1F40).
inline constexpr size_t k3dObjCameraDistOffset = 0x58u;  // float distance to camera
inline constexpr size_t k3dObjLodBeginOffset = 0x6Cu;    // LodEntry* begin (sorted ascending by maxDist)
inline constexpr size_t k3dObjLodEndOffset = 0x70u;      // LodEntry* end
inline constexpr size_t k3dObjForcedMeshOffset = 0x80u;  // void* forced mesh override (non-null skips LOD)

struct ObjectLodEntry {
    float maxDist = 0.0f;
    void* mesh = nullptr;
};
static_assert(sizeof(ObjectLodEntry) == 8, "ObjectLodEntry must match retail 8-byte {float, void*} layout");

// Verified terrain quadtree LOD threshold operand site in Y2K_LS_AreaTree (RU = EN).
inline constexpr size_t kTerrainLodFldInstrOffset = 0x0Fu; // D9 05 <disp32> (fld dword ptr [25.0f])
inline constexpr size_t kTerrainLodDispOffset = 0x11u;     // <disp32> inside fld dword ptr [disp32]
inline constexpr uint32_t kTerrainLodStockRdataVa = 0x007BD13Cu;
inline constexpr uint32_t kTerrainLodDefaultImageBase = 0x00400000u;

// Verified Y2K_LS_AreaTree per-frame 256x256 tile texture bake limit site (RU = EN, 0x666C35).
// The struct pre-allocates 10 slots at [esi+0x0C1C] (zeroed via `mov ecx, 10; rep stosd`),
// while stock caps per-frame baking at 4 via `mov dword ptr [esi+0x0C18], 4` at +0x17.
inline constexpr size_t kTerrainTileBakeMovInstrOffset = 0x17u;
inline constexpr size_t kTerrainTileBakeImmOffset = 0x1Du;
inline constexpr uint32_t kTerrainTileBakeStockLimit = 4u;
inline constexpr uint32_t kTerrainTileBakePatchedLimit = 10u;

// Computes retail smooth far-distance fade alpha for the outermost LOD entry:
// 1.0 up to 90% of outerMaxDist, fading linearly down to 0.0 at outerMaxDist.
float ComputeObjectRenderLodFadeAlpha(float cameraDist, float outerMaxDist) noexcept;

// Selects the highest-detail mesh (begin->mesh) whenever cameraDist <= outermost maxDist,
// preserving far draw-distance culling (returns nullptr when cameraDist > outermost maxDist)
// and smooth far-distance fade alpha in *outAlpha (if non-null).
void* SelectMaxDetailObjectLod(
    const ObjectLodEntry* begin,
    const ObjectLodEntry* end,
    float cameraDist,
    float* outAlpha
) noexcept;

// Returns true when CY2K3DObject has a forced-mesh override ([self + 0x80] != nullptr),
// in which case both HookedObjectGetActiveLod and HookedObjectGetRenderLod defer to retail.
bool HasObjectForcedMeshOverride(const void* obj3d) noexcept;

// Testable core dispatch of HookedObjectGetRenderLod: delegates to fallbackFn when
// self is null, multiplayer is active, forcedMesh override is set, or LOD span is invalid.
using ObjectRenderLodFallbackFn = void*(*)(void* self, float* outAlpha, void* userCtx);
void* ResolveObjectRenderLodWithFallback(
    void* self,
    float* outAlpha,
    bool isMultiplayer,
    ObjectRenderLodFallbackFn fallbackFn,
    void* userCtx
) noexcept;

// Pure configuration gating plan for InstallLodPatch.
struct LodPatchPlan {
    bool disableObjectLod = false;
    bool disableTerrainLod = false;
    bool patchTerrainTileBakeLimit = false;
};
LodPatchPlan ComputeLodPatchPlan(const Config& cfg) noexcept;

// Validates "D9 05 <expectedStockVa>" (fld dword ptr [25.0f]) at kTerrainLodThreshold + 0x0F.
bool VerifyTerrainLodFldSite(
    const uint8_t* fldBytes,
    size_t availableBytes,
    uint32_t expectedStockVa
) noexcept;

// Validates "C7 86 18 0C 00 00 04 00 00 00" (mov dword ptr [esi+0x0C18], 4) at kTerrainTileBakeLimit + 0x17.
bool VerifyTerrainTileBakeLimitSite(
    const uint8_t* movBytes,
    size_t availableBytes
) noexcept;

// Installs Object LOD and/or Terrain LOD overrides based on cfg.graphics.objectLod / terrainLod.
// When an option is false (default), LOD degradation is disabled so maximum detail is rendered.
bool InstallLodPatch(const Config& cfg);

// Restores all LOD hooks and patched terrain operand bytes.
void UninstallLodPatch();

} // namespace bw
