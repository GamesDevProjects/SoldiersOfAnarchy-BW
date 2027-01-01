#pragma once

#include "common/bw_config.h"
#include "common/bw_dx7_bridge_abi.h"

#include <cstdint>

namespace bw {

// Verified RU == EN vtable RVAs (relative to PE ImageBase 0x00400000) for common particle FX wrapper 0x689D60.
inline constexpr uint32_t kVtableRvaExpPart01     = 0x003D143Cu; // 0x7D143C (explosion bright particles)
inline constexpr uint32_t kVtableRvaFire01        = 0x003D15E4u; // 0x7D15E4 (fire particles)
inline constexpr uint32_t kVtableRvaFlameThrower  = 0x003D172Cu; // 0x7D172C (flamethrower stream)

// Explicitly excluded particle FX vtable RVAs (documented for tests & clean-room verification).
inline constexpr uint32_t kVtableRvaExpSmoke01    = 0x003D14D4u; // 0x7D14D4
inline constexpr uint32_t kVtableRvaExplosionJunk = 0x003D17B0u; // 0x7D17B0
inline constexpr uint32_t kVtableRvaShellHit      = 0x003D19D4u; // 0x7D19D4
inline constexpr uint32_t kVtableRvaBloodSplash   = 0x003D1158u; // 0x7D1158

enum class ParticleLightKind : uint8_t {
    None = 0,
    ExpPart01 = 1,
    Fire01 = 2,
    FlameThrower = 3,
};

enum class DynamicLightEmitterCategory : uint32_t {
    Light27     = 1u,
    Light29     = 2u,
    ExpPart01   = 3u,
    Fire01      = 4u,
    FlameThrower = 5u,
    FireShape01 = 6u,
    Ex01        = 7u,
    WeaponFlash = 8u,
};

struct Light27HarvestInput {
    const void* fxPtr = nullptr;
    float pos[3]{};
    float dir[3]{};
    float groundCenter[2]{};
    float groundHalfExtent = 0.0f;
    float spotSize = 0.0f;
    uint32_t renderedDiffuse = 0u;
    uint32_t cachedDescriptorRgb = 0x00808080u;
    bool hasCachedDescriptorRgb = false;
};

struct Light29HarvestInput {
    const void* fxPtr = nullptr;
    float pos[3]{};
    float effectSize = 0.0f;
    uint32_t rawColorRgb = 0x00808080u;
};

// Strict whitelist classifier for 0x689D60 particle wrapper owner vtable RVAs.
ParticleLightKind ClassifyParticleVtableRva(uint32_t vtableRva) noexcept;

// Generates a deterministic non-zero sourceId for per-frame deduplication in ddraw.dll.
uint32_t MakeDynamicLightSourceId(DynamicLightEmitterCategory category, const void* emitterPtr) noexcept;

// Pure emitter builders (exposed for direct unit testing).
bool BuildLight27DynamicLight(const Light27HarvestInput& in, BwDx7DynamicLight& outLight) noexcept;
bool BuildLight29DynamicLight(const Light29HarvestInput& in, BwDx7DynamicLight& outLight) noexcept;
bool BuildParticleSystemDynamicLight(
    ParticleLightKind kind,
    const void* fxPtr,
    const void* particleSystemPtr,
    uint32_t tickMs,
    BwDx7DynamicLight& outLight
) noexcept;
bool BuildFireShape01DynamicLight(const void* fxPtr, uint32_t tickMs, BwDx7DynamicLight& outLight) noexcept;
bool BuildEx01DynamicLight(const void* fxPtr, BwDx7DynamicLight& outLight) noexcept;
bool ExtractWeaponFlashActivePosition(const void* weaponPtr, float outWorldPos[3]) noexcept;
bool BuildWeaponFlashDynamicLight(
    const void* weaponPtr,
    const float worldPos[3],
    BwDx7DynamicLight& outLight
) noexcept;
// FoW-filtered muzzle flash extraction and dynamic light builder (SEH-guarded, fail-closed).
bool TryBuildVisibleWeaponFlashDynamicLight(
    const void* weaponPtr,
    const void* playerLibrary,
    BwDx7DynamicLight& outLight
) noexcept;

// Clears per-object descriptor caches and active muzzle-flash entries (called on mission teardown).
void ClearDynamicLightsRuntimeCaches() noexcept;

bool IsDynamicLightsPatchInstalled() noexcept;
bool InstallDynamicLightsPatch(const Config& cfg);
void UninstallDynamicLightsPatch();

} // namespace bw
