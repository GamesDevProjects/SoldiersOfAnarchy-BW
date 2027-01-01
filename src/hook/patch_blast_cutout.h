#pragma once

#include "common/bw_config.h"
#include "common/bw_dx7_bridge_abi.h"

#include <cstddef>
#include <cstdint>
#include <list>
#include <mutex>
#include <string>
#include <string_view>
#include <type_traits>
#include <unordered_map>

namespace bw {

// Verified FX object field offsets (identical in RU & EN v1.1.2.178).
inline constexpr size_t kBlastFxNodeParentOffset = 0x34u;
inline constexpr size_t kBlastFxNodeTransformVfuncSlot = 0x58u / sizeof(void*);
inline constexpr size_t kBlastFxCurTimeOffset = 0x38u;
inline constexpr size_t kBlastFxStartTimeOffset = 0x3Cu;
inline constexpr size_t kBlastFxEndTimeOffset = 0x40u;
inline constexpr size_t kBlastFxWorldPosOffset = 0x80u;      // ExpPart01, ShellHit, Fire01
inline constexpr size_t kBlastFxSizeOffsetParticle = 0xB0u;  // ExpPart01, ShellHit, Fire01
inline constexpr size_t kBlastFxSizeOffsetShape = 0xD8u;     // Ex01, FireShape01

// Verified CY2KLandscape world dimension offsets (identical in RU & EN v1.1.2.178).
inline constexpr size_t kBlastLandscapeWorldWidthOffset = 0x24u;
inline constexpr size_t kBlastLandscapeWorldHeightOffset = 0x28u;
inline constexpr uint32_t kBlastMinMapBound = 16u;
inline constexpr uint32_t kBlastMaxMapBound = 16384u;

inline constexpr uint32_t kMsvc6StringMaxLen = 4096u;
inline constexpr size_t kBlastFxTrackerMaxEntries = 4096u;
inline constexpr float kBlastFireRestampMinDist = 0.75f;
inline constexpr uint32_t kBlastFireRestampMinIntervalMs = 250u;
inline constexpr float kBlastRadiusScaleMin = 0.25f;
inline constexpr float kBlastRadiusScaleMax = 3.0f;
inline constexpr float kBlastMinFinalRadius = 0.35f;
inline constexpr float kBlastMinFinalStrength = 0.10f;
inline constexpr float kBlastAerialHeightFactor = 1.4f;

// Raw 16-byte POD matching retail MSVC6 std::string passed by value on Win32 x86 stack.
// Detours MUST extract the string before invoking orig(...) and forward this raw POD
// verbatim so the retail callee runs its own MSVC6 destructor exactly once.
struct Msvc6StringByVal {
    uint32_t allocPad;
    const char* ptr;
    uint32_t len;
    uint32_t cap;
};
static_assert(sizeof(Msvc6StringByVal) == 16, "Msvc6StringByVal must be 16 bytes");
static_assert(std::is_trivially_copyable_v<Msvc6StringByVal>, "Msvc6StringByVal must be trivially copyable POD");
static_assert(std::is_standard_layout_v<Msvc6StringByVal>, "Msvc6StringByVal must have standard layout");

// SEH-guarded extraction of (s.ptr, s.len) from an MSVC6 by-value string.
// Rejects null ptr, empty length, lengths > kMsvc6StringMaxLen, or unreadable memory.
bool ExtractMsvc6StringSafe(const Msvc6StringByVal& s, std::string& out) noexcept;

// Converts a retail ACP/CP1251 save path to UTF-16, resolves relative paths against baseDir
// (keeping absolute paths as-is), rejects empty or ".." traversal paths, and appends ".bwscorch".
std::wstring ResolveSidecarPathW(std::string_view retailSavePath, const std::wstring& baseDir);

enum class BlastFxKind : uint8_t {
    Ex01 = 0,
    ExpPart01 = 1,
    ShellHit = 2,
    FireShape01 = 3,
    Fire01 = 4,
};

const char* BlastFxKindName(BlastFxKind kind) noexcept;
bool IsBlastFireKind(BlastFxKind kind) noexcept;

// Computes a world-space burn stamp from FX class, position, terrain height, effectSize,
// and GrassBlastRadiusScale, applying aerial clearance attenuation and threshold culling.
bool ComputeBlastStamp(
    BlastFxKind kind,
    float x,
    float y,
    float z,
    float groundZ,
    float rawEffectSize,
    float radiusScale,
    uint32_t seed,
    BwDx7BlastStamp& outStamp
) noexcept;

// Thread-safe bounded (4096 entries) deduplication and fire-movement throttling tracker.
// - Explosions (Ex01, ExpPart01, ShellHit): stamp once per (fxPtr, startTime); re-allow on
//   startTime change, explicit Remove(fxPtr) on expiry, or non-wraparound curTime rewind.
// - Fires (FireShape01, Fire01): stamp on first active tick, then re-stamp only when moved >= 0.75m
//   and >= 250ms elapsed (modular uint32 wrap-safe), or on startTime change / Remove / curTime rewind.
class BlastFxTracker {
public:
    bool ShouldStamp(
        BlastFxKind kind,
        const void* fxPtr,
        uint32_t startTime,
        uint32_t curTime,
        float x,
        float y
    ) noexcept;

