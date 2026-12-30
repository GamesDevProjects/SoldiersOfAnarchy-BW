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

struct BwDx7PauseBannerState {
    uint32_t active;     // 0 = hidden, 1 = visible pulsing PAUSE / ПАУЗА banner at TopCenter
    uint32_t language;   // 0 = EN ("PAUSE"), 1 = RU ("ПАУЗА")
    uint32_t reserved0;
    uint32_t reserved1;
};
static_assert(sizeof(BwDx7PauseBannerState) == 16, "BwDx7PauseBannerState must be 16 bytes");
static_assert(std::is_trivially_copyable_v<BwDx7PauseBannerState>, "BwDx7PauseBannerState must be POD");
static_assert(std::is_standard_layout_v<BwDx7PauseBannerState>, "BwDx7PauseBannerState must have standard layout");

struct BwDx7PauseSegment {
    float p0[3];         // world-space start (x, y, z)
    float p1[3];         // world-space end (x, y, z)
    uint32_t flags;      // bit 0: 1 = selected unit, 0 = unselected ally unit
};
static_assert(sizeof(BwDx7PauseSegment) == 28, "BwDx7PauseSegment must be 28 bytes");
static_assert(std::is_trivially_copyable_v<BwDx7PauseSegment>, "BwDx7PauseSegment must be POD");
static_assert(std::is_standard_layout_v<BwDx7PauseSegment>, "BwDx7PauseSegment must have standard layout");

struct BwDx7PauseMarker {
    float pos[3];        // world-space position (x, y, z)
    uint32_t kind;       // 0 = unselected ally destination, 1 = selected unit destination, 2 = unreachable/failed click
    float alpha;         // [0..1] opacity multiplier (1.0 for active destinations, fading for failed clicks)
};
static_assert(sizeof(BwDx7PauseMarker) == 20, "BwDx7PauseMarker must be 20 bytes");
static_assert(std::is_trivially_copyable_v<BwDx7PauseMarker>, "BwDx7PauseMarker must be POD");
static_assert(std::is_standard_layout_v<BwDx7PauseMarker>, "BwDx7PauseMarker must have standard layout");

// Stage 5 C ABI POD struct for interactive grass bending (active ground units & vehicles).
struct BwDx7GrassBender {
    float pos[3];        // world-space position (x, y, z)
    float radius;        // bending influence radius (> 0)
    float strength;      // bending strength (> 0)
    uint32_t flags;      // bit 0: 1 = vehicle/heavy, 0 = infantry
};
static_assert(sizeof(BwDx7GrassBender) == 24, "BwDx7GrassBender must be 24 bytes");
static_assert(std::is_trivially_copyable_v<BwDx7GrassBender>, "BwDx7GrassBender must be POD");
static_assert(std::is_standard_layout_v<BwDx7GrassBender>, "BwDx7GrassBender must have standard layout");

// Stage 5.6 C ABI POD struct for world-space explosion & fire burn mask stamps.
struct BwDx7BlastStamp {
    float pos[2];        // world-space center (x, y)
    float radius;        // outer influence radius in world units (> 0)
    float strength;      // peak burn intensity [0..1]
    uint32_t seed;       // deterministic hash for organic ragged perimeter noise
    uint32_t flags;      // bit 0: 1 = fire/char, 0 = explosive blast
};
static_assert(sizeof(BwDx7BlastStamp) == 24, "BwDx7BlastStamp must be 24 bytes");
static_assert(std::is_trivially_copyable_v<BwDx7BlastStamp>, "BwDx7BlastStamp must be POD");
static_assert(std::is_standard_layout_v<BwDx7BlastStamp>, "BwDx7BlastStamp must have standard layout");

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

inline constexpr uint32_t kBwDx7BridgeAbiVersionStage4 = 2u;
inline constexpr uint32_t kBwDx7BridgeAbiVersionStage5 = 3u;
inline constexpr uint32_t kBwDx7BridgeAbiVersionStage6 = 4u;
inline constexpr uint32_t kBwDx7BridgeAbiVersionStage56 = 5u;
inline constexpr uint32_t kBwDx7BridgeAbiVersionCacheClear = 6u;
inline constexpr uint32_t kBwDx7BridgeAbiVersion = kBwDx7BridgeAbiVersionCacheClear;

inline constexpr uint32_t kDynamicLightTypePoint = 0u;
inline constexpr uint32_t kDynamicLightTypeSpot = 1u;

inline constexpr uint32_t kLootMarkerKindItem = 0u;
inline constexpr uint32_t kLootMarkerKindCrate = 1u;

inline constexpr uint32_t kPauseBannerLangEn = 0u;
inline constexpr uint32_t kPauseBannerLangRu = 1u;

inline constexpr uint32_t kPauseSegmentFlagSelected = 1u << 0;

