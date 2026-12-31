#pragma once

#include "common/bw_dx7_bridge_abi.h"
#include "dx7/dx7_abi.h"
#include "dx7/dx7_assets.h"
#include "dx7/dx7_config.h"
#include "dx7/dx7_csm.h"
#include "dx7/dx7_shaders.h"

#include <d3d11.h>

#include <cstdint>
#include <string>
#include <type_traits>
#include <vector>

namespace bw::dx7 {

inline constexpr uint32_t kMaxGrassBendersGpu = 64u;
inline constexpr uint32_t kGrassVertsPerTuft = 36u;
inline constexpr uint32_t kGrassVerticesPerTuft = kGrassVertsPerTuft;
inline constexpr uint32_t kGrassTexelsPerTriangle = 9u;
inline constexpr uint32_t kGrassInitialTriangleCapacity = 2048u;
inline constexpr uint32_t kGrassMaxTuftsPerTriangle = 32u;
inline constexpr float kGrassAlphaCutoutRef = 0.38f;
inline constexpr const char* kGrassAtlasAssetKey = "terrain/grass_atlas";

inline constexpr uint32_t kGrassFlagCsmActive     = 1u << 0;
inline constexpr uint32_t kGrassFlagDynamicLights = 1u << 1;
inline constexpr uint32_t kGrassFlagFogEnable     = 1u << 2;
inline constexpr uint32_t kGrassFlagInteractive   = 1u << 3;
inline constexpr uint32_t kGrassFlagRangeFog      = 1u << 4;
inline constexpr uint32_t kGrassFlagHasAtlas      = 1u << 5;

struct GrassQualityPreset {
    float baseDensity = 0.0f;    // base tufts per m^2
    float distanceScale = 0.0f;  // multiplier on GrassDistance
    uint32_t frameCap = 0u;      // max tufts per frame
};

GrassQualityPreset GetGrassQualityPreset(uint32_t quality) noexcept;

// Packed terrain triangle stored in SM 4.0 typed Buffer<float4> (9 float4 texels = 144 bytes):
//   [0]: (v0.pos.x,    v0.pos.y,    v0.pos.z,    v0.uv.x)
//   [1]: (v0.normal.x, v0.normal.y, v0.normal.z, v0.uv.y)
//   [2]: (v0.fow.r,    v0.fow.g,    v0.fow.b,    0.0f)
//   [3..5]: same for v1
//   [6..8]: same for v2
struct GrassTriangleGpu {
    float texels[kGrassTexelsPerTriangle][4];
};
static_assert(sizeof(GrassTriangleGpu) == 144, "GrassTriangleGpu must be 9 float4s (144 bytes)");
static_assert(std::is_trivially_copyable_v<GrassTriangleGpu>, "GrassTriangleGpu must be POD");

struct alignas(16) GrassFrameConstants {
    D3DMATRIX viewProj;          //  64 bytes: row-vector world -> clip
    D3DMATRIX view;              //  64 bytes: row-vector world -> view
    float cameraWorldPos[4];     //  16 bytes: xyz = camera world pos, w = simTimeSec
    float sunDir[4];             //  16 bytes: xyz = normalized sun travel dir, w = 0
    float sunDiffuse[4];         //  16 bytes: rgb = sun diffuse color, w = 0
    float sunAmbient[4];         //  16 bytes: rgb = ambient color, w = 0
    float fogColor[4];           //  16 bytes: rgb = fog color, w = fogDensity
    float grassParams0[4];       //  16 bytes: x = grassHeight, y = grassDensity, z = grassFadeStart, w = grassFadeEnd
    float grassParams1[4];       //  16 bytes: x = grassWind, y = grassCrackTufts, z = fogStart, w = fogEnd
    uint32_t grassCounts[4];     //  16 bytes: x = tuftsPerTri, y = triCount, z = grassFlags, w = fogMode
};
static_assert(sizeof(GrassFrameConstants) == 256, "GrassFrameConstants exact size check");
static_assert(sizeof(GrassFrameConstants) % 16 == 0, "GrassFrameConstants must be 16-byte aligned");

struct alignas(16) GrassBendersConstants {
    uint32_t benderInfo[4];                      //   16 bytes: x = benderCount (0..64)
    float posRadius[kMaxGrassBendersGpu][4];     // 1024 bytes: xyz = worldPos, w = radius
    float strengthFlags[kMaxGrassBendersGpu][4]; // 1024 bytes: x = strength, y = float(flags), zw = 0
};
static_assert(sizeof(GrassBendersConstants) == 2064, "GrassBendersConstants exact size check");
static_assert(sizeof(GrassBendersConstants) % 16 == 0, "GrassBendersConstants must be 16-byte aligned");

// Non-owning view of one recorded Mission terrain draw eligible for grass instancing.
struct GrassTerrainDrawInput {
    const NormalizedFfpVertex* vertices = nullptr;
    uint32_t vertexCount = 0u;
    const uint16_t* indices = nullptr;
    uint32_t indexCount = 0u;
    D3D11_PRIMITIVE_TOPOLOGY topology = D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST;
    D3DMATRIX world{};
    uint32_t texCoordIndex0 = 0u;
    bool hasNormal = true;
    ID3D11ShaderResourceView* tileSrv = nullptr;
};

struct GrassFrameInput {
    ID3D11RenderTargetView* targetRtv = nullptr;
    ID3D11DepthStencilView* targetDsv = nullptr;
    D3DVIEWPORT7 viewport{};
    D3DMATRIX view{};
    D3DMATRIX proj{};
    float cameraWorldPos[3]{0.0f, 0.0f, 0.0f};
    float sunDir[3]{-0.35f, -0.45f, -0.82f};
    float sunDiffuse[3]{0.60f, 0.58f, 0.52f};
    float sunAmbient[3]{0.48f, 0.50f, 0.48f};
    bool fogEnable = false;
    bool rangeFog = false;
    uint32_t fogMode = 0u;
    float fogColor[3]{0.0f, 0.0f, 0.0f};
    float fogStart = 0.0f;
    float fogEnd = 0.0f;
    float fogDensity = 0.0f;
    float simTimeSec = 0.0f;
    TerrainConfig terrainCfg{};
    bool csmActive = false;
    const CsmFrameData* csmFrame = nullptr;
    ID3D11ShaderResourceView* csmSrv = nullptr;
    ID3D11SamplerState* csmCmpSampler = nullptr;
    ID3D11Buffer* csmTerrainCb = nullptr;
    ID3D11Buffer* dynamicLightsCb = nullptr;
    bool dynamicLightsActive = false;
    ID3D11Buffer* rotorShadowCb = nullptr;
    ID3D11Buffer* blastMaskCb = nullptr;
    ID3D11ShaderResourceView* blastMaskSrv = nullptr;
    ID3D11SamplerState* blastMaskSamp = nullptr;
    const std::vector<BwDx7GrassBender>* submittedBenders = nullptr;
    const GrassTerrainDrawInput* terrainDraws = nullptr;
    uint32_t terrainDrawCount = 0u;
    Dx7AssetManager* assetManager = nullptr;
    std::wstring assetBaseDir;
    bool useAssetBaseDirOverride = false;
};

struct GrassPassStats {
    uint64_t passesRendered = 0u;
    uint64_t drawCallsIssued = 0u;
    uint64_t trianglesProcessed = 0u;
    uint64_t tuftsSubmitted = 0u;
};

// Selects up to 64 nearest valid grass benders by 3D distance to cameraWorldPos.
// When maxDistFromCamera > 0, rejects benders whose XY distance exceeds (maxDistFromCamera + radius).
// Returns 0 and zeroes outCb when interactiveEnabled is false or no valid benders exist.
uint32_t SelectNearestGrassBenders(
    const std::vector<BwDx7GrassBender>& submittedBenders,
    const float cameraWorldPos[3],
    bool interactiveEnabled,
    GrassBendersConstants& outCb,
    float maxDistFromCamera = 0.0f
) noexcept;

// Returns true iff at least one active bender in bendersCb intersects the terrain tile's
// world-space XY bounding circle (tileCenterX, tileCenterY, tileRadius).
bool DoesTileIntersectAnyGrassBender(
    float tileCenterX,
    float tileCenterY,
    float tileRadius,
    const GrassBendersConstants& bendersCb
) noexcept;

// Unpacks visible triangles (TRIANGLELIST / TRIANGLESTRIP, indexed or non-indexed) from one
// terrain draw into 9-float4 GrassTriangleGpu elements and accumulates total triangle area.
// Returns the number of valid non-degenerate triangles appended to outTriangles.
uint32_t UnpackTerrainDrawTriangles(
    const GrassTerrainDrawInput& draw,
    std::vector<GrassTriangleGpu>& outTriangles,
    float& outTotalArea
);

// Self-contained procedural 3D GPU grass renderer owned by D3D11Backend.
// Uses SM 4.0 typed Buffer<float4> (zero SM 5.0 StructuredBuffer dependency) and
// internal D3D11 pipeline objects (never touches D3D11Backend::g_liveGpuResourceCount).
class Dx7GrassPass final {
public:
    Dx7GrassPass() = default;
    ~Dx7GrassPass() { Release(); }

