#include "hook/patch_grass_bridge.h"

#include "common/bw_aob.h"
#include "common/bw_logger.h"
#include "common/bw_signatures.h"
#include "hook/bw_runtime.h"
#include "hook/patch_active_pause.h"
#include "hook/patch_blast_cutout.h"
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

uint32_t CollectGrassBendersUnchecked(
    const void* objectLibrary,
    BwDx7GrassBender* outBenders,
    uint32_t maxBenders
) noexcept {
    if (!objectLibrary || !outBenders || maxBenders == 0u) {
        return 0u;
    }

    const uint32_t cap = std::min(maxBenders, dx7_bridge::kMaxSubmittedGrassBenders);
    const auto* const libBytes = static_cast<const uint8_t*>(objectLibrary);
    const uintptr_t beginAddr = ReadPodField<uintptr_t>(libBytes, kGrassObjLibVecBeginOffset);
    const uintptr_t endAddr = ReadPodField<uintptr_t>(libBytes, kGrassObjLibVecEndOffset);

    if (beginAddr == 0u || endAddr <= beginAddr) {
        return 0u;
    }
    if ((beginAddr % sizeof(void*)) != 0u) {
        return 0u;
    }
    const uintptr_t span = endAddr - beginAddr;
    if ((span % sizeof(void*)) != 0u) {
        return 0u;
    }

    const size_t objCount = span / sizeof(void*);
    if (objCount == 0u || objCount > kGrassMaxObjectLibraryEntries) {
        return 0u;
    }

    const auto* const objects = reinterpret_cast<const void* const*>(beginAddr);
    uint32_t outCount = 0u;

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

        const uint32_t typeId = ReadPodField<uint32_t>(objBytes, kGrassObjTypeIdOffset);
        float radius = 0.0f;
        float strength = 0.0f;
        uint32_t flags = 0u;
        if (typeId == kGrassUnitTypeInfantry) {
            radius = kGrassBenderInfantryRadius;
            strength = kGrassBenderInfantryStrength;
            flags = 0u;
        } else if (typeId == kGrassUnitTypeVehicle) {
            radius = kGrassBenderVehicleRadius;
            strength = kGrassBenderVehicleStrength;
            flags = dx7_bridge::kGrassBenderFlagVehicle;
        } else if (typeId == kGrassUnitTypeSpecial) {
            radius = kGrassBenderSpecialRadius;
            strength = kGrassBenderSpecialStrength;
            flags = dx7_bridge::kGrassBenderFlagVehicle;
        } else {
            continue;
        }

        const float x = ReadPodField<float>(objBytes, kGrassObjPosXOffset);
        const float y = ReadPodField<float>(objBytes, kGrassObjPosYOffset);
        const float z = ReadPodField<float>(objBytes, kGrassObjPosZOffset);
        if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z)) {
            continue;
        }

        BwDx7GrassBender& dst = outBenders[outCount++];
        dst.pos[0] = x;
        dst.pos[1] = y;
        dst.pos[2] = z;
        dst.radius = radius;
        dst.strength = strength;
        dst.flags = flags;
    }

    return outCount;
}

uint32_t SafeCollectGrassBendersFromSlot(
    uintptr_t objectLibrarySlotAddr,
    BwDx7GrassBender* outBenders,
    uint32_t maxBenders
) noexcept {
    if (objectLibrarySlotAddr == 0u || !outBenders || maxBenders == 0u) {
        return 0u;
    }
    __try {
        const void* const objectLibrary =
            *reinterpret_cast<const void* const*>(objectLibrarySlotAddr);
        if (!objectLibrary) {
            return 0u;
        }
        return CollectGrassBendersUnchecked(objectLibrary, outBenders, maxBenders);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0u;
    }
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
    if (objLibSlot == 0u) {
        bridge.SubmitGrassBenders(nullptr, 0u);
        return;
    }

    BwDx7GrassBender benders[dx7_bridge::kMaxSubmittedGrassBenders]{};
    const uint32_t count = SafeCollectGrassBendersFromSlot(
        objLibSlot,
        benders,
        dx7_bridge::kMaxSubmittedGrassBenders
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
    BwDx7GrassBender* outBenders,
    uint32_t maxBenders
) noexcept {
    __try {
        return CollectGrassBendersUnchecked(objectLibrary, outBenders, maxBenders);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0u;
    }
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
    const auto dataSection = FindModuleSection(exeBase, ".data");
    const auto objLibMatch = ScanModuleSectionUnique(
        exeBase, sig::kObjectLibrarySlot.section, sig::kObjectLibrarySlot.pattern);
    if (dataSection && dataSection->size >= sizeof(void*) && objLibMatch) {
        const auto objSlotVa = sig::DecodeObjectLibrarySlotVa(
            reinterpret_cast<const uint8_t*>(*objLibMatch), 16u);
        const uintptr_t dataStart = reinterpret_cast<uintptr_t>(dataSection->start);
        const uintptr_t dataEnd = dataStart + dataSection->size;
        const uintptr_t maxSlotAddr = dataEnd - sizeof(void*);
        if (objSlotVa && dataEnd >= dataStart &&
            *objSlotVa >= dataStart && *objSlotVa <= maxSlotAddr) {
            resolvedObjSlot = static_cast<uintptr_t>(*objSlotVa);
        }
    }

    if (!landscapeTickAddr && resolvedObjSlot == 0u) {
        BW_LOG_WARN("GrassBridge: failed to resolve both CLandscape::Tick and ObjectLibrary slot.");
        g_installed.store(false, std::memory_order_release);
        return false;
    }

    g_simClock.Reset();
    g_objectLibrarySlotAddr.store(resolvedObjSlot, std::memory_order_release);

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

    if (resolvedObjSlot == 0u) {
        BW_LOG_WARN("GrassBridge: ObjectLibrary slot not resolved; interactive grass bending disabled.");
    }

    // Ensure MissionTracker (Mission::Tick, MissionCleanup, MissionDestructor) is active
    // even when all other version.dll QoL/lighting/loot toggles are disabled in soa_bw.ini,
    // so OnMissionLifecycleChangedGrass always fires on mission exit/switch.
    InstallMissionTracker();

    RegisterMissionLifecycleCallback(&OnMissionLifecycleChangedGrass);
    RegisterPreWorldGeometryEndCallback(&OnPreWorldGeometryEndGrass);

    BW_LOG_INFO(
        "GrassBridge: active (LandscapeTick=0x%08X, MissionStartFinal=0x%08X, ObjectLibSlot=0x%08X).",
        landscapeTickAddr ? static_cast<unsigned>(*landscapeTickAddr) : 0u,
        missionStartFinalAddr ? static_cast<unsigned>(*missionStartFinalAddr) : 0u,
        static_cast<unsigned>(resolvedObjSlot)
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
    g_simClock.Reset();

    RenderPassBridgeClient& bridge = GetRenderPassBridgeClient();
    bridge.SetSimTime(0.0f);
    bridge.SubmitGrassBenders(nullptr, 0u);
}

} // namespace bw
