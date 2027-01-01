#pragma once

#include "common/bw_config.h"
#include "common/bw_dx7_bridge_abi.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <mutex>

namespace bw {

// Verified CY2KKIObjectLibrary / object offsets for grass & bush bending (identical in RU & EN v1.1.2.178).
// Partition verified from CY2KKIObjectLibrary::RegisterObject (0x005AA570) and retail constructors:
//   +0x30 / +0x34: std::list<Obj*>   (RetailVisibilityList) - all infantry (CY2KKIChar, typeId == 4)
//   +0x6C / +0x70: std::vector<Obj*> - loot/crates/mines ONLY (typeId 5, 10, 11, 12, 16, 17)
//   +0x88 / +0x8C: std::vector<Obj*> - vehicles & helicopters (CY2KKIUnit, typeId == 0) + airstrike jets (typeId == 13)
inline constexpr size_t kGrassObjLibInfantryListOffset   = 0x30u; // RetailVisibilityList {head +0x30, size +0x34}
inline constexpr size_t kGrassObjLibVehicleVecBeginOffset = 0x88u;
inline constexpr size_t kGrassObjLibVehicleVecEndOffset   = 0x8Cu;

inline constexpr size_t kGrassObjClassIdOffset           = 0x04u; // uint32_t factory classId (0..22 vehicles/helis/jets, 0xBBC char)
inline constexpr size_t kGrassObjTypeIdOffset            = 0x08u; // uint32_t 0 = vehicle/heli (CY2KKIUnit), 4 = infantry (CY2KKIChar), 13 = airstrike jet (0x743950)
inline constexpr size_t kGrassObjDeadFlagOffset          = 0x50u; // uint8_t  0 = alive
inline constexpr size_t kGrassObjPosXOffset              = 0x54u; // float
inline constexpr size_t kGrassObjPosYOffset              = 0x58u; // float
inline constexpr size_t kGrassObjPosZOffset              = 0x5Cu; // float
inline constexpr size_t kGrassObjYawRadiansOffset        = 0x98u; // float    Z-axis yaw; local +Y hull axis -> (sin(yaw), cos(yaw))
inline constexpr size_t kGrassObjScaleOffset             = 0x9Cu; // float    object scale multiplier (default 1.0f)
inline constexpr size_t kGrassObjRenderItemOffset        = 0xB0u; // CY2KItem*
inline constexpr size_t kGrassObjActiveFlagOffset        = 0xB4u; // uint8_t  != 0 = active on map
inline constexpr size_t kGrassObjVisibleFlagOffset       = 0xB5u; // uint8_t  != 0 = visible (cleared by FoW)
inline constexpr size_t kGrassObjVisibilityListOffset    = 0xE8u; // RetailVisibilityList {head +0xE8, size +0xEC}
inline constexpr size_t kGrassRenderItemFadeAlphaOffset  = 0x8Cu; // float fadeAlpha
inline constexpr float  kGrassMinVisibleFadeAlpha        = 0.01f;

// Verified subclass POD offsets (identical in RU & EN v1.1.2.178):
// - Char::IsMoving (vfunc+0x304 @ 0x6FE8B0 RU / 0x6FE8F0 EN): *(int32_t*)(char + 0x310) > 0
// - Y2KKIUnitHeli (0x744C10 RU / 0x744C50 EN, classId 8/9/11/12):
//     +0x46C: Y2KKIUtil_Rotor* mainRotor
//     +0x4B8: uint32_t flightState (0=grounded, 1=TakeOff, 2=flying, 3=landing)
//     +0x4BC: float currentRotorHubOffsetZ (live animated rotor hub Z minus obj.z in TakeOff::Tick)
//     +0x4C0: float startRotorHubOffsetZ (initial grounded rotor hub Z minus obj.z in TakeOff::OnStart)
// - Y2KKIUtil_Rotor (0x74BA10 RU / 0x74BA50 EN): float maxRpm at +0x08 (cap = maxRpm * 1.25f), float currentSpeed at +0x10
inline constexpr size_t   kGrassCharMovingStateOffset      = 0x310u;
inline constexpr size_t   kGrassHeliMainRotorOffset        = 0x46Cu;
inline constexpr size_t   kGrassHeliFlightStateOffset      = 0x4B8u;
inline constexpr size_t   kGrassHeliRotorOffsetCurZ        = 0x4BCu;
inline constexpr size_t   kGrassHeliRotorOffsetStartZ      = 0x4C0u;
inline constexpr uint32_t kGrassHeliFlightStateTakeOff     = 1u;
inline constexpr float    kGrassHeliMaxAnimLift            = 20.0f;
inline constexpr size_t   kGrassRotorMaxRpmOffset          = 0x08u;
inline constexpr size_t   kGrassRotorCurrentSpeedOffset    = 0x10u;
inline constexpr float    kGrassRotorSpeedCapMultiplier    = 1.25f;

inline constexpr uint32_t kGrassUnitTypeVehicle          = 0u;  // CY2KKIUnit (vehicles & helicopters)
inline constexpr uint32_t kGrassUnitTypeInfantry         = 4u;  // CY2KKIChar (infantry)
inline constexpr uint32_t kGrassUnitTypeJet              = 13u; // 0x0D airstrike jet (0x743950), skipped

// Verified CY2KKIUnit classIds from factory 0x005AC400 & data/ObjData/Units.olb (RU == EN).
inline constexpr uint32_t kGrassVehClassHummer           = 0u;
inline constexpr uint32_t kGrassVehClassUral             = 1u;
inline constexpr uint32_t kGrassVehClassFloggerJet       = 2u;
inline constexpr uint32_t kGrassVehClass2S3              = 3u;
inline constexpr uint32_t kGrassVehClassBtr80            = 4u;
inline constexpr uint32_t kGrassVehClassBm21             = 5u;
inline constexpr uint32_t kGrassVehClassBmp1             = 6u;
inline constexpr uint32_t kGrassVehClassBull             = 7u;
inline constexpr uint32_t kGrassVehClassHindHeli         = 8u;
inline constexpr uint32_t kGrassVehClassHipHeli          = 9u;
inline constexpr uint32_t kGrassVehClassFulcrumJet       = 10u;
inline constexpr uint32_t kGrassVehClassMd500Heli        = 11u;
inline constexpr uint32_t kGrassVehClassOh58Heli         = 12u;
inline constexpr uint32_t kGrassVehClassT80              = 13u;
inline constexpr uint32_t kGrassVehClassT55              = 14u;
inline constexpr uint32_t kGrassVehClassShilka           = 15u;
inline constexpr uint32_t kGrassVehClassM1A1             = 16u;
inline constexpr uint32_t kGrassVehClassVulcan           = 17u;
inline constexpr uint32_t kGrassVehClassWolf             = 18u;
inline constexpr uint32_t kGrassVehClassGaz              = 19u;
inline constexpr uint32_t kGrassVehClassGaz2             = 20u;
inline constexpr uint32_t kGrassVehClassRager            = 21u;
inline constexpr uint32_t kGrassVehClassEagleJet         = 22u;

inline constexpr float kGrassBenderInfantryRadius        = 1.00f;
inline constexpr float kGrassBenderInfantryStrength      = 0.90f;
inline constexpr float kGrassBenderVehicleStrength       = 2.25f;

// Helicopter 4-phase rotor downwash tuning constants (true SoA world units; cruise height ~= 3.0..3.6).
inline constexpr float kGrassHeliHullFadeEndAlt          = 0.50f;
inline constexpr float kGrassHeliPushFadeStartAlt        = 0.15f;
inline constexpr float kGrassHeliPushFadeEndAlt          = 1.25f;
inline constexpr float kGrassHeliPushMaxStrength         = 0.60f;
inline constexpr float kGrassHeliRustleFadeStartAlt      = 6.00f;
inline constexpr float kGrassHeliRustleFadeEndAlt        = 11.00f;
inline constexpr float kGrassHeliRustleMaxStrength       = 1.15f;
inline constexpr float kGrassHeliMinActiveRpmNorm        = 0.02f;

inline constexpr size_t kGrassMaxObjectLibraryEntries = 65536u;
inline constexpr double kMissionSimClockWrapPeriodSec = 86400.0;

// Thread-safe pause-aware simulation clock driven by CLandscape::Tick.
// Accumulates effectiveDt (0 while Tactical Active Pause is engaged), resets on
// mission lifecycle change, MissionStartFinal, or landscape pointer change, and
// wraps cleanly at kMissionSimClockWrapPeriodSec to preserve float32 precision.
class MissionSimClock {
public:
    // Advances the clock by effectiveDt milliseconds (after ActivePause gating).
    // Automatically resets to 0.0 when landscape changes to a different non-null pointer.
    float Advance(const void* landscape, uint32_t dtMs, bool activePauseEngaged) noexcept;

