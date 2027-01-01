#include "hook/patch_grass_bridge.h"

#include "common/bw_aob.h"
#include "common/bw_logger.h"
#include "common/bw_signatures.h"
#include "hook/bw_runtime.h"
#include "hook/patch_active_pause.h"
#include "hook/patch_blast_cutout.h"
#include "hook/patch_loot_highlight.h"
#include "hook/patch_render_pass.h"

#include <MinHook.h>
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>

namespace bw {

namespace {

using LandscapeTickFn = void(__thiscall*)(void* landscape, uint32_t dt);
using MissionStartFinalFn = void(__thiscall*)(void* mission);

std::atomic<bool> g_installed{false};
std::atomic<uintptr_t> g_objectLibrarySlotAddr{0u};
std::atomic<uintptr_t> g_playerLibrarySlotAddr{0u};

void* g_landscapeTickTarget = nullptr;
void* g_missionStartFinalTarget = nullptr;
std::atomic<LandscapeTickFn> g_origLandscapeTick{nullptr};
std::atomic<MissionStartFinalFn> g_origMissionStartFinal{nullptr};

MissionSimClock g_simClock{};

template <typename T>
T ReadPodField(const uint8_t* base, size_t offset) noexcept {
    T val{};
    std::memcpy(&val, base + offset, sizeof(T));
    return val;
}

struct VehicleGrassFootprint {
    uint32_t pointCount = 2u;
    float hullRadius = 0.900f;
    float endHalfOffset = 0.500f;
    float centerOffset = 0.0f;
    float rotorPushRadius = 0.0f;
    float rotorRustleRadius = 0.0f;
    bool isJet = false;
    bool isHeli = false;
};

constexpr VehicleGrassFootprint ClassifyVehicleClassId(uint32_t classId) noexcept {
    switch (classId) {
        // High-altitude airstrike jets (0x743950): skip grass bending.
        case kGrassVehClassFloggerJet:
        case kGrassVehClassFulcrumJet:
        case kGrassVehClassEagleJet:
            return VehicleGrassFootprint{0u, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, true, false};

        // Ground vehicles & helicopters calibrated in true SoA world units (0.005f model scale,
        // excluding headlight cones and open doors), with signed hull centerOffset along fwd=(sin(yaw), cos(yaw)).
        // Helicopters (Y2KKIUnitHeli 0x744C10 RU / 0x744C50 EN, mainRotor at +0x46C) also specify
        // separate coaxial rotor Push (~1.1x physical blade R) and Rustle (~1.7x physical blade R) radii.
        case kGrassVehClassHummer:
            return VehicleGrassFootprint{2u, 0.876f, 0.488f, -0.7697f, 0.0f, 0.0f, false, false};
        case kGrassVehClassUral:
            return VehicleGrassFootprint{3u, 0.891f, 1.024f, -0.9084f, 0.0f, 0.0f, false, false};
        case kGrassVehClass2S3:
            return VehicleGrassFootprint{3u, 1.104f, 0.858f, +0.0019f, 0.0f, 0.0f, false, false};
        case kGrassVehClassBtr80:
            return VehicleGrassFootprint{3u, 1.067f, 1.055f, -0.8777f, 0.0f, 0.0f, false, false};
        case kGrassVehClassBm21:
            return VehicleGrassFootprint{3u, 0.904f, 1.039f, -0.8865f, 0.0f, 0.0f, false, false};
        case kGrassVehClassBmp1:
            return VehicleGrassFootprint{3u, 1.163f, 0.728f, -0.1883f, 0.0f, 0.0f, false, false};
        case kGrassVehClassBull:
            return VehicleGrassFootprint{1u, 0.598f, 0.000f, +0.0716f, 0.0f, 0.0f, false, false};
        case kGrassVehClassHindHeli:
            return VehicleGrassFootprint{3u, 1.183f, 1.360f, -0.5739f, 4.263f, 6.589f, false, true};
        case kGrassVehClassHipHeli:
            return VehicleGrassFootprint{3u, 1.469f, 1.363f, -0.4116f, 5.306f, 8.200f, false, true};
        case kGrassVehClassMd500Heli:
            return VehicleGrassFootprint{2u, 0.711f, 0.408f, -0.0966f, 2.200f, 3.400f, false, true};
        case kGrassVehClassOh58Heli:
            return VehicleGrassFootprint{3u, 0.786f, 0.903f, -0.3078f, 3.235f, 4.999f, false, true};
        case kGrassVehClassT80:
            return VehicleGrassFootprint{3u, 1.037f, 0.931f, +0.1393f, 0.0f, 0.0f, false, false};
        case kGrassVehClassT55:
            return VehicleGrassFootprint{3u, 1.113f, 0.734f, +0.2187f, 0.0f, 0.0f, false, false};
        case kGrassVehClassShilka:
            return VehicleGrassFootprint{3u, 1.022f, 0.844f, +0.0026f, 0.0f, 0.0f, false, false};
        case kGrassVehClassM1A1:
            return VehicleGrassFootprint{3u, 1.164f, 1.129f, +0.0324f, 0.0f, 0.0f, false, false};
        case kGrassVehClassVulcan:
            return VehicleGrassFootprint{2u, 0.974f, 0.460f, -0.0112f, 0.0f, 0.0f, false, false};
        case kGrassVehClassWolf:
            return VehicleGrassFootprint{2u, 0.773f, 0.444f, -0.5715f, 0.0f, 0.0f, false, false};
        case kGrassVehClassGaz:
            return VehicleGrassFootprint{2u, 0.707f, 0.406f, -0.5732f, 0.0f, 0.0f, false, false};
        case kGrassVehClassGaz2:
            return VehicleGrassFootprint{2u, 0.698f, 0.401f, -0.5736f, 0.0f, 0.0f, false, false};
        case kGrassVehClassRager:
            return VehicleGrassFootprint{2u, 0.760f, 0.436f, -0.6342f, 0.0f, 0.0f, false, false};

        default:
            return VehicleGrassFootprint{2u, 0.900f, 0.500f, 0.0f, 0.0f, 0.0f, false, false};
    }
}

float Smoothstep01(float edge0, float edge1, float x) noexcept {
    if (edge1 <= edge0) {
        return (x >= edge1) ? 1.0f : 0.0f;
    }
    const float t = std::clamp((x - edge0) / (edge1 - edge0), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

void EmitBender(
    BwDx7GrassBender* outBenders,
    uint32_t& outCount,
    uint32_t cap,
    float x,
    float y,
    float z,
    float radius,
    float strength,
    uint32_t flags
) noexcept {
    if (outCount >= cap || radius <= 1.0e-4f || strength <= 1.0e-4f) {
        return;
    }
    BwDx7GrassBender& dst = outBenders[outCount++];
    dst.pos[0] = x;
    dst.pos[1] = y;
    dst.pos[2] = z;
    dst.radius = radius;
    dst.strength = strength;
    dst.flags = flags;
}

void EmitHullPoints(
    BwDx7GrassBender* outBenders,
    uint32_t& outCount,
    uint32_t cap,
    float x,
    float y,
    float z,
    float yawRad,
    uint32_t pointCount,
    float hullRadius,
    float endHalfOffset,
    float centerOffset,
    float strength
) noexcept {
    if (pointCount == 0u) {
        return;
    }
    // Verified from CY2KKIBasicObject yaw matrix (0x00579F1B) + .diff3D local +Y length axis:
    // Scale(+0.005s, -0.005s, +0.005s) * Rz(yaw) maps longitudinal axis to fwd = (sin(yaw), cos(yaw)).
    const float safeYaw = std::isfinite(yawRad) ? yawRad : 0.0f;
    const float fwdX = std::sin(safeYaw);
    const float fwdY = std::cos(safeYaw);

    for (uint32_t i = 0u; i < pointCount && outCount < cap; ++i) {
        const float t = (pointCount == 1u)
            ? 0.0f
            : (2.0f * static_cast<float>(i) / static_cast<float>(pointCount - 1u) - 1.0f);
        const float offset = centerOffset + t * endHalfOffset;
        EmitBender(
            outBenders, outCount, cap,
            x + fwdX * offset,
            y + fwdY * offset,
            z,
            hullRadius, strength, dx7_bridge::kGrassBenderFlagPush
        );
    }
}

float ReadHeliRotorRpmNorm(const uint8_t* heliBytes) noexcept {
    const void* const mainRotor = ReadPodField<const void*>(heliBytes, kGrassHeliMainRotorOffset);
    if (!mainRotor) {
        return 0.0f;
    }
    const auto* const rotorBytes = static_cast<const uint8_t*>(mainRotor);
    const float maxRpm = ReadPodField<float>(rotorBytes, kGrassRotorMaxRpmOffset);
    const float currentSpeed = ReadPodField<float>(rotorBytes, kGrassRotorCurrentSpeedOffset);
    if (!std::isfinite(maxRpm) || !std::isfinite(currentSpeed) || maxRpm <= 1.0e-4f || currentSpeed <= 0.0f) {
        return 0.0f;
    }
    const float maxSpeed = maxRpm * kGrassRotorSpeedCapMultiplier;
    return std::clamp(currentSpeed / maxSpeed, 0.0f, 1.0f);
}

bool IsGrassObjectVisibleToPlayer(const uint8_t* objBytes, const void* localPlayer) noexcept {
    if (!objBytes || !localPlayer) {
        return false;
    }
    const uint8_t visibleFlag = ReadPodField<uint8_t>(objBytes, kGrassObjVisibleFlagOffset);
    if (visibleFlag == 0u) {
        return false;
    }
    const RetailVisibilityList visList =
        ReadPodField<RetailVisibilityList>(objBytes, kGrassObjVisibilityListOffset);
    if (!VisibilityListContains(&visList, localPlayer)) {
        return false;
    }
    const void* const renderItem = ReadPodField<const void*>(objBytes, kGrassObjRenderItemOffset);
    if (!renderItem) {
        return false;
    }
    const float fadeAlpha = ReadPodField<float>(
        static_cast<const uint8_t*>(renderItem),
        kGrassRenderItemFadeAlphaOffset
    );
    if (!std::isfinite(fadeAlpha) || fadeAlpha <= kGrassMinVisibleFadeAlpha) {
        return false;
    }
    return true;
}

const void* SafeResolveLocalPlayerSeh(const void* playerLibrary) noexcept {
    if (!playerLibrary) {
        return nullptr;
    }
    __try {
        return ResolveLocalPlayer(playerLibrary);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
}

void CollectVehicleVectorBenders(
    const uint8_t* libBytes,
    const void* localPlayer,
    const void* landscapeWorld,
    BwDx7GrassBender* outBenders,
    uint32_t& outCount,
    uint32_t cap
) noexcept {
    const uintptr_t beginAddr = ReadPodField<uintptr_t>(libBytes, kGrassObjLibVehicleVecBeginOffset);
    const uintptr_t endAddr = ReadPodField<uintptr_t>(libBytes, kGrassObjLibVehicleVecEndOffset);

    if (beginAddr == 0u || endAddr <= beginAddr) {
        return;
    }
    if ((beginAddr % sizeof(void*)) != 0u) {
        return;
    }
    const uintptr_t span = endAddr - beginAddr;
    if ((span % sizeof(void*)) != 0u) {
        return;
    }

    const size_t objCount = span / sizeof(void*);
    if (objCount == 0u || objCount > kGrassMaxObjectLibraryEntries) {
        return;
    }

    const auto* const objects = reinterpret_cast<const void* const*>(beginAddr);

    for (size_t i = 0u; i < objCount && outCount < cap; ++i) {
        const void* const obj = objects[i];
        if (!obj) {
            continue;
        }

        const auto* const objBytes = static_cast<const uint8_t*>(obj);
        const uint8_t activeFlag = ReadPodField<uint8_t>(objBytes, kGrassObjActiveFlagOffset);
        const uint8_t deadFlag = ReadPodField<uint8_t>(objBytes, kGrassObjDeadFlagOffset);
        if (activeFlag == 0u || deadFlag != 0u) {
            continue;
        }

        // Accept CY2KKIUnit / Y2KKIUnitHeli (typeId == 0); skip airstrike jets (typeId == 13) and other types.
        const uint32_t typeId = ReadPodField<uint32_t>(objBytes, kGrassObjTypeIdOffset);
        if (typeId != kGrassUnitTypeVehicle) {
            continue;
        }

        // Strict Fog-of-War filter: hidden enemy units must not bend grass.
        if (!IsGrassObjectVisibleToPlayer(objBytes, localPlayer)) {
            continue;
        }

        const float x = ReadPodField<float>(objBytes, kGrassObjPosXOffset);
        const float y = ReadPodField<float>(objBytes, kGrassObjPosYOffset);
        const float z = ReadPodField<float>(objBytes, kGrassObjPosZOffset);
        if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z)) {
            continue;
        }

        const uint32_t classId = ReadPodField<uint32_t>(objBytes, kGrassObjClassIdOffset);
        const VehicleGrassFootprint fp = ClassifyVehicleClassId(classId);
        if (fp.isJet) {
            continue;
        }

        const float rawScale = ReadPodField<float>(objBytes, kGrassObjScaleOffset);
        const float scale = (std::isfinite(rawScale) && rawScale > 0.1f && rawScale < 10.0f) ? rawScale : 1.0f;
        const float yawRad = ReadPodField<float>(objBytes, kGrassObjYawRadiansOffset);
        const float hullRad = fp.hullRadius * scale;
        const float endHalfOff = fp.endHalfOffset * scale;
        const float centerOff = fp.centerOffset * scale;

        if (!fp.isHeli) {
            EmitHullPoints(
                outBenders, outCount, cap,
                x, y, z, yawRad,
                fp.pointCount, hullRad, endHalfOff, centerOff, kGrassBenderVehicleStrength
            );
            continue;
        }

        // Helicopter 4-phase downwash model (true SoA world units; cruise height ~= 3.0..3.6):
        //   1. Engines off on ground: fuselage 2-3 point Push (alt 0..0.50 fade).
        //   2. Ground spin-up: coaxial ground-projected rotor Push + Rustle ramp with RPM.
        //   3. Liftoff (first ~1/3 climb, including TakeOff STARTEN animation via +0x4B8/+0x4BC/+0x4C0):
        //      Push smoothly attenuates over alt 0.15..1.25.
        //   4. Cruise/high flight: ground-projected Rustle up to 11.0 (smooth fade 6.0..11.0).
        const float groundZ = (landscapeWorld != nullptr)
            ? SamplePauseTerrainHeight(landscapeWorld, x, y, z)
            : z;
        float altitude = std::max(0.0f, z - groundZ);
        const uint32_t flightState = ReadPodField<uint32_t>(objBytes, kGrassHeliFlightStateOffset);
        if (flightState == kGrassHeliFlightStateTakeOff) {
            const float curOff = ReadPodField<float>(objBytes, kGrassHeliRotorOffsetCurZ);
            const float startOff = ReadPodField<float>(objBytes, kGrassHeliRotorOffsetStartZ);
            if (std::isfinite(curOff) && std::isfinite(startOff)) {
                const float animLift = curOff - startOff;
                if (std::isfinite(animLift) && animLift > 0.0f && animLift < kGrassHeliMaxAnimLift) {
                    altitude += animLift;
                }
            }
        }

        const float rpmNorm = ReadHeliRotorRpmNorm(objBytes);
        const float rotorPushTargetRadius = fp.rotorPushRadius * scale;
        const float rotorRustleTargetRadius = fp.rotorRustleRadius * scale;

        if (altitude < kGrassHeliHullFadeEndAlt) {
            const float hullFade = 1.0f - Smoothstep01(0.0f, kGrassHeliHullFadeEndAlt, altitude);
            if (hullFade > 0.01f) {
                EmitHullPoints(
                    outBenders, outCount, cap,
                    x, y, groundZ, yawRad,
                    fp.pointCount, hullRad, endHalfOff, centerOff, hullFade * kGrassBenderVehicleStrength
                );
            }
        }

        if (rpmNorm > kGrassHeliMinActiveRpmNorm) {
            if (altitude < kGrassHeliPushFadeEndAlt) {
                const float pushAltFade =
                    1.0f - Smoothstep01(kGrassHeliPushFadeStartAlt, kGrassHeliPushFadeEndAlt, altitude);
                const float rotorPushStrength = rpmNorm * kGrassHeliPushMaxStrength * pushAltFade;
                const float rotorPushRadius = hullRad + (rotorPushTargetRadius - hullRad) * rpmNorm;
                if (rotorPushStrength > 0.01f) {
                    EmitBender(
                        outBenders, outCount, cap,
                        x, y, groundZ,
                        rotorPushRadius, rotorPushStrength, dx7_bridge::kGrassBenderFlagPush
                    );
                }
            }

            if (altitude < kGrassHeliRustleFadeEndAlt) {
                const float rustleAltFade =
                    1.0f - Smoothstep01(kGrassHeliRustleFadeStartAlt, kGrassHeliRustleFadeEndAlt, altitude);
                const float rotorRustleStrength = rpmNorm * kGrassHeliRustleMaxStrength * rustleAltFade;
                const float rotorRustleRadius = hullRad + (rotorRustleTargetRadius - hullRad) * rpmNorm;
                if (rotorRustleStrength > 0.01f) {
                    EmitBender(
                        outBenders, outCount, cap,
                        x, y, groundZ,
                        rotorRustleRadius, rotorRustleStrength, dx7_bridge::kGrassBenderFlagRustle
                    );
                }
            }
        }
    }
}

void CollectInfantryListBenders(
    const uint8_t* libBytes,
    const void* localPlayer,
    BwDx7GrassBender* outBenders,
    uint32_t& outCount,
    uint32_t cap
) noexcept {
    const RetailVisibilityList infList =
        ReadPodField<RetailVisibilityList>(libBytes, kGrassObjLibInfantryListOffset);
    if (!infList.head || infList.size == 0u || infList.size > kGrassMaxObjectLibraryEntries) {
        return;
    }

    const uint32_t startOutCount = outCount;
    const RetailVisibilityNode* prev = infList.head;
    const RetailVisibilityNode* cur = infList.head->next;
    bool listValid = true;

    for (uint32_t i = 0u; i < infList.size; ++i) {
        if (!cur || cur == infList.head || cur->prev != prev) {
            listValid = false;
            break;
        }
        const void* const obj = cur->value;
        prev = cur;
        cur = cur->next;
        if (!obj || outCount >= cap) {
            continue;
        }

        const auto* const objBytes = static_cast<const uint8_t*>(obj);
        const uint8_t activeFlag = ReadPodField<uint8_t>(objBytes, kGrassObjActiveFlagOffset);
        const uint8_t deadFlag = ReadPodField<uint8_t>(objBytes, kGrassObjDeadFlagOffset);
        if (activeFlag == 0u || deadFlag != 0u) {
            continue;
        }

        const uint32_t typeId = ReadPodField<uint32_t>(objBytes, kGrassObjTypeIdOffset);
        if (typeId != kGrassUnitTypeInfantry) {
            continue;
        }

        // Strict Fog-of-War filter: hidden enemy infantry must not rustle grass.
        if (!IsGrassObjectVisibleToPlayer(objBytes, localPlayer)) {
            continue;
        }

        // Only moving infantry rustles grass/bushes; stationary/prone soldiers leave foliage undisturbed.
        const int32_t movingState = ReadPodField<int32_t>(objBytes, kGrassCharMovingStateOffset);
        if (movingState <= 0) {
            continue;
        }

        const float x = ReadPodField<float>(objBytes, kGrassObjPosXOffset);
        const float y = ReadPodField<float>(objBytes, kGrassObjPosYOffset);
        const float z = ReadPodField<float>(objBytes, kGrassObjPosZOffset);
        if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z)) {
            continue;
        }

        EmitBender(
            outBenders, outCount, cap,
            x, y, z,
            kGrassBenderInfantryRadius,
            kGrassBenderInfantryStrength,
            dx7_bridge::kGrassBenderFlagRustle
        );
    }

