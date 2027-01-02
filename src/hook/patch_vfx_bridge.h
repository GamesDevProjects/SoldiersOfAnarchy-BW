#pragma once

#include "common/bw_config.h"
#include "common/bw_dx7_bridge_abi.h"

#include <cstdint>

namespace bw {

class RenderPassBridgeClient;

// Verified RU == EN vtable RVAs (relative to PE ImageBase 0x00400000) for Wave 1 ParticleWrapper classes.
inline constexpr uint32_t kVfxVtableRvaExpPart01     = 0x003D143Cu; // 0x7D143C
inline constexpr uint32_t kVfxVtableRvaExpSmoke01    = 0x003D14D4u; // 0x7D14D4
inline constexpr uint32_t kVfxVtableRvaExplosionJunk = 0x003D17B0u; // 0x7D17B0
inline constexpr uint32_t kVfxVtableRvaShellHit      = 0x003D19D4u; // 0x7D19D4
inline constexpr uint32_t kVfxVtableRvaFire01        = 0x003D15E4u; // 0x7D15E4
inline constexpr uint32_t kVfxVtableRvaFlameThrower  = 0x003D172Cu; // 0x7D172C
inline constexpr uint32_t kVfxVtableRvaRocketSmoke1  = 0x003D1B90u; // 0x7D1B90
inline constexpr uint32_t kVfxVtableRvaRocketSmoke2  = 0x003D1C08u; // 0x7D1C08

// Verified RU == EN vtable RVAs (relative to PE ImageBase 0x00400000) for Wave 2B ParticleWrapper classes.
inline constexpr uint32_t kVfxVtableRvaSmoke01        = 0x003D1A4Cu; // 0x7D1A4C, retail FX IDs 13-15, sustained ("smoke01")
inline constexpr uint32_t kVfxVtableRvaSmoke03        = 0x003D1AE0u; // 0x7D1AE0, retail FX IDs 20-23, sustained ("smoke03")
inline constexpr uint32_t kVfxVtableRvaGasCloud       = 0x003D1CB8u; // 0x7D1CB8, retail FX ID 19, sustained ("gascloud")
inline constexpr uint32_t kVfxVtableRvaVehicleSmoke01 = 0x003D1DACu; // 0x7D1DAC, retail FX ID 24, sustained ("vehiclesmoke01")
inline constexpr uint32_t kVfxVtableRvaVehicleSmoke02 = 0x003D1E40u; // 0x7D1E40, retail FX ID 17, sustained ("vehiclesmoke02")
inline constexpr uint32_t kVfxVtableRvaBloodSplash    = 0x003D1158u; // 0x7D1158, retail FX ID 53, one-shot ("bloodsplash")
inline constexpr uint32_t kVfxVtableRvaFlyingJunk     = 0x003D1ED8u; // 0x7D1ED8, retail FX ID 25, one-shot ("flyingjunk")

// Verified RU == EN retail CY2K_FX_BaseSmoke struct offsets (inherited by all 7 Wave 2B classes).
inline constexpr size_t kVfxBaseSmokeColorRgbOffset = 0xACu; // uint32_t 0x00RRGGBB ("effect color", 0 when untinted)
inline constexpr size_t kVfxBaseSmokeSizeOffset     = 0xB0u; // float ("effect size", default 1.0f)

// Verified RU == EN retail struct offsets for FoW-safe WeaponFlash owner visibility checks.
inline constexpr size_t kVfxWeaponOwnerOffset            = 0x80u;  // CY2KWeapon::owner (CY2KKIBasicObject*)
inline constexpr size_t kVfxBasicObjClassTypeOffset      = 0x08u;  // 4 = CY2KKIChar
inline constexpr size_t kVfxBasicObjRenderItemOffset     = 0xB0u;  // CY2KItem*
inline constexpr size_t kVfxBasicObjActiveFlagOffset     = 0xB4u;  // uint8_t isActive
inline constexpr size_t kVfxBasicObjVisibleFlagOffset    = 0xB5u;  // uint8_t isVisible (cleared by FoW)
inline constexpr size_t kVfxBasicObjVisibilityListOffset = 0xE8u;  // RetailVisibilityList
inline constexpr size_t kVfxCharBoardedVehicleOffset     = 0x3A4u; // CY2KKIChar::boardedVehicle
inline constexpr size_t kVfxRenderItemFadeAlphaOffset    = 0x8Cu;  // float fadeAlpha
inline constexpr uint32_t kVfxBasicObjClassTypeChar      = 4u;
inline constexpr float kVfxMinVisibleFadeAlpha           = 0.01f;

// Verified RU == EN retail CDXAWeatherFX_Rain struct offsets (0x0064F390; rain + snow).
inline constexpr size_t kVfxWeatherDropCountOffset       = 0x08u; // int32_t (> 0 && <= 65536)
inline constexpr size_t kVfxWeatherVelPerMsOffset        = 0x0Cu; // float[3] (world units/ms)
inline constexpr size_t kVfxWeatherIsStreakModeOffset    = 0x18u; // uint8_t (1 = Rain, 0 = Snow)
inline constexpr size_t kVfxWeatherDropHalfSizeOffset    = 0x20u; // float (> 0 finite)
inline constexpr size_t kVfxWeatherPositionsPtrOffset    = 0x28u; // const float (*)[3]
inline constexpr size_t kVfxWeatherBoxSizeOffset         = 0x2Cu; // float (> 0 finite)
inline constexpr int32_t kVfxWeatherMaxDropCount         = 65536;

enum class VfxParticleClass : uint8_t {
    None = 0,
    ExpPart01,
    ExpSmoke01,
    ExplosionJunk,
    ShellHit,
    Fire01,
    FlameThrower,
    RocketSmoke,
    Smoke01,
    Smoke03,
    GasCloud,
    VehicleSmoke01,
    VehicleSmoke02,
    BloodSplash,
    FlyingJunk,
};

struct VfxParticleClassification {
    VfxParticleClass kind = VfxParticleClass::None;
    const char* className = nullptr;
    uint32_t classIdHash = 0u;
    bool isSustained = false;
};

// Pure classifiers & deterministic key helpers (exposed for unit tests).
VfxParticleClassification ClassifyVfxParticleVtableRva(uint32_t vtableRva) noexcept;

// Classifies TracerAmmo diffuse color (D3DCOLOR 0xAARRGGBB): returns true for "tracerunborn"
// when the blue/cyan channel dominates red (B > R + 40), else false for "tracerammo".
bool IsTracerColorUnborn(uint32_t diffuseArgb) noexcept;
uint32_t ClassifyTracerClassIdHash(uint32_t diffuseArgb) noexcept;

// Deterministic non-zero one-shot event key: fxPtr ^ (startTime << 32).
uint64_t MakeVfxOneShotEventKey(const void* fxPtr, uint32_t startTime) noexcept;

// Pure retail FX struct builders (SEH-guarded against malformed/stale memory; exposed for unit tests).
bool BuildEx01VfxEvent(const void* fxPtr, BwDx7VfxEvent& outEvent) noexcept;
bool BuildFireShape01VfxEmitter(const void* fxPtr, BwDx7VfxEmitter& outEmitter) noexcept;
bool BuildBulletHitVfxEvent(const void* fxPtr, bool isLandscape, BwDx7VfxEvent& outEvent) noexcept;
bool BuildTracerAmmoVfxEmitter(const void* fxPtr, BwDx7VfxEmitter& outEmitter) noexcept;
bool BuildParticleWrapperVfxEvent(
    VfxParticleClassification cls,
    const void* fxPtr,
    const void* particleSystemPtr,
    BwDx7VfxEvent& outEvent
) noexcept;
bool BuildParticleWrapperVfxEmitter(
    VfxParticleClassification cls,
    const void* fxPtr,
    const void* particleSystemPtr,
    BwDx7VfxEmitter& outEmitter
) noexcept;
bool BuildWeaponFlashVfxEvent(
    const void* weaponPtr,
    uint32_t shotSequence,
    const float worldPos[3],
    BwDx7VfxEvent& outEvent
) noexcept;
bool BuildWeatherState(
    const void* weatherFxPtr,
    const void* landscapeWorld,
    BwDx7WeatherState& outState
) noexcept;

// Testable Stage 9 Wave 2 weather submission helper (checks Mission + IsVfxActive +
// vfxWeatherEnabled, builds BwDx7WeatherState with 17x17 terrain height patch, and submits).
bool TrySubmitWeatherVfxWithClient(
    void* self,
    const void* landscapeWorld,
    bool vfxWeatherEnabled,
    RenderPassBridgeClient& bridge
) noexcept;

// SEH-guarded, fail-closed Fog-of-War visibility check for a firing CY2KWeapon*.
// Resolves visObj = (owner is character with non-null boarded vehicle) ? vehicle : owner,
// and requires active/visible flags, local player membership in visObj+0xE8, and renderItem
// fadeAlpha > 0.01f. Returns false on any null/corrupt pointer or hidden shooter.
bool IsWeaponOwnerVisibleToPlayer(const void* weaponPtr, const void* playerLibrary) noexcept;

// Shared Render-time bridge dispatch helpers invoked by patch_dynamic_lights.cpp for the 4
// shared Wave 1 FX hooks (zero MinHook double-hooking). Each returns true when Mission mode
// + Tier-3 VFX is active and ddraw.dll accepted the submission (caller wraps orig in
// ScopedVfxVanillaTag and skips duplicate Stage 4 dynamic lights).
bool TrySubmitEx01VfxWithClient(void* self, RenderPassBridgeClient& bridge) noexcept;
bool TrySubmitEx01Vfx(void* self) noexcept;
bool TrySubmitFireShape01Vfx(void* self) noexcept;
bool TrySubmitParticleWrapperVfx(void* self, uintptr_t moduleBase) noexcept;

inline constexpr uint64_t kVfxWeaponFlashTtlMs           = 110u;

// Queues a one-shot WeaponFlash VFX event on activation during Mission::Tick only when the
// shooter is visible out of Fog of War; flushed on the next Mission render frame within its
// ~110 ms TTL without dereferencing weaponPtr.
void QueueWeaponFlashVfxOnActivation(const void* weaponPtr, const float worldPos[3]) noexcept;

// Clock-parameterized helpers for synchronous FoW queueing and TTL-bounded flushing
// (weaponPtr is stored strictly as an opaque identity key after queue-time validation).
bool QueueWeaponFlashVfxWithPlayerLibraryAt(
    const void* weaponPtr,
    const void* playerLibrary,
    const float worldPos[3],
    uint64_t nowMs
) noexcept;
bool EnqueueValidatedWeaponFlashVfxAt(
    const void* weaponPtr,
    const float worldPos[3],
    uint64_t nowMs
) noexcept;

// Drains queued WeaponFlash VFX events into the bridge during Mission render.
void FlushPendingWeaponFlashVfxEvents(RenderPassBridgeClient& bridge) noexcept;
void FlushPendingWeaponFlashVfxEventsAt(RenderPassBridgeClient& bridge, uint64_t nowMs) noexcept;

// Returns true if weaponPtr recently had a WeaponFlash VFX event accepted by Tier-3 VFX
// (used by patch_dynamic_lights.cpp to avoid emitting a duplicate Stage 4 dynamic light).
bool WasWeaponFlashHandledByVfx(const void* weaponPtr, uint64_t nowMs) noexcept;

// Clears queued weapon-flash events and per-weapon handled cache (called on mission teardown).
void ClearVfxBridgeRuntimeCaches() noexcept;

bool IsVfxBridgeInstalled() noexcept;
bool InstallVfxBridgePatch(const Config& cfg);
void UninstallVfxBridgePatch();

} // namespace bw