inline constexpr uint32_t kPauseMarkerKindAllyDest = 0u;
inline constexpr uint32_t kPauseMarkerKindSelectedDest = 1u;
inline constexpr uint32_t kPauseMarkerKindFailed = 2u;

inline constexpr uint32_t kGrassBenderFlagVehicle = 1u << 0;
inline constexpr uint32_t kBlastStampFlagFire = 1u;

inline constexpr uint32_t kMaxSubmittedDynamicLights = 128u;
inline constexpr uint32_t kMaxSubmittedLootMarkers = 256u;
inline constexpr uint32_t kMaxSubmittedPauseSegments = 2048u;
inline constexpr uint32_t kMaxSubmittedPauseMarkers = 256u;
inline constexpr uint32_t kMaxSubmittedGrassBenders = 256u;
inline constexpr uint32_t kMaxSubmittedBlastStampsPerCall = 128u;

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
inline constexpr const char* kExportSetPauseBanner = "bw_dx7_set_pause_banner";
inline constexpr const char* kExportSubmitPauseOverlay = "bw_dx7_submit_pause_overlay";
inline constexpr const char* kExportSetSimTime = "bw_dx7_set_sim_time";
inline constexpr const char* kExportSubmitGrassBenders = "bw_dx7_submit_grass_benders";
inline constexpr const char* kExportSetModelTag = "bw_dx7_set_model_tag";
inline constexpr const char* kExportTagTextureSurface = "bw_dx7_tag_texture_surface";
inline constexpr const char* kExportSetMapBounds = "bw_dx7_set_map_bounds";
inline constexpr const char* kExportSubmitBlastStamps = "bw_dx7_submit_blast_stamps";
inline constexpr const char* kExportClearBlastMask = "bw_dx7_clear_blast_mask";
inline constexpr const char* kExportSaveBlastMask = "bw_dx7_save_blast_mask";
inline constexpr const char* kExportLoadBlastMask = "bw_dx7_load_blast_mask";
inline constexpr const char* kExportClearAssetCaches = "bw_dx7_clear_asset_caches";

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
using SetPauseBannerFn = void(WINAPI*)(const BwDx7PauseBannerState* state);
using SubmitPauseOverlayFn = void(WINAPI*)(
    const BwDx7PauseSegment* segments,
    uint32_t segmentCount,
    const BwDx7PauseMarker* markers,
    uint32_t markerCount
);
using SetSimTimeFn = void(WINAPI*)(float simTimeSec);
using SubmitGrassBendersFn = void(WINAPI*)(const BwDx7GrassBender* benders, uint32_t count);
using SetModelTagFn = void(WINAPI*)(uint32_t modelTagHash);
using TagTextureSurfaceFn = void(WINAPI*)(void* ddsSurface7, const char* vfsPath);
using SetMapBoundsFn = void(WINAPI*)(float worldWidth, float worldHeight);
using SubmitBlastStampsFn = void(WINAPI*)(const BwDx7BlastStamp* stamps, uint32_t count);
using ClearBlastMaskFn = void(WINAPI*)(void);
using SaveBlastMaskFn = uint32_t(WINAPI*)(const wchar_t* sidecarPath);
using LoadBlastMaskFn = uint32_t(WINAPI*)(const wchar_t* sidecarPath);
using ClearAssetCachesFn = void(WINAPI*)(void);

constexpr bool IsStage4BridgeAbiCompatible(uint32_t abiVersion) noexcept {
    return abiVersion >= kBwDx7BridgeAbiVersionStage4;
}

constexpr bool IsStage5BridgeAbiCompatible(uint32_t abiVersion) noexcept {
    return abiVersion >= kBwDx7BridgeAbiVersionStage5;
}

constexpr bool IsStage6BridgeAbiCompatible(uint32_t abiVersion) noexcept {
    return abiVersion >= kBwDx7BridgeAbiVersionStage6;
}

constexpr bool IsStage56BridgeAbiCompatible(uint32_t abiVersion) noexcept {
    return abiVersion >= kBwDx7BridgeAbiVersionStage56;
}

constexpr bool IsCacheClearBridgeAbiCompatible(uint32_t abiVersion) noexcept {
    return abiVersion >= kBwDx7BridgeAbiVersionCacheClear;
}

// Deterministic 32-bit FNV-1a lowercase ASCII hash for model tags (0 = untagged / wildcard).
constexpr uint32_t HashModelTagAscii(const char* str, size_t len) noexcept {
    if (!str || len == 0u) {
        return 0u;
    }
    uint32_t h = 2166136261u;
    for (size_t i = 0u; i < len; ++i) {
        unsigned char c = static_cast<unsigned char>(str[i]);
        if (c >= 'A' && c <= 'Z') {
            c = static_cast<unsigned char>(c - 'A' + 'a');
        }
        h ^= static_cast<uint32_t>(c);
        h *= 16777619u;
    }
    return (h == 0u) ? 1u : h;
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