    void Remove(const void* fxPtr) noexcept;
    void Reset() noexcept;
    size_t Size() const noexcept;

private:
    struct TrackedEntry {
        uint32_t startTime = 0u;
        uint32_t lastStampMs = 0u;
        uint32_t lastSeenCurTime = 0u;
        float lastX = 0.0f;
        float lastY = 0.0f;
        bool isFire = false;
        std::list<const void*>::iterator orderIt;
    };

    mutable std::mutex mutex_;
    std::unordered_map<const void*, TrackedEntry> entries_;
    std::list<const void*> order_;
};

// Pure thread-safe state machine coordinating LoadMission(isSavegame) with trailing
// OnMissionStartFinal and MissionLifecycleCallback events so a freshly loaded sidecar
// is never wiped, while fresh mission starts and mission exits always clear the mask.
class BlastLifecycleCoordinator {
public:
    void BeginLoad(bool isSavegame) noexcept;
    void EndLoad(void* mission, bool loadSucceeded, bool sidecarLoaded) noexcept;

    // Returns true if the caller should clear the tracker & burn mask; false to preserve a loaded sidecar.
    bool ShouldClearOnMissionStartFinal(void* mission) noexcept;
    bool ShouldClearOnMissionLifecycle(void* previousMission, void* currentMission) noexcept;

    bool IsSkipNextMissionStartClearArmed() const noexcept;
    void Reset() noexcept;

private:
    mutable std::mutex mutex_;
    bool loadingSavegame_ = false;
    bool skipNextMissionStartClear_ = false;
    bool skipNextMissionEnterClear_ = false;
    void* loadedMission_ = nullptr;
};

// Integration notifications invoked by patch_grass_bridge (single owner of Landscape::Tick and MissionStartFinal).
void NotifyBlastCutoutLandscapeObserved(const void* landscape) noexcept;
void NotifyBlastCutoutMissionStartFinal(void* mission) noexcept;

// Observer callbacks for retail CY2KMission::SaveMission / LoadMission (avoids duplicate MinHooks).
using MissionSaveObserverFn = void(*)(const std::string& savePath, const std::wstring& exeDir);
using MissionLoadObserverFn = void(*)(const std::string& loadPath, bool isSavegame, const std::wstring& exeDir);
void RegisterMissionSaveLoadObserver(MissionSaveObserverFn onSave, MissionLoadObserverFn onLoad);
void UnregisterMissionSaveLoadObserver(MissionSaveObserverFn onSave, MissionLoadObserverFn onLoad);

// Installs all 5 FX ::Tick harvesters and SaveMission / LoadMission sidecar hooks.
bool InstallBlastCutoutPatch(const Config& cfg);
void UninstallBlastCutoutPatch();

} // namespace bw
