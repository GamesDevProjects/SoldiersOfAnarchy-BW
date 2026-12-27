#pragma once

#include "common/bw_config.h"

#include <cstddef>
#include <cstdint>

namespace bw {

struct Vec3 {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
};

// Verified CY2KCamera and CY2KMission struct offsets (identical in RU & EN v1.1.2.178).
inline constexpr size_t kCameraPosOffset = 0x18;
inline constexpr size_t kCameraDirOffset = 0x24;
inline constexpr size_t kCameraMinHeightOffset = 0x5C;
inline constexpr size_t kCameraMaxHeightOffset = 0x60;
inline constexpr size_t kCameraHeightClampEnabledOffset = 0x70;
inline constexpr size_t kCameraModeOffset = 0xAC;
inline constexpr size_t kCameraInputBlockedOffset = 0xD4;

inline constexpr size_t kMissionCameraOffset = 0x238;
inline constexpr size_t kMissionChatInputOffset = 0x260;
inline constexpr size_t kMissionBlockingInputOffset = 0x268;
inline constexpr size_t kMissionUiContainerOffset = 0x270;

// Stock mission camera height limits (restored on uninstall).
inline constexpr float kStockCameraMinHeight = 2.0f;
inline constexpr float kStockCameraMaxHeight = 30.0f;

// Guard threshold for |dir.z| when pulling (x, y) back along the view ray.
inline constexpr float kZoomDirZEpsilon = 1e-5f;

struct CameraBoostContext {
    float fastMultiplier = 1.0f;
    bool shiftHeld = false;
    bool isActiveMissionCamera = false;
    uint32_t cameraMode = 0;
    bool cameraInputBlocked = false;
    bool missionInputAllowed = false;
    bool modalUiOpen = false;
    bool anyEditFocused = false;
};

// Returns true when a ray move of `distance` along `dir` from `pos` is already at or beyond
// [minZ, maxZ] and pushes further past that boundary (prevents floating-point creep).
bool ShouldSkipZoomRayAtBoundary(
    const Vec3& pos,
    const Vec3& dir,
    float distance,
    float minZ,
    float maxZ
);

// After a ray move from `before` to `pos` along `dir`, clamps `pos.z` to [minZ, maxZ] and
// pulls (pos.x, pos.y) back along `dir` proportionally so the camera stops cleanly on the
// view ray without horizontal drift. When |dir.z| <= kZoomDirZEpsilon, restores (before.x, before.y).
// Returns true if `pos` was adjusted.
bool CorrectZoomRayPosition(
    Vec3& pos,
    const Vec3& before,
    const Vec3& dir,
    float minZ,
    float maxZ
);

// Returns true only when `mission` and both internal input pointers (+0x260 and +0x268)
// dereferenced unconditionally by stock MissionInputAllowed(mission) are non-null.
bool HasValidMissionInputObjects(const void* mission);

// Pure predicate determining whether Shift fast-pan / fast-zoom boost is allowed.
bool ShouldBoostCamera(const CameraBoostContext& ctx);

// Scales an integer millisecond frame dt by multiplier with rounding and uint32_t overflow clamping.
// Preserves dt == 0 as 0 and ensures dt > 0 never rounds down to 0.
uint32_t ScaleCameraDeltaMs(uint32_t dt, float multiplier);

// Scales a mouse-wheel zoom distance by multiplier with finite overflow clamping.
float ScaleCameraWheelDistance(float distance, float multiplier);

// Installs REQ-8 camera hooks (CY2KCamera::Tick, CameraWheelRay, CameraContinuousRay,
// CameraMoveIntegrate) according to [Camera] settings in cfg.
// Returns true if at least one camera hook was installed, false if all camera features are
// disabled or if resolution/hooking fails.
bool InstallCameraPatch(const Config& cfg);

// Restores stock camera height limits (if a mission camera is currently active) and removes hooks.
void UninstallCameraPatch();

} // namespace bw
