#include "hook/patch_camera.h"

#include "common/bw_aob.h"
#include "common/bw_logger.h"
#include "common/bw_signatures.h"
#include "hook/bw_input_guard.h"
#include "hook/bw_runtime.h"

#include <MinHook.h>
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <limits>

namespace bw {

namespace {

using CameraTickFn = void(__thiscall*)(void* cam, uint32_t dt);
using CameraWheelRayFn = void(__thiscall*)(void* cam, float distance);
using CameraContinuousRayFn = void(__thiscall*)(void* cam, Vec3* pos, Vec3* dir, float distance);
using CameraMoveIntegrateFn = bool(__thiscall*)(void* cam, Vec3* pos, Vec3* dir, float* param30, uint32_t dt);
using MissionInputAllowedFn = bool(__thiscall*)(void* mission);
using UiModalQueryFn = bool(__thiscall*)(void* uiContainer);

std::atomic<bool> g_installed{false};
std::atomic<bool> g_expandLimits{false};
std::atomic<bool> g_fixZoomDrift{false};
std::atomic<float> g_minHeight{1.5f};
std::atomic<float> g_maxHeight{150.0f};
std::atomic<float> g_fastMultiplier{1.0f};
std::atomic<bool> g_loggedBoundsApplied{false};

std::atomic<void*> g_modifiedCamera{nullptr};

void* g_camTickTarget = nullptr;
void* g_camWheelRayTarget = nullptr;
void* g_camContinuousRayTarget = nullptr;
void* g_camIntegrateTarget = nullptr;

std::atomic<CameraTickFn> g_origCamTick{nullptr};
std::atomic<CameraWheelRayFn> g_origCamWheelRay{nullptr};
std::atomic<CameraContinuousRayFn> g_origCamContinuousRay{nullptr};
std::atomic<CameraMoveIntegrateFn> g_origCamIntegrate{nullptr};

std::atomic<MissionInputAllowedFn> g_missionInputAllowed{nullptr};
std::atomic<UiModalQueryFn> g_uiModalQuery{nullptr};

template <typename T>
T ReadField(const void* base, size_t offset) {
    T val{};
    std::memcpy(&val, static_cast<const uint8_t*>(base) + offset, sizeof(T));
    return val;
}

template <typename T>
void WriteField(void* base, size_t offset, const T& val) {
    std::memcpy(static_cast<uint8_t*>(base) + offset, &val, sizeof(T));
}

void* ReadMissionCamera(const void* mission) {
    return mission ? ReadField<void*>(mission, kMissionCameraOffset) : nullptr;
}

void* ReadMissionUiContainer(const void* mission) {
    return mission ? ReadField<void*>(mission, kMissionUiContainerOffset) : nullptr;
}

uint32_t ReadCameraMode(const void* cam) {
    return ReadField<uint32_t>(cam, kCameraModeOffset);
}

bool ReadCameraInputBlocked(const void* cam) {
    return ReadField<uint8_t>(cam, kCameraInputBlockedOffset) != 0;
}

bool ReadCameraHeightClampEnabled(const void* cam) {
    return ReadField<uint8_t>(cam, kCameraHeightClampEnabledOffset) != 0;
}

bool ShouldApplyZoomDriftFix(const void* cam) {
    if (!cam) return false;
    return ReadCameraMode(cam) == 0 &&
           !ReadCameraInputBlocked(cam) &&
           ReadCameraHeightClampEnabled(cam);
}

bool CanBoostCamera(const void* cam) {
    const float mult = g_fastMultiplier.load(std::memory_order_acquire);
    if (mult <= 1.0f || !cam) {
        return false;
    }

    const bool shiftHeld = (GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0;
    if (!shiftHeld) {
        return false;
    }

    const bool anyEditFocused = IsAnyEditFocused();
    if (anyEditFocused) {
        return false;
    }

    void* const mission = GetActiveMission();
    if (!mission) {
        return false;
    }

    const bool isActiveMissionCam = (ReadMissionCamera(mission) == cam);
    if (!isActiveMissionCam) {
        return false;
    }

    const uint32_t mode = ReadCameraMode(cam);
    const bool inputBlocked = ReadCameraInputBlocked(cam);
    if (mode != 0 || inputBlocked) {
        return false;
    }

    if (!HasValidMissionInputObjects(mission)) {
        return false;
    }

    MissionInputAllowedFn inputAllowedFn = g_missionInputAllowed.load(std::memory_order_acquire);
    UiModalQueryFn uiModalQueryFn = g_uiModalQuery.load(std::memory_order_acquire);
    if (!inputAllowedFn || !uiModalQueryFn) {
        return false;
    }

    const bool missionInputAllowed = inputAllowedFn(mission);
    if (!missionInputAllowed) {
        return false;
    }

    void* const uiContainer = ReadMissionUiContainer(mission);
    if (!uiContainer) {
        return false;
    }

    const bool modalUiOpen = uiModalQueryFn(uiContainer);

    CameraBoostContext ctx{};
    ctx.fastMultiplier = mult;
    ctx.shiftHeld = shiftHeld;
    ctx.isActiveMissionCamera = isActiveMissionCam;
    ctx.cameraMode = mode;
    ctx.cameraInputBlocked = inputBlocked;
    ctx.missionInputAllowed = missionInputAllowed;
    ctx.modalUiOpen = modalUiOpen;
    ctx.anyEditFocused = anyEditFocused;
    return ShouldBoostCamera(ctx);
}

void OnMissionLifecycleChanged(void* /*previousMission*/, void* /*currentMission*/) {
    // Clear tracked camera pointer immediately when mission changes or tears down
    // so uninstall never writes to a freed CY2KCamera instance.
    g_modifiedCamera.store(nullptr, std::memory_order_release);
}

void __fastcall HookedCameraTick(void* cam, void* /*edx*/, uint32_t dt) {
    if (cam && g_expandLimits.load(std::memory_order_acquire)) {
        void* const mission = GetActiveMission();
        if (mission && ReadMissionCamera(mission) == cam && ReadCameraMode(cam) == 0) {
            const float minH = g_minHeight.load(std::memory_order_acquire);
            const float maxH = g_maxHeight.load(std::memory_order_acquire);
            WriteField<float>(cam, kCameraMinHeightOffset, minH);
            WriteField<float>(cam, kCameraMaxHeightOffset, maxH);
            g_modifiedCamera.store(cam, std::memory_order_release);

            if (!g_loggedBoundsApplied.exchange(true, std::memory_order_relaxed)) {
                BW_LOG_INFO(
                    "Camera: applied mission height limits [%.2f, %.2f] to cam=0x%08X.",
                    static_cast<double>(minH),
                    static_cast<double>(maxH),
                    static_cast<unsigned>(reinterpret_cast<uintptr_t>(cam))
                );
            }
        }
    }

    CameraTickFn orig = g_origCamTick.load(std::memory_order_acquire);
    if (orig) {
        // Never alter dt to 0: CY2KCamera::Tick divides 1.0f / dt internally.
        orig(cam, dt);
    }
}

void __fastcall HookedCameraWheelRay(void* cam, void* /*edx*/, float distance) {
    CameraWheelRayFn orig = g_origCamWheelRay.load(std::memory_order_acquire);
    if (!orig) {
        return;
    }

    float effectiveDistance = distance;
    if (CanBoostCamera(cam)) {
        effectiveDistance = ScaleCameraWheelDistance(
            distance,
            g_fastMultiplier.load(std::memory_order_acquire)
        );
    }

    const bool fixDrift = g_fixZoomDrift.load(std::memory_order_acquire) && ShouldApplyZoomDriftFix(cam);
    if (!fixDrift) {
        orig(cam, effectiveDistance);
        return;
    }

    const Vec3 before = ReadField<Vec3>(cam, kCameraPosOffset);
    const Vec3 dir = ReadField<Vec3>(cam, kCameraDirOffset);
    const float minZ = ReadField<float>(cam, kCameraMinHeightOffset);
    const float maxZ = ReadField<float>(cam, kCameraMaxHeightOffset);

    if (ShouldSkipZoomRayAtBoundary(before, dir, effectiveDistance, minZ, maxZ)) {
        return;
    }

    orig(cam, effectiveDistance);

    Vec3 after = ReadField<Vec3>(cam, kCameraPosOffset);
    if (CorrectZoomRayPosition(after, before, dir, minZ, maxZ)) {
        WriteField<Vec3>(cam, kCameraPosOffset, after);
    }
}

void __fastcall HookedCameraContinuousRay(
    void* cam,
    void* /*edx*/,
    Vec3* pos,
    Vec3* dir,
    float distance
) {
    CameraContinuousRayFn orig = g_origCamContinuousRay.load(std::memory_order_acquire);
    if (!orig) {
        return;
    }

    const bool fixDrift =
        pos != nullptr &&
        dir != nullptr &&
        g_fixZoomDrift.load(std::memory_order_acquire) &&
        ShouldApplyZoomDriftFix(cam);
    if (!fixDrift) {
        orig(cam, pos, dir, distance);
        return;
    }

    const float minZ = ReadField<float>(cam, kCameraMinHeightOffset);
    const float maxZ = ReadField<float>(cam, kCameraMaxHeightOffset);

    if (ShouldSkipZoomRayAtBoundary(*pos, *dir, distance, minZ, maxZ)) {
        return;
    }

    const Vec3 before = *pos;
    const Vec3 beforeDir = *dir;
    orig(cam, pos, dir, distance);
    CorrectZoomRayPosition(*pos, before, beforeDir, minZ, maxZ);
}

bool __fastcall HookedCameraMoveIntegrate(
    void* cam,
    void* /*edx*/,
    Vec3* pos,
    Vec3* dir,
    float* param30,
    uint32_t dt
) {
    CameraMoveIntegrateFn orig = g_origCamIntegrate.load(std::memory_order_acquire);
    if (!orig) {
        return false;
    }

    uint32_t effectiveDt = dt;
    if (CanBoostCamera(cam)) {
        effectiveDt = ScaleCameraDeltaMs(dt, g_fastMultiplier.load(std::memory_order_acquire));
    }

    return orig(cam, pos, dir, param30, effectiveDt);
}

} // namespace

bool ShouldSkipZoomRayAtBoundary(
    const Vec3& pos,
    const Vec3& dir,
    float distance,
    float minZ,
    float maxZ
) {
    if (!std::isfinite(pos.z) || !std::isfinite(dir.z) || !std::isfinite(distance) ||
        !std::isfinite(minZ) || !std::isfinite(maxZ) || minZ > maxZ) {
        return false;
    }

    const float deltaZSign = distance * dir.z;
    if (pos.z <= minZ && deltaZSign < 0.0f) {
        return true;
    }
    if (pos.z >= maxZ && deltaZSign > 0.0f) {
        return true;
    }
    return false;
}

bool CorrectZoomRayPosition(
    Vec3& pos,
    const Vec3& before,
    const Vec3& dir,
    float minZ,
    float maxZ
) {
    if (!std::isfinite(pos.z) || !std::isfinite(minZ) || !std::isfinite(maxZ) || minZ > maxZ) {
        return false;
    }

    if (pos.z >= minZ && pos.z <= maxZ) {
        return false;
    }

    const float clampedZ = std::clamp(pos.z, minZ, maxZ);
    if (std::isfinite(dir.x) && std::isfinite(dir.y) && std::isfinite(dir.z) &&
        std::fabs(dir.z) > kZoomDirZEpsilon) {
        const float dz = clampedZ - pos.z;
        pos.x += dz * (dir.x / dir.z);
        pos.y += dz * (dir.y / dir.z);
    } else {
        pos.x = before.x;
        pos.y = before.y;
    }
    pos.z = clampedZ;
    return true;
}

bool HasValidMissionInputObjects(const void* mission) {
    if (!mission) {
        return false;
    }
    return ReadField<void*>(mission, kMissionChatInputOffset) != nullptr &&
           ReadField<void*>(mission, kMissionBlockingInputOffset) != nullptr;
}

bool ShouldBoostCamera(const CameraBoostContext& ctx) {
    if (!std::isfinite(ctx.fastMultiplier) || ctx.fastMultiplier <= 1.0f) {
        return false;
    }
    if (!ctx.shiftHeld) {
        return false;
    }
    if (!ctx.isActiveMissionCamera) {
        return false;
    }
    if (ctx.cameraMode != 0 || ctx.cameraInputBlocked) {
        return false;
    }
    if (!ctx.missionInputAllowed || ctx.modalUiOpen || ctx.anyEditFocused) {
        return false;
    }
    return true;
}

uint32_t ScaleCameraDeltaMs(uint32_t dt, float multiplier) {
    if (dt == 0) {
        return 0;
    }
    if (!std::isfinite(multiplier) || multiplier <= 1.0f) {
        return dt;
    }

    const double scaled = std::round(static_cast<double>(dt) * static_cast<double>(multiplier));
    constexpr double kMaxU32 = static_cast<double>(std::numeric_limits<uint32_t>::max());
    if (!std::isfinite(scaled) || scaled >= kMaxU32) {
        return std::numeric_limits<uint32_t>::max();
    }
    if (scaled < 1.0) {
        return 1u;
    }
    return static_cast<uint32_t>(scaled);
}

float ScaleCameraWheelDistance(float distance, float multiplier) {
    if (!std::isfinite(distance) || !std::isfinite(multiplier) || multiplier <= 1.0f) {
        return distance;
    }

    const double scaled = static_cast<double>(distance) * static_cast<double>(multiplier);
    constexpr double kMaxFloat = static_cast<double>(std::numeric_limits<float>::max());
    if (!std::isfinite(scaled) || std::fabs(scaled) > kMaxFloat) {
        return (scaled < 0.0) ? -std::numeric_limits<float>::max() : std::numeric_limits<float>::max();
    }
    return static_cast<float>(scaled);
}

bool InstallCameraPatch(const Config& cfg) {
    const bool wantExpand = cfg.cameraExpandLimits;
    const bool wantFixDrift = cfg.cameraFixZoomDrift;
    const bool wantBoost = std::isfinite(cfg.cameraFastMultiplier) && cfg.cameraFastMultiplier > 1.0f;

    if (!wantExpand && !wantFixDrift && !wantBoost) {
        BW_LOG_INFO("Camera: all [Camera] QoL features disabled via soa_bw.ini; no hooks installed.");
        return false;
    }

    bool expected = false;
    if (!g_installed.compare_exchange_strong(expected, true)) {
        return true;
    }

    void* const exeBase = GetModuleHandleW(nullptr);
    const bool needTick = wantExpand;
    const bool needWheelRay = wantFixDrift || wantBoost;
    const bool needContinuousRay = wantFixDrift;
    const bool needIntegrate = wantBoost;

    std::optional<uintptr_t> camTickAddr;
    std::optional<uintptr_t> camWheelRayAddr;
    std::optional<uintptr_t> camContinuousRayAddr;
    std::optional<uintptr_t> camIntegrateAddr;
    std::optional<uintptr_t> missionInputAllowedAddr;
    std::optional<uintptr_t> uiModalQueryAddr;

    if (needTick) {
        camTickAddr = ScanModuleSectionUnique(exeBase, sig::kCamTick.section, sig::kCamTick.pattern);
    }
    if (needWheelRay) {
        camWheelRayAddr = ScanModuleSectionUnique(exeBase, sig::kCamWheelRay.section, sig::kCamWheelRay.pattern);
    }
    if (needContinuousRay) {
        camContinuousRayAddr = ScanModuleSectionUnique(
            exeBase, sig::kCamContinuousRay.section, sig::kCamContinuousRay.pattern);
    }
    if (needIntegrate) {
        camIntegrateAddr = ScanModuleSectionUnique(exeBase, sig::kCamIntegrate.section, sig::kCamIntegrate.pattern);
        missionInputAllowedAddr = ScanModuleSectionUnique(
            exeBase, sig::kMissionInputAllowed.section, sig::kMissionInputAllowed.pattern);
        uiModalQueryAddr = ScanModuleSectionUnique(
            exeBase, sig::kUiModalQuery.section, sig::kUiModalQuery.pattern);
    }

    if ((needTick && !camTickAddr) ||
        (needWheelRay && !camWheelRayAddr) ||
        (needContinuousRay && !camContinuousRayAddr) ||
        (needIntegrate && (!camIntegrateAddr || !missionInputAllowedAddr || !uiModalQueryAddr))) {
        BW_LOG_WARN(
            "Camera: failed to resolve required signatures (TICK=%d, WHEEL=%d, CONT=%d, INTEG=%d, INPUT=%d, MODAL=%d).",
            camTickAddr.has_value() ? 1 : 0,
            camWheelRayAddr.has_value() ? 1 : 0,
            camContinuousRayAddr.has_value() ? 1 : 0,
            camIntegrateAddr.has_value() ? 1 : 0,
            missionInputAllowedAddr.has_value() ? 1 : 0,
            uiModalQueryAddr.has_value() ? 1 : 0
        );
        g_installed.store(false, std::memory_order_release);
        return false;
    }

    float minH = cfg.cameraMinHeight;
    float maxH = cfg.cameraMaxHeight;
    if (!std::isfinite(minH) || !std::isfinite(maxH) || minH <= 0.0f || minH >= maxH) {
        minH = 1.5f;
        maxH = 150.0f;
    }

    g_expandLimits.store(wantExpand, std::memory_order_release);
    g_fixZoomDrift.store(wantFixDrift, std::memory_order_release);
    g_minHeight.store(minH, std::memory_order_release);
    g_maxHeight.store(maxH, std::memory_order_release);
    g_fastMultiplier.store(wantBoost ? cfg.cameraFastMultiplier : 1.0f, std::memory_order_release);
    g_loggedBoundsApplied.store(false, std::memory_order_release);
    g_modifiedCamera.store(nullptr, std::memory_order_release);

    if (missionInputAllowedAddr) {
        g_missionInputAllowed.store(
            reinterpret_cast<MissionInputAllowedFn>(*missionInputAllowedAddr),
            std::memory_order_release
        );
    }
    if (uiModalQueryAddr) {
        g_uiModalQuery.store(
            reinterpret_cast<UiModalQueryFn>(*uiModalQueryAddr),
            std::memory_order_release
        );
    }

    RegisterMissionLifecycleCallback(&OnMissionLifecycleChanged);

    auto installOne = [](uintptr_t addr, void* detour, void*& targetSlot, auto& origAtomic, const char* label) -> bool {
        void* const target = reinterpret_cast<void*>(addr);
        void* orig = nullptr;
        const MH_STATUS createSt = MH_CreateHook(target, detour, &orig);
        if (createSt != MH_OK) {
            BW_LOG_ERROR("Camera: MH_CreateHook(%s) failed: %d", label, static_cast<int>(createSt));
            return false;
        }
        targetSlot = target;
        using FnType = decltype(origAtomic.load());
        origAtomic.store(reinterpret_cast<FnType>(orig), std::memory_order_release);

        const MH_STATUS enableSt = MH_EnableHook(target);
        if (enableSt != MH_OK) {
            BW_LOG_ERROR("Camera: MH_EnableHook(%s) failed: %d", label, static_cast<int>(enableSt));
            return false;
        }
        return true;
    };

    if ((needTick && !installOne(*camTickAddr, reinterpret_cast<void*>(&HookedCameraTick), g_camTickTarget, g_origCamTick, "CY2KCamera::Tick")) ||
        (needWheelRay && !installOne(*camWheelRayAddr, reinterpret_cast<void*>(&HookedCameraWheelRay), g_camWheelRayTarget, g_origCamWheelRay, "CameraWheelRay")) ||
        (needContinuousRay && !installOne(*camContinuousRayAddr, reinterpret_cast<void*>(&HookedCameraContinuousRay), g_camContinuousRayTarget, g_origCamContinuousRay, "CameraContinuousRay")) ||
        (needIntegrate && !installOne(*camIntegrateAddr, reinterpret_cast<void*>(&HookedCameraMoveIntegrate), g_camIntegrateTarget, g_origCamIntegrate, "CameraMoveIntegrate"))) {
        UninstallCameraPatch();
        return false;
    }

    BW_LOG_INFO(
        "Camera: hooks installed (ExpandLimits=%d [%.2f, %.2f], FixZoomDrift=%d, FastMult=%.2f).",
        wantExpand ? 1 : 0,
        static_cast<double>(minH),
        static_cast<double>(maxH),
        wantFixDrift ? 1 : 0,
        static_cast<double>(wantBoost ? cfg.cameraFastMultiplier : 1.0f)
    );
    return true;
}

void UninstallCameraPatch() {
    if (!g_installed.exchange(false)) {
        return;
    }

    g_expandLimits.store(false, std::memory_order_release);
    g_fixZoomDrift.store(false, std::memory_order_release);
    g_fastMultiplier.store(1.0f, std::memory_order_release);

    auto removeOne = [](void*& targetSlot, auto& origAtomic) {
        if (targetSlot) {
            MH_DisableHook(targetSlot);
            MH_RemoveHook(targetSlot);
            targetSlot = nullptr;
        }
        origAtomic.store(nullptr, std::memory_order_release);
    };

    removeOne(g_camIntegrateTarget, g_origCamIntegrate);
    removeOne(g_camContinuousRayTarget, g_origCamContinuousRay);
    removeOne(g_camWheelRayTarget, g_origCamWheelRay);
    removeOne(g_camTickTarget, g_origCamTick);

    UnregisterMissionLifecycleCallback(&OnMissionLifecycleChanged);

    // Restore stock camera height bounds only if the modified camera still belongs to a live mission.
    void* const modifiedCam = g_modifiedCamera.exchange(nullptr, std::memory_order_acq_rel);
    void* const activeMission = GetActiveMission();
    if (modifiedCam && activeMission && ReadMissionCamera(activeMission) == modifiedCam) {
        WriteField<float>(modifiedCam, kCameraMinHeightOffset, kStockCameraMinHeight);
        WriteField<float>(modifiedCam, kCameraMaxHeightOffset, kStockCameraMaxHeight);
    }

    g_missionInputAllowed.store(nullptr, std::memory_order_release);
    g_uiModalQuery.store(nullptr, std::memory_order_release);
    g_loggedBoundsApplied.store(false, std::memory_order_release);
}

} // namespace bw
