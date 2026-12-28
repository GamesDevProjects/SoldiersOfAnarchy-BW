#pragma once

#include "common/bw_config.h"
#include "common/bw_dx7_bridge_abi.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <mutex>

namespace bw {

// Verified CY2KKIObjectLibrary / object offsets for grass bending (identical in RU & EN v1.1.2.178).
inline constexpr size_t kGrassObjLibVecBeginOffset = 0x6Cu;
inline constexpr size_t kGrassObjLibVecEndOffset   = 0x70u;
inline constexpr size_t kGrassObjTypeIdOffset      = 0x08u;
inline constexpr size_t kGrassObjDeadFlagOffset    = 0x50u;
inline constexpr size_t kGrassObjPosXOffset        = 0x54u;
inline constexpr size_t kGrassObjPosYOffset        = 0x58u;
inline constexpr size_t kGrassObjPosZOffset        = 0x5Cu;
inline constexpr size_t kGrassObjActiveFlagOffset  = 0xB4u;

inline constexpr uint32_t kGrassUnitTypeInfantry   = 0u;
inline constexpr uint32_t kGrassUnitTypeVehicle    = 4u;
inline constexpr uint32_t kGrassUnitTypeSpecial    = 13u; // 0x0D helicopter / special

inline constexpr float kGrassBenderInfantryRadius   = 0.70f;
inline constexpr float kGrassBenderInfantryStrength = 0.75f;
inline constexpr float kGrassBenderVehicleRadius    = 2.50f;
inline constexpr float kGrassBenderVehicleStrength  = 1.00f;
inline constexpr float kGrassBenderSpecialRadius    = 3.20f;
inline constexpr float kGrassBenderSpecialStrength  = 0.90f;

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

// Pure read-only SEH-guarded collector harvesting active, alive ground units and vehicles
// (typeId 0 = infantry, 4 = vehicle, 13 = special/heli; active != 0 && dead == 0; finite coords)
// from CY2KKIObjectLibrary [lib+0x6C]/[lib+0x70] with full bounds/alignment validation.
uint32_t CollectGrassBenders(
    const void* objectLibrary,
    BwDx7GrassBender* outBenders,
    uint32_t maxBenders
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
