#pragma once

#include "common/bw_dx7_bridge_abi.h"
#include "dx7/dx7_abi.h"
#include "dx7/dx7_assets.h"
#include "dx7/dx7_bridge.h"

#include <d3d11.h>
#include <windows.h>

#include <cstdint>
#include <string>
#include <string_view>
#include <type_traits>
#include <unordered_map>
#include <vector>

namespace bw::dx7 {

inline constexpr uint32_t kVfxSchemaVersion = 1u;
inline constexpr uint32_t kVfxMaxCurveKeys = 8u;
inline constexpr uint32_t kVfxMaxLayersPerPreset = 32u;
inline constexpr uint32_t kVfxMaxParticles = 8192u;
inline constexpr uint32_t kVfxMaxRibbons = 128u;
inline constexpr uint32_t kVfxMaxRibbonPoints = 64u;
inline constexpr uint32_t kVfxMaxDistortionRings = 64u;
inline constexpr uint32_t kVfxMaxActiveLights = 64u;
inline constexpr uint32_t kVfxMaxActiveInstances = 256u;
inline constexpr uint32_t kVfxReservedOneShotInstances = 64u;
inline constexpr uint32_t kVfxMaxSustainedInstances =
    kVfxMaxActiveInstances - kVfxReservedOneShotInstances;
static_assert(
    kVfxReservedOneShotInstances > 0u && kVfxReservedOneShotInstances < kVfxMaxActiveInstances,
    "One-shot headroom must leave positive capacity for both one-shots and sustained emitters"
);
inline constexpr uint32_t kVfxMaxSeenEventKeys = 512u;
inline constexpr uint64_t kVfxHotReloadIntervalMs = 500u;
inline constexpr uint32_t kVfxEmitterExpireMissedFrames = 2u;
inline constexpr float kVfxBloomThreshold = 0.85f;
inline constexpr const char* kVfxSuppressSentinel = "__suppress__";

// Deterministic SplitMix32 PRNG matching docs/vfx_schema_v1.md Section 2 and tools/vfx_viewer.
struct VfxSplitMix32 {
    uint32_t state = 0u;

    explicit constexpr VfxSplitMix32(uint32_t seed) noexcept : state(seed) {}

    constexpr uint32_t NextU32() noexcept {
        state = state + 0x9E3779B9u;
        uint32_t t = state;
        t = (t ^ (t >> 16u)) * 0x85EBCA6Bu;
        t = (t ^ (t >> 13u)) * 0xC2B2AE35u;
        return t ^ (t >> 16u);
    }

    constexpr float NextFloat01() noexcept {
        return static_cast<float>(NextU32()) * (1.0f / 4294967296.0f);
    }
};

constexpr uint32_t HashVfxSeed(uint32_t baseSeed, uint32_t layerIdx, uint32_t partIdx) noexcept {
    return baseSeed ^
           ((layerIdx + 1u) * 0x9E3779B9u) ^
           ((partIdx + 1u) * 0x85EBCA6Bu);
}

constexpr uint32_t FoldVfxKeyToSeed32(uint64_t key) noexcept {
    uint32_t lo = static_cast<uint32_t>(key & 0xFFFFFFFFull);
    uint32_t hi = static_cast<uint32_t>((key >> 32u) & 0xFFFFFFFFull);
    uint32_t h = lo ^ (hi * 0x9E3779B9u);
    h = (h ^ (h >> 16u)) * 0x85EBCA6Bu;
    h = (h ^ (h >> 13u)) * 0xC2B2AE35u;
    return h ^ (h >> 16u);
}

enum class VfxLayerType : uint8_t {
    Billboard = 0,
    SparkStreak,
    GroundRing,
    Ribbon,
    DistortionRing,
    DynamicLight,
};

enum class VfxBlendMode : uint8_t {
    Alpha = 0,
    PremulAlpha = 1,
    Additive = 2,
    Distortion = 3,
};

enum class VfxSpawnShape : uint8_t {
    Point = 0,
    Sphere,
    Hemisphere,
    Cone,
    Disk,
    Ring,
};

enum class VfxWeatherMode : uint8_t {
    None = 0,
    Rain = 1,
    Snow = 2,
};

struct VfxRange {
    float minVal = 0.0f;
    float maxVal = 0.0f;