    // Require full circular sentinel-list structural integrity before keeping emitted benders.
    if (!listValid || cur != infList.head || infList.head->prev != prev) {
        outCount = startOutCount;
    }
}

void SafeCollectVehicleVectorBenders(
    const uint8_t* libBytes,
    const void* localPlayer,
    const void* landscapeWorld,
    BwDx7GrassBender* outBenders,
    uint32_t& outCount,
    uint32_t cap
) noexcept {
    const uint32_t savedCount = outCount;
    __try {
        CollectVehicleVectorBenders(libBytes, localPlayer, landscapeWorld, outBenders, outCount, cap);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        outCount = savedCount;
    }
}

void SafeCollectInfantryListBenders(
    const uint8_t* libBytes,
    const void* localPlayer,
    BwDx7GrassBender* outBenders,
    uint32_t& outCount,
    uint32_t cap
) noexcept {
    const uint32_t savedCount = outCount;
    __try {
        CollectInfantryListBenders(libBytes, localPlayer, outBenders, outCount, cap);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        outCount = savedCount;
    }
}

const void* SafeReadPointerSlot(uintptr_t slotAddr) noexcept {
    if (slotAddr == 0u) {
        return nullptr;
    }
    __try {
        return *reinterpret_cast<const void* const*>(slotAddr);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
}

uint32_t SafeCollectGrassBendersFromSlot(
    uintptr_t objectLibrarySlotAddr,
    uintptr_t playerLibrarySlotAddr,
    BwDx7GrassBender* outBenders,
    uint32_t maxBenders,
    const void* landscapeWorld
) noexcept {
    if (objectLibrarySlotAddr == 0u || playerLibrarySlotAddr == 0u ||
        !outBenders || maxBenders == 0u) {
        return 0u;
    }
    const void* const objectLibrary = SafeReadPointerSlot(objectLibrarySlotAddr);
    const void* const playerLibrary = SafeReadPointerSlot(playerLibrarySlotAddr);
    if (!objectLibrary || !playerLibrary) {
        return 0u;
    }
    return CollectGrassBenders(objectLibrary, playerLibrary, outBenders, maxBenders, landscapeWorld);
}

void __fastcall HookedLandscapeTick(void* landscape, void* /*edx*/, uint32_t dt) {
    const bool activePaused = IsActivePauseEngaged();
    const uint32_t effectiveDt = EffectiveLandscapeDeltaMs(dt, activePaused);
    g_simClock.Advance(landscape, dt, activePaused);
    NotifyBlastCutoutLandscapeObserved(landscape);
    LandscapeTickFn orig = g_origLandscapeTick.load(std::memory_order_acquire);
    if (orig) {
        orig(landscape, effectiveDt);
    }
}

void __fastcall HookedOnMissionStartFinal(void* mission, void* /*edx*/) {
    HandleGrassBridgeMissionStartFinal(mission);
    MissionStartFinalFn orig = g_origMissionStartFinal.load(std::memory_order_acquire);
    if (orig) {
        orig(mission);
    }
}

void OnPreWorldGeometryEndGrass(dx7_bridge::SceneMode mode) noexcept {
    RenderPassBridgeClient& bridge = GetRenderPassBridgeClient();

    if (!g_installed.load(std::memory_order_acquire) ||
        mode != dx7_bridge::SceneMode::Mission) {
        bridge.SubmitGrassBenders(nullptr, 0u);
        return;
    }

    bridge.SetSimTime(GetMissionSimTimeSec());

    const uintptr_t objLibSlot = g_objectLibrarySlotAddr.load(std::memory_order_acquire);
    const uintptr_t playerLibSlot = g_playerLibrarySlotAddr.load(std::memory_order_acquire);
    if (objLibSlot == 0u || playerLibSlot == 0u) {
        bridge.SubmitGrassBenders(nullptr, 0u);
        return;
    }

    BwDx7GrassBender benders[dx7_bridge::kMaxSubmittedGrassBenders]{};
    const uint32_t count = SafeCollectGrassBendersFromSlot(
        objLibSlot,
        playerLibSlot,
        benders,
        dx7_bridge::kMaxSubmittedGrassBenders,
        GetObservedLandscapeWorld()
    );

    if (count > 0u) {
        bridge.SubmitGrassBenders(benders, count);
    } else {
        bridge.SubmitGrassBenders(nullptr, 0u);
    }
}

void OnMissionLifecycleChangedGrass(void* previousMission, void* currentMission) {
    if (previousMission != currentMission) {
        ResetMissionSimTime();
        RenderPassBridgeClient& bridge = GetRenderPassBridgeClient();
        bridge.SetSimTime(0.0f);
        bridge.SubmitGrassBenders(nullptr, 0u);
    }
}

} // namespace

float MissionSimClock::Advance(const void* landscape, uint32_t dtMs, bool activePauseEngaged) noexcept {
    std::lock_guard<std::mutex> lock(accumMutex_);
    if (landscape != nullptr) {
        const void* const prev = lastLandscape_.load(std::memory_order_relaxed);
        if (prev != nullptr && prev != landscape) {
            accumSec_ = 0.0;
        }
        lastLandscape_.store(landscape, std::memory_order_release);
    }

    const uint32_t effectiveDt = EffectiveLandscapeDeltaMs(dtMs, activePauseEngaged);
    if (effectiveDt > 0u) {
        accumSec_ += static_cast<double>(effectiveDt) / 1000.0;
        if (accumSec_ >= kMissionSimClockWrapPeriodSec) {
            accumSec_ = std::fmod(accumSec_, kMissionSimClockWrapPeriodSec);
        }
    }

    const float outSec = static_cast<float>(accumSec_);
    simTimeSec_.store(outSec, std::memory_order_release);
    return outSec;
}

void MissionSimClock::Reset() noexcept {
    std::lock_guard<std::mutex> lock(accumMutex_);
    accumSec_ = 0.0;
    lastLandscape_.store(nullptr, std::memory_order_release);
    simTimeSec_.store(0.0f, std::memory_order_release);
}

float MissionSimClock::GetSeconds() const noexcept {
    return simTimeSec_.load(std::memory_order_acquire);
}

const void* MissionSimClock::GetLastLandscape() const noexcept {
    return lastLandscape_.load(std::memory_order_acquire);
}

uint32_t CollectGrassBenders(
    const void* objectLibrary,
    const void* playerLibrary,
    BwDx7GrassBender* outBenders,
    uint32_t maxBenders,
    const void* landscapeWorld
) noexcept {
    if (!objectLibrary || !playerLibrary || !outBenders || maxBenders == 0u) {
        return 0u;
    }

    const void* const localPlayer = SafeResolveLocalPlayerSeh(playerLibrary);
    if (!localPlayer) {
        return 0u;
    }

    const uint32_t cap = std::min(maxBenders, dx7_bridge::kMaxSubmittedGrassBenders);
    const auto* const libBytes = static_cast<const uint8_t*>(objectLibrary);
    uint32_t outCount = 0u;

    SafeCollectVehicleVectorBenders(libBytes, localPlayer, landscapeWorld, outBenders, outCount, cap);
    if (outCount < cap) {
        SafeCollectInfantryListBenders(libBytes, localPlayer, outBenders, outCount, cap);
    }
    return outCount;
}

float GetMissionSimTimeSec() noexcept {
    return g_simClock.GetSeconds();
}

void ResetMissionSimTime() noexcept {
    g_simClock.Reset();
}

const void* GetObservedLandscapeWorld() noexcept {
    return g_simClock.GetLastLandscape();
}

void HandleGrassBridgeMissionStartFinal(void* mission) noexcept {
    NotifyActivePauseMissionStartFinal(mission);
    NotifyBlastCutoutMissionStartFinal(mission);
    ResetMissionSimTime();
    RenderPassBridgeClient& bridge = GetRenderPassBridgeClient();
    bridge.SetSimTime(0.0f);
    bridge.SubmitGrassBenders(nullptr, 0u);
}

bool InstallGrassBridgePatch(const Config& cfg) {
    if (!cfg.enabled) {
        return false;
    }

    bool expected = false;
    if (!g_installed.compare_exchange_strong(expected, true)) {
        return true;
    }

    void* const exeBase = GetModuleHandleW(nullptr);
    const auto landscapeTickAddr = ScanModuleSectionUnique(
        exeBase, sig::kLandscapeTick.section, sig::kLandscapeTick.pattern);
    const auto missionStartFinalAddr = ScanModuleSectionUnique(
        exeBase, sig::kMissionStartFinal.section, sig::kMissionStartFinal.pattern);

    uintptr_t resolvedObjSlot = 0u;
    uintptr_t resolvedPlayerSlot = 0u;
    const auto dataSection = FindModuleSection(exeBase, ".data");
    const auto objLibMatch = ScanModuleSectionUnique(
        exeBase, sig::kObjectLibrarySlot.section, sig::kObjectLibrarySlot.pattern);
    const auto playerLibMatch = ScanModuleSectionUnique(
        exeBase, sig::kPlayerLibrarySlot.section, sig::kPlayerLibrarySlot.pattern);
    if (dataSection && dataSection->size >= sizeof(void*)) {
        const uintptr_t dataStart = reinterpret_cast<uintptr_t>(dataSection->start);
        const uintptr_t dataEnd = dataStart + dataSection->size;
        const uintptr_t maxSlotAddr = dataEnd - sizeof(void*);
        if (dataEnd >= dataStart) {
            if (objLibMatch) {
                const auto objSlotVa = sig::DecodeObjectLibrarySlotVa(
                    reinterpret_cast<const uint8_t*>(*objLibMatch), 16u);
                if (objSlotVa && *objSlotVa >= dataStart && *objSlotVa <= maxSlotAddr) {
                    resolvedObjSlot = static_cast<uintptr_t>(*objSlotVa);
                }
            }
            if (playerLibMatch) {
                const auto playerSlotVa = sig::DecodePlayerLibrarySlotVa(
                    reinterpret_cast<const uint8_t*>(*playerLibMatch), 16u);
                if (playerSlotVa && *playerSlotVa >= dataStart && *playerSlotVa <= maxSlotAddr) {
                    resolvedPlayerSlot = static_cast<uintptr_t>(*playerSlotVa);
                }
            }
        }
    }

    if (!landscapeTickAddr && (resolvedObjSlot == 0u || resolvedPlayerSlot == 0u)) {
        BW_LOG_WARN("GrassBridge: failed to resolve both CLandscape::Tick and ObjectLibrary/PlayerLibrary slots.");
        g_installed.store(false, std::memory_order_release);
        return false;
    }

    g_simClock.Reset();
    g_objectLibrarySlotAddr.store(resolvedObjSlot, std::memory_order_release);
    g_playerLibrarySlotAddr.store(resolvedPlayerSlot, std::memory_order_release);

    auto installOne = [](uintptr_t addr, void* detour, void*& targetSlot, auto& origAtomic, const char* label) -> bool {
        void* const target = reinterpret_cast<void*>(addr);
        void* orig = nullptr;
        const MH_STATUS createSt = MH_CreateHook(target, detour, &orig);
        if (createSt != MH_OK) {
            BW_LOG_ERROR("GrassBridge: MH_CreateHook(%s) failed: %d", label, static_cast<int>(createSt));
            return false;
        }
        targetSlot = target;
        using FnType = decltype(origAtomic.load());
        origAtomic.store(reinterpret_cast<FnType>(orig), std::memory_order_release);

        const MH_STATUS enableSt = MH_EnableHook(target);
        if (enableSt != MH_OK) {
            BW_LOG_ERROR("GrassBridge: MH_EnableHook(%s) failed: %d", label, static_cast<int>(enableSt));
            MH_RemoveHook(target);
            targetSlot = nullptr;
            origAtomic.store(nullptr, std::memory_order_release);
            return false;
        }
        return true;
    };

    if (landscapeTickAddr) {
        if (!installOne(*landscapeTickAddr, reinterpret_cast<void*>(&HookedLandscapeTick),
                        g_landscapeTickTarget, g_origLandscapeTick, "Landscape::Tick")) {
            UninstallGrassBridgePatch();
            return false;
        }
    } else {
        BW_LOG_WARN("GrassBridge: CLandscape::Tick signature not found; pause-aware simTime disabled.");
    }

    if (missionStartFinalAddr) {
        if (!installOne(*missionStartFinalAddr, reinterpret_cast<void*>(&HookedOnMissionStartFinal),
                        g_missionStartFinalTarget, g_origMissionStartFinal, "OnMissionStartFinal")) {
            UninstallGrassBridgePatch();
            return false;
        }
    } else {
        BW_LOG_WARN("GrassBridge: OnMissionStartFinal signature not found; in-place mission restart clock reset unavailable.");
    }

    if (resolvedObjSlot == 0u || resolvedPlayerSlot == 0u) {
        BW_LOG_WARN(
            "GrassBridge: library slot unavailable (ObjectLib=0x%08X, PlayerLib=0x%08X); interactive grass bending disabled (fail-closed for FoW safety).",
            static_cast<unsigned>(resolvedObjSlot),
            static_cast<unsigned>(resolvedPlayerSlot)
        );
    }

    // Ensure MissionTracker (Mission::Tick, MissionCleanup, MissionDestructor) is active
    // even when all other version.dll QoL/lighting/loot toggles are disabled in soa_bw.ini,
    // so OnMissionLifecycleChangedGrass always fires on mission exit/switch.
    InstallMissionTracker();

    RegisterMissionLifecycleCallback(&OnMissionLifecycleChangedGrass);
    RegisterPreWorldGeometryEndCallback(&OnPreWorldGeometryEndGrass);

    BW_LOG_INFO(
        "GrassBridge: active (LandscapeTick=0x%08X, MissionStartFinal=0x%08X, ObjectLibSlot=0x%08X, PlayerLibSlot=0x%08X).",
        landscapeTickAddr ? static_cast<unsigned>(*landscapeTickAddr) : 0u,
        missionStartFinalAddr ? static_cast<unsigned>(*missionStartFinalAddr) : 0u,
        static_cast<unsigned>(resolvedObjSlot),
        static_cast<unsigned>(resolvedPlayerSlot)
    );
    return true;
}

void UninstallGrassBridgePatch() {
    if (!g_installed.exchange(false)) {
        return;
    }

    UnregisterPreWorldGeometryEndCallback(&OnPreWorldGeometryEndGrass);
    UnregisterMissionLifecycleCallback(&OnMissionLifecycleChangedGrass);

    if (g_missionStartFinalTarget) {
        MH_DisableHook(g_missionStartFinalTarget);
        MH_RemoveHook(g_missionStartFinalTarget);
        g_missionStartFinalTarget = nullptr;
    }
    g_origMissionStartFinal.store(nullptr, std::memory_order_release);

    if (g_landscapeTickTarget) {
        MH_DisableHook(g_landscapeTickTarget);
        MH_RemoveHook(g_landscapeTickTarget);
        g_landscapeTickTarget = nullptr;
    }
    g_origLandscapeTick.store(nullptr, std::memory_order_release);
    g_objectLibrarySlotAddr.store(0u, std::memory_order_release);
    g_playerLibrarySlotAddr.store(0u, std::memory_order_release);
    g_simClock.Reset();

    RenderPassBridgeClient& bridge = GetRenderPassBridgeClient();
    bridge.SetSimTime(0.0f);
    bridge.SubmitGrassBenders(nullptr, 0u);
}

} // namespace bw
