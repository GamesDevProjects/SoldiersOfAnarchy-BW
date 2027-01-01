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

// Stage 5 / 5.7 C ABI POD struct for interactive grass & bush bending (active ground units, vehicles & helicopters).
struct BwDx7GrassBender {
    float pos[3];        // world-space position (x, y, z)
    float radius;        // bending influence radius (> 0)
    float strength;      // bending strength (> 0)
    uint32_t flags;      // bitmask: bit 0 = Push (radial tilt), bit 1 = Rustle (multi-phase sway, bendZ = 0)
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

// Stage 8 character modular attachment bitmask flags.
inline constexpr uint32_t BW_CHAR_ATTACH_BERET    = 1u << 0;
inline constexpr uint32_t BW_CHAR_ATTACH_NVG      = 1u << 1;
inline constexpr uint32_t BW_CHAR_ATTACH_LONGHAIR = 1u << 2;
inline constexpr uint32_t BW_CHAR_ATTACH_BEARD    = 1u << 3;
inline constexpr uint32_t BW_CHAR_ATTACH_COWL     = 1u << 4;
inline constexpr uint32_t BW_CHAR_ATTACH_COAT     = 1u << 5;
inline constexpr uint32_t BW_CHAR_ATTACH_GLASSES  = 1u << 6;
inline constexpr uint32_t BW_CHAR_ATTACH_DEAD     = 1u << 7;

// Stage 8 C ABI POD struct for GPU-skinned PBR character draw submission.
struct BwSkinnedCharDrawDesc {
    uint32_t structSize;     // must equal sizeof(BwSkinnedCharDrawDesc) (128)
    uint32_t reserved0;      // explicit padding for 8-byte alignment of entityKey
    uint64_t entityKey;      // stable per-character instance key (e.g. CY2KKIChar* address)
    uint32_t rigId;          // 0=con_mann, 1=con_frau, 2=nitro_man, 3=monk, 4=unbornknight
    uint32_t animStemHash;   // bw::CharKeyHash of active .diff3D animation stem
    float floatFrame;        // continuous animation frame index (animTimeMs * fps / 1000)
    float deltaSec;          // frame delta time in seconds for smooth pose crossfade
    float worldMatrix[16];   // row-major 4x4 DirectX row-vector character world matrix
    uint32_t bodyTexHash;    // bw::CharKeyHash of body/uniform/armor/coat/cowl texture
    uint32_t headTexHash;    // bw::CharKeyHash of head/face texture
    uint32_t beretTexHash;   // bw::CharKeyHash of beret texture
    uint32_t hairTexHash;    // bw::CharKeyHash of longhair texture
    uint32_t beardTexHash;   // bw::CharKeyHash of beard texture
    uint32_t attachFlags;    // bitmask of BW_CHAR_ATTACH_* flags
    float fadeAlpha;         // [0..1] opacity multiplier (e.g. FoW / UnbornKnight cloak)
    uint32_t tintRgb;        // 0x00RRGGBB tint (0 or 0xFFFFFFFF = neutral white)
};
static_assert(sizeof(BwSkinnedCharDrawDesc) == 128, "BwSkinnedCharDrawDesc must be 128 bytes");
static_assert(std::is_trivially_copyable_v<BwSkinnedCharDrawDesc>, "BwSkinnedCharDrawDesc must be POD");
static_assert(std::is_standard_layout_v<BwSkinnedCharDrawDesc>, "BwSkinnedCharDrawDesc must have standard layout");

// Stage 9 C ABI POD structs for Tier-3 VFX one-shot events and sustained emitters (ABI v9).
struct BwDx7VfxEvent {
    uint32_t structSize;     // must equal sizeof(BwDx7VfxEvent) (64)
    uint32_t reserved0;      // explicit padding for 8-byte alignment of eventKey
    uint64_t eventKey;       // deterministic one-shot key (fxPtr ^ startTime)
    uint32_t classIdHash;    // FNV-1a lowercase hash of retail FX class name (e.g. "ex01", "shellhit")
    uint32_t flags;          // bitmask of kVfxFlag* flags
    float origin[3];         // world-space position (x, y, z)
    float forward[3];        // world-space unit direction (optional; default 0, 0, 1)
    float scale;             // scale multiplier (> 0)
    float startTimeSec;      // retail FX start timestamp in seconds
    uint32_t colorRgb;       // 0x00RRGGBB tint (0 = untinted)
    uint32_t reserved1;      // explicit tail padding to 8-byte multiple
};
static_assert(sizeof(BwDx7VfxEvent) == 64, "BwDx7VfxEvent must be 64 bytes");
static_assert(std::is_trivially_copyable_v<BwDx7VfxEvent>, "BwDx7VfxEvent must be POD");
static_assert(std::is_standard_layout_v<BwDx7VfxEvent>, "BwDx7VfxEvent must have standard layout");

struct BwDx7VfxEmitter {
    uint32_t structSize;     // must equal sizeof(BwDx7VfxEmitter) (72)
    uint32_t reserved0;      // explicit padding for 8-byte alignment of emitterKey
    uint64_t emitterKey;     // stable sustained emitter identity (fxPtr)
    uint32_t classIdHash;    // FNV-1a lowercase hash of retail FX class name
    uint32_t flags;          // bitmask of kVfxFlag* flags
    float origin[3];         // world-space origin / start position (x, y, z)
    float endPos[3];         // world-space segment end position (used for TracerAmmo segments)
    float forward[3];        // world-space unit direction (optional)
    float scale;             // scale multiplier (> 0)
    uint32_t colorRgb;       // 0x00RRGGBB tint (0 = untinted)
    uint32_t reserved1;      // explicit tail padding to 8-byte multiple
};
static_assert(sizeof(BwDx7VfxEmitter) == 72, "BwDx7VfxEmitter must be 72 bytes");
static_assert(std::is_trivially_copyable_v<BwDx7VfxEmitter>, "BwDx7VfxEmitter must be POD");
static_assert(std::is_standard_layout_v<BwDx7VfxEmitter>, "BwDx7VfxEmitter must have standard layout");

// Stage 9 Wave 2 C ABI POD struct for 3D toroidal weather volume & local 17x17 terrain height patch (ABI v10).
inline constexpr uint32_t kBwDx7WeatherTerrainGridDim = 17u;
inline constexpr uint32_t kBwDx7WeatherTerrainGridCount =
    kBwDx7WeatherTerrainGridDim * kBwDx7WeatherTerrainGridDim;

struct BwDx7WeatherState {
    uint32_t structSize;        // must equal sizeof(BwDx7WeatherState) (1200)
    uint32_t weatherType;       // 0 = None, 1 = Rain, 2 = Snow
    uint32_t flags;             // bit 0 = hasTerrainGrid, bit 1 = hasWindVel
    float intensity;            // clamped [0..1.5], default 1.0
    float windVel[3];           // world units/s
    float terrainCenterX;       // center X of local terrain height grid
    float terrainCenterY;       // center Y of local terrain height grid
    float terrainHalfExtent;    // half-width of local terrain height grid (e.g. 48.0f)
    float terrainFallbackZ;     // fallback terrain height when outside grid or grid absent
    float terrainZ[kBwDx7WeatherTerrainGridCount]; // 17x17 row-major [iy * 17 + ix]
};
static_assert(sizeof(BwDx7WeatherState) == 1200, "BwDx7WeatherState must be 1200 bytes");
static_assert(std::is_trivially_copyable_v<BwDx7WeatherState>, "BwDx7WeatherState must be POD");
static_assert(std::is_standard_layout_v<BwDx7WeatherState>, "BwDx7WeatherState must have standard layout");

// Achievements System C ABI POD struct for bottom-right unlock toast notification (ABI v11).
struct BwDx7AchievementToast {
    uint32_t structSize;     // must equal sizeof(BwDx7AchievementToast) (144)
    uint32_t iconIndex;      // 0-based tile index in achievements_atlas.png (16x16 grid of 64x64)
    uint32_t language;       // 0 = EN ("ACHIEVEMENT UNLOCKED"), 1 = RU ("ДОСТИЖЕНИЕ ПОЛУЧЕНО")
    uint32_t flags;          // reserved (0)
    char titleUtf8[128];     // null-terminated UTF-8 achievement title
};
static_assert(sizeof(BwDx7AchievementToast) == 144, "BwDx7AchievementToast must be 144 bytes");
static_assert(std::is_trivially_copyable_v<BwDx7AchievementToast>, "BwDx7AchievementToast must be POD");
static_assert(std::is_standard_layout_v<BwDx7AchievementToast>, "BwDx7AchievementToast must have standard layout");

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
inline constexpr uint32_t kBwDx7BridgeAbiVersionStage8 = 7u;
inline constexpr uint32_t kBwDx7BridgeAbiVersionStage8CharTag = 8u;
inline constexpr uint32_t kBwDx7BridgeAbiVersionStage9Vfx = 9u;
inline constexpr uint32_t kBwDx7BridgeAbiVersionStage9Weather = 10u;
inline constexpr uint32_t kBwDx7BridgeAbiVersionAchievements = 11u;
inline constexpr uint32_t kBwDx7BridgeAbiVersion = kBwDx7BridgeAbiVersionAchievements;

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

inline constexpr uint32_t kGrassBenderFlagPush    = 1u << 0;
inline constexpr uint32_t kGrassBenderFlagVehicle = kGrassBenderFlagPush;
inline constexpr uint32_t kGrassBenderFlagRustle  = 1u << 1;
inline constexpr uint32_t kGrassBenderFlagAllMask = kGrassBenderFlagPush | kGrassBenderFlagRustle;
inline constexpr uint32_t kBlastStampFlagFire = 1u;

inline constexpr uint32_t kCharAttachBeret    = BW_CHAR_ATTACH_BERET;
inline constexpr uint32_t kCharAttachNvg      = BW_CHAR_ATTACH_NVG;
inline constexpr uint32_t kCharAttachLonghair = BW_CHAR_ATTACH_LONGHAIR;
inline constexpr uint32_t kCharAttachBeard    = BW_CHAR_ATTACH_BEARD;
inline constexpr uint32_t kCharAttachCowl     = BW_CHAR_ATTACH_COWL;
inline constexpr uint32_t kCharAttachCoat     = BW_CHAR_ATTACH_COAT;
inline constexpr uint32_t kCharAttachGlasses  = BW_CHAR_ATTACH_GLASSES;
inline constexpr uint32_t kCharAttachDead     = BW_CHAR_ATTACH_DEAD;
inline constexpr uint32_t kCharAttachAllMask  = 0xFFu;

inline constexpr uint32_t kMaxSubmittedDynamicLights = 128u;
inline constexpr uint32_t kMaxSubmittedLootMarkers = 256u;
inline constexpr uint32_t kMaxSubmittedPauseSegments = 2048u;
inline constexpr uint32_t kMaxSubmittedPauseMarkers = 256u;
inline constexpr uint32_t kMaxSubmittedGrassBenders = 256u;
inline constexpr uint32_t kMaxSubmittedBlastStampsPerCall = 128u;
inline constexpr uint32_t kMaxSubmittedVfxEvents = 256u;
inline constexpr uint32_t kMaxSubmittedVfxEmitters = 256u;

inline constexpr uint32_t kVfxFlagHasForward  = 1u << 0;
inline constexpr uint32_t kVfxFlagHasEndPos   = 1u << 1;
inline constexpr uint32_t kVfxFlagHasColorRgb = 1u << 2;
inline constexpr uint32_t kVfxFlagAllMask     = kVfxFlagHasForward | kVfxFlagHasEndPos | kVfxFlagHasColorRgb;

inline constexpr uint32_t kWeatherTypeNone = 0u;
inline constexpr uint32_t kWeatherTypeRain = 1u;
inline constexpr uint32_t kWeatherTypeSnow = 2u;
inline constexpr uint32_t kWeatherFlagHasTerrainGrid = 1u << 0;
inline constexpr uint32_t kWeatherFlagHasWindVel     = 1u << 1;
inline constexpr uint32_t kWeatherFlagAllMask        = kWeatherFlagHasTerrainGrid | kWeatherFlagHasWindVel;
inline constexpr uint32_t kWeatherTerrainGridDim     = kBwDx7WeatherTerrainGridDim;
inline constexpr uint32_t kWeatherTerrainGridCount   = kBwDx7WeatherTerrainGridCount;
inline constexpr float kWeatherDefaultTerrainHalfExtent = 48.0f;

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
inline constexpr const char* kExportSubmitSkinnedChar = "bw_dx7_submit_skinned_char";
inline constexpr const char* kExportEvalCharSocket = "bw_dx7_eval_char_socket";
inline constexpr const char* kExportSetCharVanillaTag = "bw_dx7_set_char_vanilla_tag";
inline constexpr const char* kExportIsDualPassRecording = "bw_dx7_is_dual_pass_recording";
inline constexpr const char* kExportSubmitVfxEvent = "bw_dx7_submit_vfx_event";
inline constexpr const char* kExportSubmitVfxEmitter = "bw_dx7_submit_vfx_emitter";
inline constexpr const char* kExportSetVfxVanillaTag = "bw_dx7_set_vfx_vanilla_tag";
inline constexpr const char* kExportIsVfxActive = "bw_dx7_is_vfx_active";
inline constexpr const char* kExportSubmitWeather = "bw_dx7_submit_weather";
inline constexpr const char* kExportPushAchievementToast = "bw_dx7_push_achievement_toast";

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
using SubmitSkinnedCharFn = int(WINAPI*)(const BwSkinnedCharDrawDesc* desc);
using EvalCharSocketFn = int(WINAPI*)(
    uint64_t entityKey,
    uint32_t rigId,
    uint32_t animStemHash,
    float floatFrame,
    uint32_t socketId,
    float outMatrix16[16]
);
using SetCharVanillaTagFn = void(WINAPI*)(uint32_t enabled);
using IsDualPassRecordingFn = uint32_t(WINAPI*)(void);
using SubmitVfxEventFn = uint32_t(WINAPI*)(const BwDx7VfxEvent* evt);
using SubmitVfxEmitterFn = uint32_t(WINAPI*)(const BwDx7VfxEmitter* emitter);
using SetVfxVanillaTagFn = void(WINAPI*)(uint32_t enabled);
using IsVfxActiveFn = uint32_t(WINAPI*)(void);
using SubmitWeatherFn = uint32_t(WINAPI*)(const BwDx7WeatherState* state);
using PushAchievementToastFn = uint32_t(WINAPI*)(const BwDx7AchievementToast* toast);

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

constexpr bool IsStage8BridgeAbiCompatible(uint32_t abiVersion) noexcept {
    return abiVersion >= kBwDx7BridgeAbiVersionStage8;
}

constexpr bool IsStage8CharTagBridgeAbiCompatible(uint32_t abiVersion) noexcept {
    return abiVersion >= kBwDx7BridgeAbiVersionStage8CharTag;
}

constexpr bool IsStage9VfxBridgeAbiCompatible(uint32_t abiVersion) noexcept {
    return abiVersion >= kBwDx7BridgeAbiVersionStage9Vfx;
}

constexpr bool IsStage9WeatherBridgeAbiCompatible(uint32_t abiVersion) noexcept {
    return abiVersion >= kBwDx7BridgeAbiVersionStage9Weather;
}

constexpr bool IsAchievementsBridgeAbiCompatible(uint32_t abiVersion) noexcept {
    return abiVersion >= kBwDx7BridgeAbiVersionAchievements;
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

// Deterministic 32-bit FNV-1a lowercase ASCII hash for Stage 9 retail VFX class IDs.
constexpr uint32_t HashVfxClassIdAscii(const char* str, size_t len) noexcept {
    return HashModelTagAscii(str, len);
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