    constexpr float Sample(VfxSplitMix32& rng) const noexcept {
        if (maxVal <= minVal) {
            return minVal;
        }
        return minVal + (maxVal - minVal) * rng.NextFloat01();
    }
};

struct VfxScalarCurve {
    uint32_t count = 0u;
    float t[kVfxMaxCurveKeys]{};
    float v[kVfxMaxCurveKeys]{};

    float Eval(float u, float defVal) const noexcept;
};

struct VfxVec3Curve {
    uint32_t count = 0u;
    float t[kVfxMaxCurveKeys]{};
    float v[kVfxMaxCurveKeys][3]{};

    void Eval(float u, const float defVal[3], float out[3]) const noexcept;
};

struct VfxLayerSpec {
    std::string name;
    bool enabled = true;
    VfxLayerType type = VfxLayerType::Billboard;
    VfxBlendMode blend = VfxBlendMode::Alpha;
    int32_t sortOrder = 0;

    // Timing
    float delay = 0.0f;
    float duration = 0.0f;       // resolved to preset.duration if omitted
    bool hasDuration = false;
    VfxRange burstCount{0.0f, 0.0f};
    bool hasBurstCount = false;
    float spawnRate = 0.0f;

    // Spawn
    VfxSpawnShape shape = VfxSpawnShape::Point;
    VfxRange radius{0.0f, 0.0f};
    float zOffset = 0.0f;
    VfxRange speed{0.0f, 0.0f};
    float coneAngleDeg = 70.0f;
    bool alignToForward = false;
    VfxRange life{1.0f, 1.0f};
    VfxRange size{1.0f, 1.0f};
    VfxRange rotationDeg{0.0f, 0.0f};
    VfxRange angularVelDeg{0.0f, 0.0f};
    float velocityStretch = 0.0f;
    float minSegmentDist = 0.35f;

    // Physics
    float gravity = 0.0f;
    float drag = 0.0f;
    float buoyancy = 0.0f;
    float windFactor = 0.0f;
    float turbulenceAmp = 0.0f;
    float turbulenceFreq = 1.2f;
    float terrainBounce = 0.0f;
    float bounceDamping = 0.55f;
    bool killBelowGround = false;

    // Material
    std::string albedoTex;
    std::string lightmapTex;
    uint32_t gridCols = 1u;
    uint32_t gridRows = 1u;
    VfxRange frameStart{0.0f, 0.0f};
    float frameRate = 0.0f;
    bool frameCrossfade = true;
    bool litSmoke = false;
    float sunLightWeight = 0.85f;
    float ambientWeight = 0.55f;
    float dynamicLightWeight = 1.0f;
    float transmissionWeight = 0.30f;
    float softFadeDist = 0.5f;
    float emissiveBoost = 0.0f;
    float distortionStrength = 0.025f;

    // Curves (max 8 keys each)
    VfxScalarCurve sizeOverLife{};
    VfxScalarCurve alphaOverLife{};
    VfxVec3Curve colorOverLife{};
    VfxScalarCurve blackbodyTempOverLife{};
    VfxScalarCurve emissiveOverLife{};
    VfxScalarCurve intensityOverLife{};
    VfxScalarCurve radiusOverLife{};
};

struct VfxWeatherVolumeSpec {
    VfxWeatherMode mode = VfxWeatherMode::None;

    std::string streakTex = "vfx_weather_rain_streak";
    std::string splashTex = "vfx_weather_splash_ring";
    std::string flakeTex = "vfx_weather_snow_sheet";
    uint32_t flakeGridCols = 4u;
    uint32_t flakeGridRows = 4u;

    uint32_t nearCount = 560u;
    float nearBox[3]{26.0f, 26.0f, 20.0f};
    uint32_t farCount = 680u;
    float farBox[3]{48.0f, 48.0f, 24.0f};