    Dx7GrassPass(const Dx7GrassPass&) = delete;
    Dx7GrassPass& operator=(const Dx7GrassPass&) = delete;

    bool Initialize(ID3D11Device* device, D3D_FEATURE_LEVEL featureLevel);
    void Release() noexcept;
    bool IsReady() const noexcept {
        return vs_ != nullptr && ps_ != nullptr && frameCb_ != nullptr && bendersCb_ != nullptr &&
               triBuffer_ != nullptr && triSrv_ != nullptr && rs_ != nullptr && dss_ != nullptr &&
               bs_ != nullptr && linearClampSampler_ != nullptr && atlasSampler_ != nullptr;
    }

    bool Execute(
        ID3D11Device* device,
        ID3D11DeviceContext* context,
        const GrassFrameInput& input,
        GrassPassStats* ioStats = nullptr
    );

    uint32_t GetTriangleBufferCapacity() const noexcept { return triCapacity_; }

private:
    bool EnsureTriangleBuffer(ID3D11Device* device, uint32_t requiredTriangles);

    ID3D11VertexShader* vs_ = nullptr;
    ID3D11PixelShader* ps_ = nullptr;
    ID3D11Buffer* frameCb_ = nullptr;
    ID3D11Buffer* bendersCb_ = nullptr;
    ID3D11Buffer* triBuffer_ = nullptr;
    ID3D11ShaderResourceView* triSrv_ = nullptr;
    uint32_t triCapacity_ = 0u;

    ID3D11RasterizerState* rs_ = nullptr;
    ID3D11DepthStencilState* dss_ = nullptr;
    ID3D11BlendState* bs_ = nullptr;
    ID3D11SamplerState* linearClampSampler_ = nullptr;
    ID3D11SamplerState* atlasSampler_ = nullptr;

    std::vector<GrassTriangleGpu> triScratch_;
};

} // namespace bw::dx7
