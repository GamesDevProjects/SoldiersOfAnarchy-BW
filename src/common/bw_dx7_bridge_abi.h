#pragma once

#include <windows.h>

#include <cstdint>
#include <type_traits>

// Stage 4 C ABI POD structs shared across version.dll and ddraw.dll (Win32 x86).
struct BwDx7DynamicLight {
    uint32_t type;       // 0 = point, 1 = spot
    uint32_t sourceId;   // deterministic emitter category / source identifier
    float pos[3];        // world-space position (x, y, z)
    float radius;        // effective attenuation radius (> 0)
    float dir[3];        // world-space normalized spot direction (ignored for point)
    float coneCos;       // outer spot cone cosine (ignored for point)
    float color[3];      // RGB tint
    float intensity;     // brightness multiplier (>= 0)
    uint32_t flags;      // reserved / emitter flags
};
static_assert(sizeof(BwDx7DynamicLight) == 60, "BwDx7DynamicLight must be 60 bytes");
static_assert(std::is_trivially_copyable_v<BwDx7DynamicLight>, "BwDx7DynamicLight must be POD");
static_assert(std::is_standard_layout_v<BwDx7DynamicLight>, "BwDx7DynamicLight must have standard layout");

struct BwDx7LootMarker {
    float pos[3];        // world-space position (x, y, z)
    uint32_t kind;       // 0 = ground item, 1 = supply crate
};
static_assert(sizeof(BwDx7LootMarker) == 16, "BwDx7LootMarker must be 16 bytes");
static_assert(std::is_trivially_copyable_v<BwDx7LootMarker>, "BwDx7LootMarker must be POD");
static_assert(std::is_standard_layout_v<BwDx7LootMarker>, "BwDx7LootMarker must have standard layout");

namespace bw::dx7_bridge {

// Semantic scene modes pushed from version.dll (patch_render_pass) to ddraw.dll.
enum class SceneMode : uint32_t {
    Unknown = 0u,
    Start   = 1u,
    Bunker  = 2u,
    Mission = 3u,
};

// Semantic render pass tags pushed from version.dll to ddraw.dll.
enum class PassTag : uint32_t {
    Default          = 0u,
    LandscapeTerrain = 1u,
};

inline constexpr uint32_t kBwDx7BridgeAbiVersion = 2u;

inline constexpr uint32_t kDynamicLightTypePoint = 0u;
inline constexpr uint32_t kDynamicLightTypeSpot = 1u;

inline constexpr uint32_t kLootMarkerKindItem = 0u;
inline constexpr uint32_t kLootMarkerKindCrate = 1u;

inline constexpr uint32_t kMaxSubmittedDynamicLights = 128u;
inline constexpr uint32_t kMaxSubmittedLootMarkers = 256u;

// Undecorated WINAPI export names exposed by ddraw.dll.
inline constexpr const char* kExportGetAbiVersion = "bw_dx7_get_abi_version";
inline constexpr const char* kExportSetSceneMode = "bw_dx7_set_scene_mode";
inline constexpr const char* kExportSetPassTag = "bw_dx7_set_pass_tag";
inline constexpr const char* kExportIsCsmActive = "bw_dx7_is_csm_active";
inline constexpr const char* kExportShouldSkipStockShadowRtt = "bw_dx7_should_skip_stock_shadow_rtt";
inline constexpr const char* kExportMarkWorldGeometryEnd = "bw_dx7_mark_world_geometry_end";
inline constexpr const char* kExportMarkWorldEnd = "bw_dx7_mark_world_end";
inline constexpr const char* kExportSubmitLight = "bw_dx7_submit_light";
inline constexpr const char* kExportSubmitLootMarkers = "bw_dx7_submit_loot_markers";

// Win32 x86 __stdcall (WINAPI) function pointer typedefs for dynamic GetProcAddress resolution.
using GetAbiVersionFn = uint32_t(WINAPI*)(void);
using SetSceneModeFn = void(WINAPI*)(uint32_t mode);
using SetPassTagFn = void(WINAPI*)(uint32_t tag);
using IsCsmActiveFn = uint32_t(WINAPI*)(void);
using ShouldSkipStockShadowRttFn = uint32_t(WINAPI*)(void);
using MarkWorldGeometryEndFn = void(WINAPI*)(void);
using MarkWorldEndFn = void(WINAPI*)(void);
using SubmitLightFn = void(WINAPI*)(const BwDx7DynamicLight* light);
using SubmitLootMarkersFn = void(WINAPI*)(const BwDx7LootMarker* markers, uint32_t count);

constexpr bool IsStage4BridgeAbiCompatible(uint32_t abiVersion) noexcept {
    return abiVersion >= kBwDx7BridgeAbiVersion;
}

// Sanitizes raw uint32_t ABI values against valid enum ranges (unknown values map to default).
constexpr SceneMode SanitizeSceneMode(uint32_t raw) noexcept {
    switch (raw) {
        case static_cast<uint32_t>(SceneMode::Start):   return SceneMode::Start;
        case static_cast<uint32_t>(SceneMode::Bunker):  return SceneMode::Bunker;
        case static_cast<uint32_t>(SceneMode::Mission): return SceneMode::Mission;
        default:                                        return SceneMode::Unknown;
    }
}

constexpr PassTag SanitizePassTag(uint32_t raw) noexcept {
    switch (raw) {
        case static_cast<uint32_t>(PassTag::LandscapeTerrain): return PassTag::LandscapeTerrain;
        default:                                               return PassTag::Default;
    }
}

} // namespace bw::dx7_bridge