    VfxRange fallSpeed{22.0f, 22.0f};
    float windScale = 4.8f;
    VfxRange flutterAmp{0.48f, 1.05f};
    VfxRange flutterFreq{1.1f, 2.3f};

    VfxRange streakLength{1.25f, 2.20f};
    VfxRange streakWidth{0.032f, 0.052f};
    VfxRange flakeSize{0.13f, 0.26f};
    VfxRange farFlakeSize{0.18f, 0.34f};

    float nearAlpha = 0.39f;
    float farAlpha = 0.26f;
    float color[3]{0.84f, 0.90f, 0.98f};
    float sunWeight = 0.95f;
    float ambientWeight = 0.95f;
    float dynLightWeight = 2.70f;
    float camFadeNear = 2.2f;
    float camFadeSpan = 2.0f;
    float softFadeDist = 0.32f;

    bool splashEnabled = true;
    float splashGridExtent = 22.0f;
    float splashCellSize = 2.3f;
    float splashCycleSec = 0.38f;
    VfxRange splashSize{0.10f, 0.44f};
    float splashAlpha = 0.32f;
    float splashProbability = 0.64f;

    static VfxWeatherVolumeSpec MakeDefaultRain();
    static VfxWeatherVolumeSpec MakeDefaultSnow();
};

struct VfxPresetSpec {
    uint32_t schemaVersion = 0u;
    std::string id;
    std::string category;
    bool looping = false;
    float duration = 3.0f;
    float defaultScale = 1.0f;
    bool hasWeatherVolume = false;
    VfxWeatherVolumeSpec weatherVolume{};
    std::vector<VfxLayerSpec> layers;
    std::vector<uint32_t> sortedLayerIndices; // pre-sorted by layer.sortOrder ascending
    uint32_t primarySegmentLayerIdx = 0xFFFFFFFFu; // primary SparkStreak bolt for hasEndPos emitters
};

struct VfxCatalogEntry {
    std::string retailClass;
    uint32_t classIdHash = 0u;
    bool hasSizeRange = false;
    float sizeMin = 0.0f;
    float sizeMax = 0.0f;
    std::string presetId;
    bool isSuppress = false;
    float scaleMul = 1.0f;
};

struct VfxCatalogSpec {
    uint32_t schemaVersion = 0u;
    std::vector<VfxCatalogEntry> mappings;
};

struct VfxCatalogLookupResult {
    enum class Action : uint8_t {
        None = 0,
        SpawnPreset,
        Suppress,
    };