    // Resets accumulated time to 0.0 and clears tracked landscape pointer.
    void Reset() noexcept;

    // Lock-free atomic read of current simulation time in seconds.
    float GetSeconds() const noexcept;

    // Lock-free atomic read of last observed non-null CLandscape* pointer.
    const void* GetLastLandscape() const noexcept;

private:
    std::atomic<float> simTimeSec_{0.0f};
    std::atomic<const void*> lastLandscape_{nullptr};
    std::mutex accumMutex_;
    double accumSec_ = 0.0;
};

// Pure read-only SEH-guarded collector harvesting FoW-visible bending sources (fails closed
// when playerLibrary or local player cannot be resolved):
//   - Ground vehicles (typeId == 0 from std::vector<Obj*> [lib+0x88/+0x8C], skipping airstrike jets
//     typeId == 13 and classId 2/10/22)
//     -> 1, 2, or 3 hull-calibrated lengthwise Push benders along (sin(yaw), cos(yaw)) with signed centerOffset.
//   - Helicopters (typeId == 0, classId 8/9/11/12, Y2KKIUnitHeli, from [lib+0x88/+0x8C])
//     -> 4-phase fuselage Push + ground-projected coaxial rotor Push & Rustle using landscapeWorld heightmap
//        and smooth TakeOff animated rotor-hub lift (+0x4B8/+0x4BC/+0x4C0).
//   - Moving infantry (typeId == 4 from RetailVisibilityList [lib+0x30/+0x34], active != 0 && dead == 0,
//     [unit+0x310] > 0)
//     -> 1 Rustle bender (no flattening).
uint32_t CollectGrassBenders(
    const void* objectLibrary,
    const void* playerLibrary,
    BwDx7GrassBender* outBenders,
    uint32_t maxBenders,
    const void* landscapeWorld = nullptr
) noexcept;

// Lock-free atomic accessors for the global pause-aware Mission simulation clock
// and last observed CLandscape* pointer (shared with patch_active_pause).
float GetMissionSimTimeSec() noexcept;
void ResetMissionSimTime() noexcept;
const void* GetObservedLandscapeWorld() noexcept;

// Testable OnMissionStartFinal reset handler: notifies ActivePause (no-op when disabled),
// resets MissionSimClock, and clears bridge simTime + grass benders even when ActivePause=0.
void HandleGrassBridgeMissionStartFinal(void* mission) noexcept;

// Installs single-owner CLandscape::Tick and OnMissionStartFinal hooks (always active when
// cfg.enabled is true, even when ActivePause=0), ensures MissionTracker is active, and
// registers the PreWorldGeometryEnd grass simTime/bender bridge callback.
bool InstallGrassBridgePatch(const Config& cfg);
void UninstallGrassBridgePatch();

} // namespace bw