    Action action = Action::None;
    const VfxPresetSpec* preset = nullptr;
    float scaleMul = 1.0f;
};

// Pure fail-closed vfx_schema_v1 parsers (exposed for unit tests).
bool ParseVfxPresetJson(
    std::string_view jsonText,
    VfxPresetSpec& outPreset,
    std::string* outError = nullptr
);

bool ParseVfxCatalogJson(
    std::string_view jsonText,
    VfxCatalogSpec& outCatalog,
    std::string* outError = nullptr
);

// Pure bilinear terrain height lookup from a submitted 17x17 BwDx7WeatherState height patch
// (clamped to grid edges; falls back to terrainFallbackZ when hasTerrainGrid is unset).
float SampleWeatherTerrainZ(const BwDx7WeatherState& state, float wx, float wy) noexcept;

// Per-vertex layout shared by VFX billboards, sparks, ribbons, and distortion rings (52 bytes).
struct VfxVertex {
    float pos[3];     // POSITION0: world-space XYZ
    float uv[2];      // TEXCOORD0: UV
    float color[4];   // COLOR0: RGBA
    float params[4];  // TEXCOORD1: x=frameFloat, y=blackbodyTemp, z=emissiveScale, w=rotRad
};
static_assert(sizeof(VfxVertex) == 52, "VfxVertex must be tightly packed 52 bytes");
static_assert(std::is_trivially_copyable_v<VfxVertex>, "VfxVertex must be POD");
static_assert(std::is_standard_layout_v<VfxVertex>, "VfxVertex must have standard layout");

struct VfxFrameInput {
    ID3D11DeviceContext* context = nullptr;
    ID3D11RenderTargetView* targetRtv = nullptr;
    ID3D11Texture2D* targetColorTex = nullptr;
    ID3D11Texture2D* depthTex = nullptr;
    ID3D11DepthStencilView* targetDsv = nullptr;
    ID3D11ShaderResourceView* depthSrv = nullptr;
    ID3D11Texture2D* fxaaScratchTex = nullptr;
    ID3D11ShaderResourceView* fxaaScratchSrv = nullptr;
    ID3D11Buffer* dynamicLightsCb = nullptr;
    Dx7AssetManager* assetManager = nullptr;
    std::wstring assetBaseDir;
    uint32_t rtWidth = 0u;
    uint32_t rtHeight = 0u;
    D3DVIEWPORT7 viewport{};
    D3DMATRIX view{};
    D3DMATRIX proj{};
    float cameraWorldPos[3]{0.0f, 0.0f, 0.0f};
    float sunDir[3]{-0.35f, -0.45f, -0.82f};
    float sunDiffuse[3]{1.0f, 0.96f, 0.88f};
    float sunAmbient[3]{0.36f, 0.40f, 0.46f};
    bool enableBloom = true;
    float bloomStrength = 0.45f;
    bool enableHeatHaze = true;
    bool enableWeather = true;
};

struct VfxPassStats {
    uint64_t passesRendered = 0u;
    uint64_t particlesRendered = 0u;
    uint64_t ribbonsRendered = 0u;
    uint64_t distortionRingsRendered = 0u;
    uint64_t bloomPassesRendered = 0u;
    uint64_t distortionPassesRendered = 0u;
    uint64_t activeDynamicLightsExported = 0u;
    uint64_t weatherQuadsRendered = 0u;
    uint64_t weatherPassesRendered = 0u;
};

// Clean-room Stage 9 Tier-3 D3D11 VFX engine (Soft Particles, 6-point lit smoke,
// 5-stop Blackbody fire, 3-level Dual-Filter Kawase bloom, quarter-res heat distortion).
// Internal backend resource: never touches D3D11Backend::g_liveGpuResourceCount.
class Dx7VfxPass final {
public:
    Dx7VfxPass();
    ~Dx7VfxPass() { Shutdown(); }

    Dx7VfxPass(const Dx7VfxPass&) = delete;
    Dx7VfxPass& operator=(const Dx7VfxPass&) = delete;

    bool Initialize(ID3D11Device* device, D3D_FEATURE_LEVEL featureLevel);
    void Shutdown() noexcept;
    bool IsReady() const noexcept {
        return device_ != nullptr &&
               vfxVs_ != nullptr && vfxPs_ != nullptr && distortPs_ != nullptr &&
               fullscreenVs_ != nullptr && kawaseDownPs_ != nullptr &&
               kawaseUpPs_ != nullptr && compositePs_ != nullptr && bloomAddPs_ != nullptr &&
               vfxInputLayout_ != nullptr && frameCb_ != nullptr && drawCb_ != nullptr &&
               postCb_ != nullptr && vertexBuf_ != nullptr;
    }

    // Loads or throttled-hot-reloads (500ms) <baseDir>\bw_assets\vfx\catalog.json and presets\*.vfx.json.
    bool EnsureAssetsLoaded(const std::wstring& baseDir);
    bool EnsureAssetsLoadedAt(const std::wstring& baseDir, uint64_t nowTickMs);

    // Resolves a retail class hash + scale using half-open [min, max) sizeRange matching
    // and safe __suppress__ sentinel gating.
    VfxCatalogLookupResult ResolveCatalogMapping(uint32_t classIdHash, float scale) const noexcept;

    // Resolves a bridge submission against the catalog, seen one-shot dedup ring, active
    // sustained emitters, unstepped (age == 0) active one-shots, all same-frame queued events
    // and emitters, and reserved one-shot headroom so retail FX are never suppressed when an
    // instance slot cannot be allocated without prematurely evicting unstepped one-shots.
    VfxResolveDecision ResolveBridgeSubmission(
        uint32_t classIdHash,
        float scale,
        uint64_t key,
        bool isSustained,
        const uint64_t* pendingEventKeys = nullptr,
        size_t pendingEventCount = 0u,
        const uint64_t* pendingEmitterKeys = nullptr,
        size_t pendingEmitterCount = 0u
    ) const noexcept;

    bool HasSeenEventKey(uint64_t eventKey) const noexcept;
    bool HasActiveSustainedEmitter(uint64_t emitterKey) const noexcept;

    // Frame preparation: reloads assets (throttled), ingests events/emitters, advances
    // simulation by pause-aware simDeltaSec (0 during Active Pause), and populates active
    // VFX dynamic lights for DynamicLightsCB injection.
    void PrepareFrame(
        const std::wstring& baseDir,
        float simTimeSec,
        const std::vector<BwDx7VfxEvent>& events,
        const std::vector<BwDx7VfxEmitter>& emitters,
        std::vector<BwDx7DynamicLight>& outDynamicLights,
        float windStrength = 0.35f,
        const BwDx7WeatherState* weatherState = nullptr
    );

    // Direct simulation entry points for deterministic unit testing.
    void IngestFrameInputs(
        const std::vector<BwDx7VfxEvent>& events,
        const std::vector<BwDx7VfxEmitter>& emitters,
        bool advanceMissedFrames
    );
    void StepSimulation(float simDeltaSec, float windStrength = 0.35f);
    void GatherActiveDynamicLights(std::vector<BwDx7DynamicLight>& outLights) const;

    // Executes Post-Grass / Pre-FXAA transparent VFX pass (Soft Particles + MRT Emissive +
    // Quarter-Res Heat Distortion + 3-Level Half-Res Kawase Bloom).
    bool Execute(const VfxFrameInput& input);

    // Resets simulation pools & timing state (preserves compiled shaders and loaded JSON specs).
    void ResetSimulation() noexcept;

    // Resets simulation and invalidates cached asset lookup state on mission/level transition.
    void ClearAssetCache() noexcept;

    VfxPassStats GetStats() const noexcept { return stats_; }
    size_t GetLoadedPresetCount() const noexcept { return presets_.size(); }
    size_t GetCatalogMappingCount() const noexcept { return catalog_.mappings.size(); }
    bool HasLoadedAssets() const noexcept { return !presets_.empty() && !catalog_.mappings.empty(); }
    bool HasWeatherPresets() const noexcept;
    bool IsWeatherReady(
        uint32_t weatherType,
        Dx7AssetManager* assetManager,
        const std::wstring& baseDir
    ) const noexcept;
    const VfxPresetSpec* FindPreset(std::string_view id) const noexcept;
    const BwDx7WeatherState& GetActiveWeatherState() const noexcept { return activeWeather_; }
    void SetActiveWeatherState(const BwDx7WeatherState* weatherState) noexcept;
    float GetSimElapsedSec() const noexcept { return simElapsedSec_; }

    size_t GetActiveParticleCount() const noexcept { return activeParticleCount_; }
    size_t GetActiveRibbonCount() const noexcept { return activeRibbonCount_; }
    size_t GetActiveDistortionCount() const noexcept { return activeDistortionCount_; }
    size_t GetActiveLightCount() const noexcept { return activeLightCount_; }
    size_t GetActiveInstanceCount() const noexcept { return activeInstanceCount_; }
    size_t GetActiveSustainedCount() const noexcept { return activeSustainedCount_; }
    bool HasActiveVisuals() const noexcept;
    uint32_t GetReadOnlyDsvCreateCountForTest() const noexcept { return readOnlyDsvCreateCount_; }
    bool HasAllocatedRenderTargetsForTest() const noexcept {
        return emissiveRt_.tex != nullptr || bloom2Rt_.tex != nullptr ||
               bloom4Rt_.tex != nullptr || bloom8Rt_.tex != nullptr ||
               distortRt_.tex != nullptr || cachedReadOnlyDsv_ != nullptr ||
               depthCopyTex_ != nullptr;
    }
    bool TryInspectActiveParticleForTest(
        size_t activeOrdinal,
        float outPos[3],
        float outVel[3],
        float& outGroundZ,
        uint32_t& outLayerIdx
    ) const noexcept;
    bool TryInspectActiveRibbonOwnerForTest(
        size_t activeOrdinal,
        uint32_t& outOwnerSlot
    ) const noexcept;

    static constexpr size_t GetParticlePoolCapacity() noexcept { return kVfxMaxParticles; }
    static constexpr size_t GetRibbonPoolCapacity() noexcept { return kVfxMaxRibbons; }
    static constexpr size_t GetRibbonPointCapacity() noexcept { return kVfxMaxRibbonPoints; }
    static constexpr size_t GetDistortionPoolCapacity() noexcept { return kVfxMaxDistortionRings; }
    static constexpr size_t GetLightPoolCapacity() noexcept { return kVfxMaxActiveLights; }
    static constexpr size_t GetInstancePoolCapacity() noexcept { return kVfxMaxActiveInstances; }
    static constexpr size_t GetSustainedPoolCapacity() noexcept { return kVfxMaxSustainedInstances; }
    static constexpr size_t GetReservedOneShotHeadroom() noexcept { return kVfxReservedOneShotInstances; }

private:
    struct VfxParticle {
        bool active = false;
        uint32_t presetIndex = 0u;
        uint32_t layerIdx = 0u;
        float x = 0.0f;
        float y = 0.0f;
        float z = 0.0f;
        float vx = 0.0f;
        float vy = 0.0f;
        float vz = 0.0f;
        float age = 0.0f;
        float life = 1.0f;
        float baseSize = 1.0f;
        float rot = 0.0f;
        float angVel = 0.0f;
        float frameStart = 0.0f;
        float seedPhase = 0.0f;
        float groundZ = 0.04f;
        float tint[3]{1.0f, 1.0f, 1.0f};
        bool isSegment = false;
        float segEnd[3]{0.0f, 0.0f, 0.0f};
    };

    struct VfxRibbonPoint {
        float x = 0.0f;
        float y = 0.0f;
        float z = 0.0f;
        float vx = 0.0f;
        float vy = 0.0f;
        float vz = 0.0f;
        float age = 0.0f;
        float life = 1.0f;
        float baseSize = 1.0f;
    };

    struct VfxRibbon {
        bool active = false;
        uint32_t presetIndex = 0u;
        uint32_t layerIdx = 0u;
        uint32_t ownerInstanceSlot = 0xFFFFFFFFu;
        float tint[3]{1.0f, 1.0f, 1.0f};
        uint32_t pointCount = 0u;
        VfxRibbonPoint points[kVfxMaxRibbonPoints]{};
    };

    struct VfxDynamicLightInst {
        bool active = false;
        uint32_t presetIndex = 0u;
        uint32_t layerIdx = 0u;
        float x = 0.0f;
        float y = 0.0f;
        float z = 0.0f;
        float age = 0.0f;
        float life = 1.0f;
        float scale = 1.0f;
        float tint[3]{1.0f, 1.0f, 1.0f};
    };

    struct VfxLayerRuntime {
        bool burstDone = false;
        float spawnAccum = 0.0f;
        uint32_t spawnIndex = 0u;
        uint32_t ribbonSlot = 0xFFFFFFFFu;
    };

    struct VfxInstance {
        bool active = false;
        bool isSustained = false;
        bool seenThisFrame = false;
        uint32_t missedFrames = 0u;
        uint64_t key = 0u;
        uint32_t presetIndex = 0u;
        uint32_t seed = 0u;
        float age = 0.0f;
        float duration = 1.0f;
        float scale = 1.0f;
        float origin[3]{0.0f, 0.0f, 0.0f};
        float endPos[3]{0.0f, 0.0f, 0.0f};
        float forward[3]{0.0f, 0.0f, 1.0f};
        float tint[3]{1.0f, 1.0f, 1.0f};
        bool hasEndPos = false;
        bool hasTint = false;
        uint32_t layerCount = 0u;
        VfxLayerRuntime layers[kVfxMaxLayersPerPreset]{};
    };

    struct RenderTargetPair {
        ID3D11Texture2D* tex = nullptr;
        ID3D11RenderTargetView* rtv = nullptr;
        ID3D11ShaderResourceView* srv = nullptr;
        uint32_t width = 0u;
        uint32_t height = 0u;

        void Release() noexcept;
    };

    bool CreateShaders(D3D_FEATURE_LEVEL featureLevel);
    bool CreateStaticResources();
    bool EnsureRenderTargets(uint32_t rtW, uint32_t rtH);
    bool EnsureDepthCopyTarget(uint32_t w, uint32_t h);
    ID3D11DepthStencilView* EnsureReadOnlyDepthDsv(ID3D11Texture2D* depthTex) noexcept;
    void ReleaseRenderTargets() noexcept;

    uint64_t ComputeAssetsFingerprint(const std::wstring& baseDir, std::vector<std::wstring>& outPresetFiles) const;
    void ReloadAssetsLocked(const std::wstring& baseDir, const std::vector<std::wstring>& presetFiles);
    bool HasValidExplosionReplacement() const noexcept;
    uint32_t FindPresetIndex(std::string_view id) const noexcept;

    void RecordSeenEventKey(uint64_t eventKey) noexcept;
    uint32_t AllocateInstanceSlot(bool isSustained) noexcept;
    uint32_t AllocateRibbonSlot() noexcept;
    void SpawnLayerParticle(
        VfxInstance& inst,
        const VfxPresetSpec& preset,
        uint32_t layerIdx,
        const float windVec[3]
    ) noexcept;
    void StepSimulationSubstep(float dt, float windStrength) noexcept;

    ID3D11ShaderResourceView* ResolveVfxTexture(
        const VfxFrameInput& input,
        const std::string& texStem,
        bool isLightmap
    ) noexcept;
    bool UploadVertices(
        ID3D11DeviceContext* ctx,
        const VfxVertex* verts,
        uint32_t vertCount,
        uint32_t& outStartVertex
    ) noexcept;

    ID3D11Device* device_ = nullptr;
    D3D_FEATURE_LEVEL featureLevel_ = D3D_FEATURE_LEVEL_11_0;

    // Compiled shaders & input layout
    ID3D11VertexShader* vfxVs_ = nullptr;
    ID3D11PixelShader* vfxPs_ = nullptr;
    ID3D11PixelShader* distortPs_ = nullptr;
    ID3D11VertexShader* fullscreenVs_ = nullptr;
    ID3D11PixelShader* kawaseDownPs_ = nullptr;
    ID3D11PixelShader* kawaseUpPs_ = nullptr;
    ID3D11PixelShader* compositePs_ = nullptr;
    ID3D11PixelShader* bloomAddPs_ = nullptr;
    ID3D11InputLayout* vfxInputLayout_ = nullptr;

    // Constant buffers & dynamic vertex ring
    ID3D11Buffer* frameCb_ = nullptr;
    ID3D11Buffer* drawCb_ = nullptr;
    ID3D11Buffer* postCb_ = nullptr;
    ID3D11Buffer* vertexBuf_ = nullptr;
    uint32_t vertexBufCapacity_ = 0u;
    uint32_t vertexBufWritePos_ = 0u;

    // Pipeline states & fallback 1x1 textures
    ID3D11RasterizerState* rsNoCull_ = nullptr;
    ID3D11DepthStencilState* dssDepthReadOnly_ = nullptr;
    ID3D11DepthStencilState* dssDepthDisabled_ = nullptr;
    ID3D11BlendState* bsAlpha_ = nullptr;
    ID3D11BlendState* bsPremulAlpha_ = nullptr;
    ID3D11BlendState* bsAdditive_ = nullptr;
    ID3D11BlendState* bsDistortAdd_ = nullptr;
    ID3D11BlendState* bsBloomAdd_ = nullptr;
    ID3D11BlendState* bsOpaque_ = nullptr;
    ID3D11SamplerState* sampLinearClamp_ = nullptr;
    ID3D11SamplerState* sampLinearWrapU_ = nullptr;
    ID3D11SamplerState* sampPointClamp_ = nullptr;
    ID3D11Texture2D* fallbackWhiteTex_ = nullptr;
    ID3D11ShaderResourceView* fallbackWhiteSrv_ = nullptr;
    ID3D11Texture2D* fallbackLightmapTex_ = nullptr;
    ID3D11ShaderResourceView* fallbackLightmapSrv_ = nullptr;

    // Offscreen render targets (lazily allocated at rtW x rtH; bloom4/bloom2 reused for Kawase upsample)
    uint32_t targetsWidth_ = 0u;
    uint32_t targetsHeight_ = 0u;
    RenderTargetPair emissiveRt_{};
    RenderTargetPair bloom2Rt_{};
    RenderTargetPair bloom4Rt_{};
    RenderTargetPair bloom8Rt_{};
    RenderTargetPair distortRt_{};

    // Cached read-only depth DSV keyed by input.depthTex (invalidated on pointer change or ReleaseRenderTargets)
    ID3D11Texture2D* cachedReadOnlyDepthTex_ = nullptr;
    ID3D11DepthStencilView* cachedReadOnlyDsv_ = nullptr;
    uint32_t readOnlyDsvCreateCount_ = 0u;

    // FL 10_0 / 10_1 fallback depth copy texture (allocated only if D3D11_DSV_READ_ONLY_DEPTH fails)
    ID3D11Texture2D* depthCopyTex_ = nullptr;
    ID3D11ShaderResourceView* depthCopySrv_ = nullptr;
    uint32_t depthCopyW_ = 0u;
    uint32_t depthCopyH_ = 0u;

    // Asset catalog & presets (throttled 500ms hot-reload)
    std::wstring loadedBaseDir_;
    bool assetsLoadedOnce_ = false;
    uint64_t lastReloadCheckMs_ = 0u;
    uint64_t lastAssetsFingerprint_ = 0u;
    VfxCatalogSpec catalog_{};
    std::vector<VfxPresetSpec> presets_;
    std::unordered_map<std::string, uint32_t> presetIndexById_;

    // Fixed-capacity pre-allocated simulation pools (zero per-frame heap churn)
    std::vector<VfxParticle> particles_;
    std::vector<VfxParticle> distortionRings_;
    std::vector<VfxRibbon> ribbons_;
    std::vector<VfxDynamicLightInst> lights_;
    std::vector<VfxInstance> instances_;
    uint64_t seenEventKeys_[kVfxMaxSeenEventKeys]{};
    uint32_t seenEventKeyCursor_ = 0u;
    uint32_t seenEventKeyCount_ = 0u;

    size_t activeParticleCount_ = 0u;
    size_t activeDistortionCount_ = 0u;
    size_t activeRibbonCount_ = 0u;
    size_t activeLightCount_ = 0u;
    size_t activeInstanceCount_ = 0u;
    size_t activeSustainedCount_ = 0u;

    bool hasLastSimTime_ = false;
    float lastSimTimeSec_ = 0.0f;
    float simElapsedSec_ = 0.0f;
    BwDx7WeatherState activeWeather_{};
    float weatherWindStrength_ = 0.35f;

    // Reusable per-frame CPU vertex & sorting scratch buffers
    std::vector<VfxVertex> vertScratch_;
    std::vector<uint32_t> sortIdxScratch_;
    std::vector<float> sortDistScratch_;

    VfxPassStats stats_{};
};

} // namespace bw::dx7
