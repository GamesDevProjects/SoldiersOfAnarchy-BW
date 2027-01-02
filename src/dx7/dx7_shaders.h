#pragma once

#include "common/bw_char_pose.h"
#include "common/bw_dx7_bridge_abi.h"
#include "dx7/dx7_abi.h"
#include "dx7/dx7_csm.h"
#include "dx7/dx7_state.h"
#include "dx7/dx7_vb.h"

#include <d3d11.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string_view>
#include <type_traits>
#include <vector>

namespace bw::dx7 {

// ---------------------------------------------------------------------------
// Normalized Fixed-Function Pipeline Vertex Format (All 11 Observed FVFs)
// ---------------------------------------------------------------------------

struct NormalizedFfpVertex {
    float pos[4];          // Untransformed: (x, y, z, 1); Transformed XYZRHW: clip (ndcX*w, ndcY*w, ndcZ*w, w)
    float worldPos[3];     // Untransformed object-space seed (VS computes worldPos); Transformed: (sx, sy, sz)
    float worldNormal[3];  // Untransformed object-space normal (VS computes worldNormal); Transformed: (0, 0, 0)
    float diffuse[4];      // Unpacked RGBA float4 (defaults to 1,1,1,1)
    float specular[4];     // Unpacked RGBA float4 (defaults to 0,0,0,1; .a carries XYZRHW vertex fog)
    float uv0[2];          // Stage 0 texture coordinates
    float uv1[2];          // Stage 1 texture coordinates
};
static_assert(sizeof(NormalizedFfpVertex) == 88, "NormalizedFfpVertex must be tightly packed 88 bytes");
static_assert(std::is_trivially_copyable_v<NormalizedFfpVertex>, "NormalizedFfpVertex must be POD");

inline constexpr D3D11_INPUT_ELEMENT_DESC kNormalizedFfpInputElements[] = {
    {"POSITION", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, static_cast<UINT>(offsetof(NormalizedFfpVertex, pos)),         D3D11_INPUT_PER_VERTEX_DATA, 0},
    {"TEXCOORD", 2, DXGI_FORMAT_R32G32B32_FLOAT,    0, static_cast<UINT>(offsetof(NormalizedFfpVertex, worldPos)),    D3D11_INPUT_PER_VERTEX_DATA, 0},
    {"NORMAL",   0, DXGI_FORMAT_R32G32B32_FLOAT,    0, static_cast<UINT>(offsetof(NormalizedFfpVertex, worldNormal)), D3D11_INPUT_PER_VERTEX_DATA, 0},
    {"COLOR",    0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, static_cast<UINT>(offsetof(NormalizedFfpVertex, diffuse)),     D3D11_INPUT_PER_VERTEX_DATA, 0},
    {"COLOR",    1, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, static_cast<UINT>(offsetof(NormalizedFfpVertex, specular)),    D3D11_INPUT_PER_VERTEX_DATA, 0},
    {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT,       0, static_cast<UINT>(offsetof(NormalizedFfpVertex, uv0)),         D3D11_INPUT_PER_VERTEX_DATA, 0},
    {"TEXCOORD", 1, DXGI_FORMAT_R32G32_FLOAT,       0, static_cast<UINT>(offsetof(NormalizedFfpVertex, uv1)),         D3D11_INPUT_PER_VERTEX_DATA, 0},
};
inline constexpr UINT kNormalizedFfpInputElementCount =
    static_cast<UINT>(sizeof(kNormalizedFfpInputElements) / sizeof(kNormalizedFfpInputElements[0]));

// ---------------------------------------------------------------------------
// FFP Shader Constant Buffer Layouts (strict 16-byte HLSL cbuffer alignment)
// ---------------------------------------------------------------------------

inline constexpr uint32_t kVsFlagTransformed      = 1u << 0;
inline constexpr uint32_t kVsFlagLighting         = 1u << 1;
inline constexpr uint32_t kVsFlagHasNormal        = 1u << 2;
inline constexpr uint32_t kVsFlagHasDiffuse       = 1u << 3;
inline constexpr uint32_t kVsFlagColorVertex      = 1u << 4;
inline constexpr uint32_t kVsFlagNormalizeNormals = 1u << 5;
inline constexpr uint32_t kVsFlagFogEnable        = 1u << 6;
inline constexpr uint32_t kVsFlagRangeFog         = 1u << 7;
inline constexpr uint32_t kVsFlagHasSpecular      = 1u << 8;

struct alignas(16) FfpLightGpu {
    float diffuse[4];   // rgb = diffuse, a = lightType (0=off, 1=point, 2=spot, 3=directional)
    float ambient[4];   // rgb = ambient, a = range
    float position[4];  // xyz = position, w = attenuation0
    float direction[4]; // xyz = normalized travel direction, w = attenuation1
    float extra[4];     // x = attenuation2, y = cos(theta/2), z = cos(phi/2), w = falloff
};
static_assert(sizeof(FfpLightGpu) == 80, "FfpLightGpu must be 80 bytes (5 float4s)");
static_assert(sizeof(FfpLightGpu) % 16 == 0, "FfpLightGpu must be 16-byte aligned");

struct alignas(16) FfpVsConstants {
    D3DMATRIX world;
    D3DMATRIX view;
    D3DMATRIX proj;
    D3DMATRIX worldInvTranspose;
    float matDiffuse[4];
    float matAmbient[4];
    float matEmissive[4];
    float matSpecular[4]; // w = specular power
    float globalAmbient[4];
    float fogParams[4];   // x = start, y = end, z = density, w = unused
    uint32_t vsFlags[4];  // x = bitflags, y = fogVertexMode, z = activeLightCount, w = packed material sources
    FfpLightGpu lights[kMaxLights];
};
static_assert(sizeof(FfpVsConstants) == 1008, "FfpVsConstants exact size check");
static_assert(sizeof(FfpVsConstants) % 16 == 0, "FfpVsConstants must be 16-byte aligned");
static_assert(offsetof(FfpVsConstants, worldInvTranspose) == 192, "FfpVsConstants::worldInvTranspose offset");
static_assert(offsetof(FfpVsConstants, lights) == 368, "FfpVsConstants::lights offset");

struct alignas(16) FfpPsConstants {
    float textureFactor[4];
    float fogColor[4];
    float fogParams[4];     // x = start, y = end, z = density, w = alphaRef (0..255)
    uint32_t stage0[4];     // x = colorOp, y = colorArg1, z = colorArg2, w = texCoordIndex
    uint32_t stage0Alpha[4];// x = alphaOp, y = alphaArg1, z = alphaArg2, w = hasBoundTex0
    uint32_t stage1[4];     // x = colorOp, y = colorArg1, z = colorArg2, w = texCoordIndex
    uint32_t stage1Alpha[4];// x = alphaOp, y = alphaArg1, z = alphaArg2, w = hasBoundTex1
    uint32_t psFlags[4];    // x = alphaTestEnable, y = alphaFunc, z = fogEnable, w = fogTableMode
    uint32_t psExtra[4];    // x = specularEnable, y = fogVertexActive, z = reserved, w = reserved
};
static_assert(sizeof(FfpPsConstants) == 144, "FfpPsConstants exact size check");
static_assert(sizeof(FfpPsConstants) % 16 == 0, "FfpPsConstants must be 16-byte aligned");

// ---------------------------------------------------------------------------
// CSM & Terrain Constant Buffer (register b2) + Shadow Pass CB (register b3)
// ---------------------------------------------------------------------------

inline constexpr uint32_t kCsmFlagActive                = 1u << 0;
inline constexpr uint32_t kCsmFlagIsTerrainDraw         = 1u << 1;
inline constexpr uint32_t kCsmFlagIsTransformed2D       = 1u << 2;
inline constexpr uint32_t kCsmFlagMicroDetailEnable     = 1u << 3;
inline constexpr uint32_t kCsmFlagDynamicLightsEligible = 1u << 4;

inline constexpr uint32_t kMaxDynamicLights             = 32u;
inline constexpr uint32_t kDynLightFlagEnabled          = 1u << 0;

struct alignas(16) DynamicLightsConstants {
    float posRadius[kMaxDynamicLights][4];      // 512 bytes: xyz = world pos, w = radius
    float dirConeCos[kMaxDynamicLights][4];     // 512 bytes: xyz = normalized spot dir, w = outer coneCos (<= -1.5f => point)
    float colorIntensity[kMaxDynamicLights][4]; // 512 bytes: rgb = tint, w = intensity
    float lightParams[4];                       //  16 bytes: x = globalIntensity, y/z/w = reserved
    uint32_t lightInfo[4];                      //  16 bytes: x = activeCount (0..32), y = kDynLightFlag* mask, z/w = reserved
};
static_assert(sizeof(DynamicLightsConstants) == 1568, "DynamicLightsConstants exact size check");
static_assert(sizeof(DynamicLightsConstants) % 16 == 0, "DynamicLightsConstants must be 16-byte aligned");

inline constexpr uint32_t kMaxRotorShadowDiscs = 8u;

struct RotorShadowDisc {
    float center[3];
    float radius;
    float normal[3];
    float opacity;
};

struct alignas(16) RotorShadowConstants {
    float discCenterRadius[kMaxRotorShadowDiscs][4];  // 128 bytes: xyz = world center, w = radius
    float discNormalOpacity[kMaxRotorShadowDiscs][4]; // 128 bytes: xyz = unit world normal (N.z >= 0), w = effective opacity [0..1]
    uint32_t info[4];                                 //  16 bytes: x = activeCount (0..8), y/z/w = reserved 0
};
static_assert(sizeof(RotorShadowConstants) == 272, "RotorShadowConstants exact size check");
static_assert(sizeof(RotorShadowConstants) % 16 == 0, "RotorShadowConstants must be 16-byte aligned");
static_assert(alignof(RotorShadowConstants) >= 16, "RotorShadowConstants must be 16-byte aligned");
static_assert(offsetof(RotorShadowConstants, discNormalOpacity) == 128, "RotorShadowConstants::discNormalOpacity offset");
static_assert(offsetof(RotorShadowConstants, info) == 256, "RotorShadowConstants::info offset");

struct alignas(16) CsmTerrainConstants {
    D3DMATRIX lightViewProj[kCsmCascadeCount]; // 192 bytes: Cascades 0, 1, 2 world -> light clip
    float cascadeSplits[4];                    //  16 bytes: x = c0Far, y = c1Far, z = c2Far, w = fadeStart
    float cascadeTexelSizes[4];                //  16 bytes: x = texel0, y = texel1, z = texel2, w = invRes
    float shadowParams[4];                     //  16 bytes: x = strength, y = softness, z = normalBiasScale, w = depthBias
    float sunDirWorld[4];                      //  16 bytes: xyz = normalized light travel direction, w = 0
    float cameraWorldPos[4];                   //  16 bytes: xyz = camera world pos (s2-9 terrain micro-detail), w = 0
    float terrainParams[4];                    //  16 bytes: x = detailStr, y = normalStr, z = scale, w = 0
    float terrainFadeParams[4];                //  16 bytes: x = fadeStart, y = fadeEnd, z = 0, w = 0
    uint32_t csmFlags[4];                      //  16 bytes: x = kCsmFlag* mask, y = hasNormal, z/w = reserved
};
static_assert(sizeof(CsmTerrainConstants) == 320, "CsmTerrainConstants exact size check");
static_assert(sizeof(CsmTerrainConstants) % 16 == 0, "CsmTerrainConstants must be 16-byte aligned");
static_assert(offsetof(CsmTerrainConstants, cascadeSplits) == 192, "CsmTerrainConstants::cascadeSplits offset");
static_assert(offsetof(CsmTerrainConstants, cascadeTexelSizes) == 208, "CsmTerrainConstants::cascadeTexelSizes offset");
static_assert(offsetof(CsmTerrainConstants, shadowParams) == 224, "CsmTerrainConstants::shadowParams offset");
static_assert(offsetof(CsmTerrainConstants, csmFlags) == 304, "CsmTerrainConstants::csmFlags offset");

struct alignas(16) ShadowPassConstants {
    D3DMATRIX worldLightViewProj; // 64 bytes: world * cascade.lightViewProj
    float alphaParams[4];         // 16 bytes: x = alphaTestEnable, y = alphaFunc, z = alphaRef (0..255), w = hasTex0
    uint32_t stage0Alpha[4];      // 16 bytes: x = alphaOp, y = alphaArg1, z = alphaArg2, w = texCoordIndex
    float textureFactor[4];       // 16 bytes: unpacked D3DRENDERSTATE_TEXTUREFACTOR RGBA
};
static_assert(sizeof(ShadowPassConstants) == 112, "ShadowPassConstants exact size check");
static_assert(sizeof(ShadowPassConstants) % 16 == 0, "ShadowPassConstants must be 16-byte aligned");

// Stage 6/7 Clean-Room PBR Material Constant Buffer (register b4, used strictly by PbrPSMain)
inline constexpr uint32_t kPbrFlagHasNormal       = 1u << 0;
inline constexpr uint32_t kPbrFlagHasOrm          = 1u << 1;
inline constexpr uint32_t kPbrFlagHasEmissive     = 1u << 2;
inline constexpr uint32_t kPbrFlagFlipNormalY     = 1u << 3;
inline constexpr uint32_t kPbrFlagBc5Normal       = 1u << 4;
inline constexpr uint32_t kPbrFlagHasVertexNormal = 1u << 5;
inline constexpr uint32_t kPbrFlagWindowParallax  = 1u << 6;

struct alignas(16) PbrMaterialConstants {
    float sunDiffuse[4];   // rgb = live directional sun diffuse (sRGB), w = 1 if active else 0
    float sunAmbient[4];   // rgb = live global + directional ambient (sRGB), w = iblStrength
    float matParams[4];    // x = normalStrength, y = roughScale, z = metalScale, w = aoStrength
    float matTint[4];      // rgb = material diffuse tint, w = emissiveIntensity
    uint32_t pbrFlags[4];  // x = kPbrFlag* mask, y/z/w = reserved
    float windowParams[4]; // x = windowDepth, y = windowRoomSize, z = windowGlassRough, w = windowNightGlow
};
static_assert(sizeof(PbrMaterialConstants) == 96, "PbrMaterialConstants exact size check");
static_assert(sizeof(PbrMaterialConstants) % 16 == 0, "PbrMaterialConstants must be 16-byte aligned");
static_assert(offsetof(PbrMaterialConstants, windowParams) == 80, "PbrMaterialConstants::windowParams offset");

// ---------------------------------------------------------------------------
// Stage 7 GPU-Instanced Mesh & 3D Foliage Layouts (Slots 0/1, b0/b1/b2/b3/b4)
// ---------------------------------------------------------------------------

struct InstancedMeshInstance {
    D3DMATRIX worldMatrix;  // 64 bytes: row-vector local (.glb m) -> world
    float fowFadeParams[4]; // 16 bytes: rgb = FoW RGB tint, a = far-distance fade alpha
};
static_assert(sizeof(InstancedMeshInstance) == 80, "InstancedMeshInstance must be 80 bytes");
static_assert(std::is_trivially_copyable_v<InstancedMeshInstance>, "InstancedMeshInstance must be POD");
static_assert(std::is_standard_layout_v<InstancedMeshInstance>, "InstancedMeshInstance must have standard layout");

inline constexpr D3D11_INPUT_ELEMENT_DESC kInstancedMeshInputElements[] = {
    // Vertex Slot 0: InstancedMeshVertex (48 bytes)
    {"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT,    0,  0u, D3D11_INPUT_PER_VERTEX_DATA,   0u},
    {"NORMAL",   0, DXGI_FORMAT_R32G32B32_FLOAT,    0, 12u, D3D11_INPUT_PER_VERTEX_DATA,   0u},
    {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT,       0, 24u, D3D11_INPUT_PER_VERTEX_DATA,   0u},
    {"COLOR",    0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 32u, D3D11_INPUT_PER_VERTEX_DATA,   0u},
    // Vertex Slot 1: InstancedMeshInstance (80 bytes, step rate 1)
    {"TEXCOORD", 1, DXGI_FORMAT_R32G32B32A32_FLOAT, 1,  0u, D3D11_INPUT_PER_INSTANCE_DATA, 1u},
    {"TEXCOORD", 2, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, 16u, D3D11_INPUT_PER_INSTANCE_DATA, 1u},
    {"TEXCOORD", 3, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, 32u, D3D11_INPUT_PER_INSTANCE_DATA, 1u},
    {"TEXCOORD", 4, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, 48u, D3D11_INPUT_PER_INSTANCE_DATA, 1u},
    {"TEXCOORD", 5, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, 64u, D3D11_INPUT_PER_INSTANCE_DATA, 1u},
};
inline constexpr UINT kInstancedMeshInputElementCount =
    static_cast<UINT>(sizeof(kInstancedMeshInputElements) / sizeof(kInstancedMeshInputElements[0]));

inline constexpr uint32_t kInstFrameFlagCsmActive     = 1u << 0;
inline constexpr uint32_t kInstFrameFlagDynamicLights = 1u << 1;
inline constexpr uint32_t kInstFrameFlagFogEnable     = 1u << 2;
inline constexpr uint32_t kInstFrameFlagRangeFog      = 1u << 3;
inline constexpr uint32_t kInstFrameFlagBushBend      = 1u << 4;

struct alignas(16) InstMeshFrameConstants {
    D3DMATRIX viewProj;      //  64 bytes: row-vector world -> clip
    D3DMATRIX view;          //  64 bytes: row-vector world -> view
    float cameraPosTime[4];  //  16 bytes: xyz = camera world pos, w = simTimeSec
    float sunDir[4];         //  16 bytes: xyz = normalized sun travel dir, w = 0
    float sunDiffuse[4];     //  16 bytes: rgb = sun diffuse (sRGB), w = 1 if active else 0
    float sunAmbient[4];     //  16 bytes: rgb = global + sun ambient (sRGB), w = iblStrength
    float fogColorParams[4]; //  16 bytes: rgb = fog color (sRGB), w = fogDensity
    float fogRange[4];       //  16 bytes: x = fogStart, y = fogEnd, z/w = reserved
    float swayParams[4];     //  16 bytes: x = swayAmplitude, y = leafFlutter, z = windScale, w = bushBend (0/1)
    uint32_t flags[4];       //  16 bytes: x = kInstFrameFlag* mask, y = fogMode, z/w = reserved
};
static_assert(sizeof(InstMeshFrameConstants) == 256, "InstMeshFrameConstants exact size check");
static_assert(sizeof(InstMeshFrameConstants) % 16 == 0, "InstMeshFrameConstants must be 16-byte aligned");

inline constexpr uint32_t kInstMatFlagHasAlbedo   = 1u << 0;
inline constexpr uint32_t kInstMatFlagHasNormal   = 1u << 1;
inline constexpr uint32_t kInstMatFlagHasOrm      = 1u << 2;
inline constexpr uint32_t kInstMatFlagBc5Normal   = 1u << 3;
inline constexpr uint32_t kInstMatFlagFoliage     = 1u << 4;
inline constexpr uint32_t kInstMatFlagAlphaCutout = 1u << 5;

struct alignas(16) InstMeshMatConstants {
    float matParams[4];     // 16 bytes: x = normalStrength, y = roughScale, z = metalScale, w = aoStrength
    float foliageParams[4]; // 16 bytes: x = sssStrength, y = snowAmount, z = alphaCutoutRef, w = reserved
    uint32_t matFlags[4];   // 16 bytes: x = kInstMatFlag* mask, y/z/w = reserved
};
static_assert(sizeof(InstMeshMatConstants) == 48, "InstMeshMatConstants exact size check");
static_assert(sizeof(InstMeshMatConstants) % 16 == 0, "InstMeshMatConstants must be 16-byte aligned");

struct alignas(16) InstMeshCsmConstants {
    D3DMATRIX lightViewProj; // 64 bytes: cascade world -> light clip
    float cameraPosTime[4];  // 16 bytes: xyz = camera world pos, w = simTimeSec
    float swayParams[4];     // 16 bytes: x = swayAmplitude, y = leafFlutter, z = windScale, w = bushBend (0/1)
    uint32_t csmFlags[4];    // 16 bytes: x = kInstFrameFlagBushBend mask, y/z/w = reserved
};
static_assert(sizeof(InstMeshCsmConstants) == 112, "InstMeshCsmConstants exact size check");
static_assert(sizeof(InstMeshCsmConstants) % 16 == 0, "InstMeshCsmConstants must be 16-byte aligned");

// ---------------------------------------------------------------------------
// Stage 8 GPU-Skinned PBR Character Layouts (Slot 0, b0/b1/b2/b3/b4/b5)
// ---------------------------------------------------------------------------

inline constexpr D3D11_INPUT_ELEMENT_DESC kSkinnedCharInputElements[] = {
    {"POSITION",     0, DXGI_FORMAT_R32G32B32_FLOAT,    0, static_cast<UINT>(offsetof(BwSkinnedVertex, pos)),     D3D11_INPUT_PER_VERTEX_DATA, 0u},
    {"NORMAL",       0, DXGI_FORMAT_R32G32B32_FLOAT,    0, static_cast<UINT>(offsetof(BwSkinnedVertex, normal)),  D3D11_INPUT_PER_VERTEX_DATA, 0u},
    {"TANGENT",      0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, static_cast<UINT>(offsetof(BwSkinnedVertex, tangent)), D3D11_INPUT_PER_VERTEX_DATA, 0u},
    {"TEXCOORD",     0, DXGI_FORMAT_R32G32_FLOAT,       0, static_cast<UINT>(offsetof(BwSkinnedVertex, uv)),      D3D11_INPUT_PER_VERTEX_DATA, 0u},
    {"BLENDINDICES", 0, DXGI_FORMAT_R8G8B8A8_UINT,      0, static_cast<UINT>(offsetof(BwSkinnedVertex, joints)),  D3D11_INPUT_PER_VERTEX_DATA, 0u},
    {"BLENDWEIGHT",  0, DXGI_FORMAT_R8G8B8A8_UNORM,     0, static_cast<UINT>(offsetof(BwSkinnedVertex, weights)), D3D11_INPUT_PER_VERTEX_DATA, 0u},
};
inline constexpr UINT kSkinnedCharInputElementCount =
    static_cast<UINT>(sizeof(kSkinnedCharInputElements) / sizeof(kSkinnedCharInputElements[0]));

inline constexpr uint32_t kSkinnedFrameFlagCsmActive     = 1u << 0;
inline constexpr uint32_t kSkinnedFrameFlagDynamicLights = 1u << 1;
inline constexpr uint32_t kSkinnedFrameFlagFogEnable     = 1u << 2;
inline constexpr uint32_t kSkinnedFrameFlagRangeFog      = 1u << 3;

struct alignas(16) SkinnedCharFrameConstants {
    D3DMATRIX viewProj;      // 64 bytes: row-vector world -> clip
    D3DMATRIX view;          // 64 bytes: row-vector world -> view
    float cameraPos[4];      // 16 bytes: xyz = camera world pos, w = reserved
    float sunDir[4];         // 16 bytes: xyz = normalized sun travel dir, w = reserved
    float sunDiffuse[4];     // 16 bytes: rgb = sun diffuse (sRGB), w = 1 if active else 0
    float sunAmbient[4];     // 16 bytes: rgb = global + sun ambient (sRGB), w = iblStrength
    float fogColorParams[4]; // 16 bytes: rgb = fog color (sRGB), w = fogDensity
    float fogRange[4];       // 16 bytes: x = fogStart, y = fogEnd, z/w = reserved
    uint32_t flags[4];       // 16 bytes: x = kSkinnedFrameFlag* mask, y = fogMode, z/w = reserved
};
static_assert(sizeof(SkinnedCharFrameConstants) == 240, "SkinnedCharFrameConstants exact size check");
static_assert(sizeof(SkinnedCharFrameConstants) % 16 == 0, "SkinnedCharFrameConstants must be 16-byte aligned");

struct alignas(16) SkinnedCharShadowConstants {
    D3DMATRIX lightViewProj; // 64 bytes: cascade world -> light clip
};
static_assert(sizeof(SkinnedCharShadowConstants) == 64, "SkinnedCharShadowConstants exact size check");
static_assert(sizeof(SkinnedCharShadowConstants) % 16 == 0, "SkinnedCharShadowConstants must be 16-byte aligned");

struct alignas(16) SkinnedCharBonePaletteConstants {
    D3DMATRIX bones[kBwCharMaxBones]; // 4096 bytes: row-major skinning matrices
};
static_assert(sizeof(SkinnedCharBonePaletteConstants) == 4096, "SkinnedCharBonePaletteConstants exact size check");
static_assert(sizeof(SkinnedCharBonePaletteConstants) % 16 == 0, "SkinnedCharBonePaletteConstants must be 16-byte aligned");

struct alignas(16) SkinnedCharObjectConstants {
    D3DMATRIX world;             // 64 bytes: row-vector model (with rig scale) -> world
    D3DMATRIX worldInvTranspose; // 64 bytes: inverse-transpose upper 3x3 for world normals
    float tintFade[4];           // 16 bytes: rgb = tintRgb (sRGB [0..1]), a = fadeAlpha [0..1]
    float fowParams[4];          // 16 bytes: rgb = FoW modulation [0..1], a = worldDetSign (+1 or -1)
};
static_assert(sizeof(SkinnedCharObjectConstants) == 160, "SkinnedCharObjectConstants exact size check");
static_assert(sizeof(SkinnedCharObjectConstants) % 16 == 0, "SkinnedCharObjectConstants must be 16-byte aligned");

inline constexpr uint32_t kSkinnedMatFlagHasAlbedo = 1u << 0;
inline constexpr uint32_t kSkinnedMatFlagHasNormal = 1u << 1;
inline constexpr uint32_t kSkinnedMatFlagHasOrm    = 1u << 2;
inline constexpr uint32_t kSkinnedMatFlagBc5Normal = 1u << 3;

struct alignas(16) SkinnedCharMatConstants {
    float matParams[4];  // 16 bytes: x = normalStrength, y = roughnessScale, z = metallicScale, w = aoStrength
    float matExtra[4];   // 16 bytes: x = emissiveScale, y = defaultRoughness, z = defaultMetallic, w = reserved
    uint32_t matFlags[4];// 16 bytes: x = kSkinnedMatFlag* mask, y/z/w = reserved
};
static_assert(sizeof(SkinnedCharMatConstants) == 48, "SkinnedCharMatConstants exact size check");
static_assert(sizeof(SkinnedCharMatConstants) % 16 == 0, "SkinnedCharMatConstants must be 16-byte aligned");

// ---------------------------------------------------------------------------
// D3DCOLOR Unpacking, Normal-Matrix & FVF Normalization Helpers
// ---------------------------------------------------------------------------

// Unpacks Direct3D 7 D3DCOLOR (0xAARRGGBB, stored as BGRA bytes on x86) into RGBA float4.
inline void UnpackD3DColorRgba(DWORD argb, float outRgba[4]) noexcept {
    outRgba[0] = static_cast<float>((argb >> 16) & 0xFFu) / 255.0f;
    outRgba[1] = static_cast<float>((argb >> 8) & 0xFFu) / 255.0f;
    outRgba[2] = static_cast<float>(argb & 0xFFu) / 255.0f;
    outRgba[3] = static_cast<float>((argb >> 24) & 0xFFu) / 255.0f;
}

// Computes the inverse-transpose of the upper 3x3 of a row-vector world matrix so
// mul(float4(normal, 0), worldInvTranspose) transforms normals accurately even under
// non-uniform scale. Falls back to the upper 3x3 of world if singular.
inline D3DMATRIX ComputeWorldInverseTranspose(const D3DMATRIX& w) noexcept {
    const float a00 = w.m[0][0], a01 = w.m[0][1], a02 = w.m[0][2];
    const float a10 = w.m[1][0], a11 = w.m[1][1], a12 = w.m[1][2];
    const float a20 = w.m[2][0], a21 = w.m[2][1], a22 = w.m[2][2];

    const float c00 =  (a11 * a22 - a12 * a21);
    const float c01 = -(a10 * a22 - a12 * a20);
    const float c02 =  (a10 * a21 - a11 * a20);

    const float c10 = -(a01 * a22 - a02 * a21);
    const float c11 =  (a00 * a22 - a02 * a20);
    const float c12 = -(a00 * a21 - a01 * a20);

    const float c20 =  (a01 * a12 - a02 * a11);
    const float c21 = -(a00 * a12 - a02 * a10);
    const float c22 =  (a00 * a11 - a01 * a10);

    const float det = a00 * c00 + a01 * c01 + a02 * c02;
    D3DMATRIX out = MakeIdentityD3DMatrix();
    if (std::fabs(det) > 1.0e-12f) {
        const float invDet = 1.0f / det;
        // Inverse-transpose of M has entry (r, c) = cofactor(r, c) / det.
        out.m[0][0] = c00 * invDet; out.m[0][1] = c01 * invDet; out.m[0][2] = c02 * invDet;
        out.m[1][0] = c10 * invDet; out.m[1][1] = c11 * invDet; out.m[1][2] = c12 * invDet;
        out.m[2][0] = c20 * invDet; out.m[2][1] = c21 * invDet; out.m[2][2] = c22 * invDet;
    } else {
        out.m[0][0] = a00; out.m[0][1] = a01; out.m[0][2] = a02;
        out.m[1][0] = a10; out.m[1][1] = a11; out.m[1][2] = a12;
        out.m[2][0] = a20; out.m[2][1] = a21; out.m[2][2] = a22;
    }
    return out;
}

// Normalizes raw Direct3D 7 vertices of any valid FVF (including all 11 observed FVFs:
// 002, 042, 044, 052, 084, 112, 142, 144, 1C4, 252, 2C4) into NormalizedFfpVertex[].
// For transformed XYZRHW vertices, converts screen-space (sx, sy, sz, rhw) into
// perspective-correct clip coordinates (ndcX*w, ndcY*w, ndcZ*w, w) with D3D7
// half-pixel offset awareness (default +0.5f aligns D3D7 integer pixel centers to D3D11).
inline bool NormalizeFfpVertices(
    DWORD fvf,
    const void* srcVertices,
    uint32_t vertexCount,
    const D3DVIEWPORT7& viewport,
    std::vector<NormalizedFfpVertex>& outVertices,
    float halfPixelOffset = 0.5f
) {
    const FvfLayout layout = DescribeFvf(fvf);
    if (!layout.valid) {
        return false;
    }
    if (vertexCount == 0u) {
        outVertices.clear();
        return true;
    }
    if (!srcVertices) {
        return false;
    }

    const float vpX = static_cast<float>(viewport.dwX);
    const float vpY = static_cast<float>(viewport.dwY);
    const float vpW = (viewport.dwWidth > 0u) ? static_cast<float>(viewport.dwWidth) : 1.0f;
    const float vpH = (viewport.dwHeight > 0u) ? static_cast<float>(viewport.dwHeight) : 1.0f;
    const float zSpan = viewport.dvMaxZ - viewport.dvMinZ;
    const bool hasZSpan = (std::fabs(zSpan) > 1.0e-7f);

    outVertices.resize(vertexCount);
    const auto* srcBytes = static_cast<const uint8_t*>(srcVertices);

    for (uint32_t i = 0u; i < vertexCount; ++i) {
        const uint8_t* sv = srcBytes + static_cast<size_t>(i) * layout.stride;
        NormalizedFfpVertex& dv = outVertices[i];

        if (layout.isTransformed) {
            float sx = 0.0f, sy = 0.0f, sz = 0.0f, rhw = 1.0f;
            std::memcpy(&sx, sv + layout.positionOffset + 0u, sizeof(float));
            std::memcpy(&sy, sv + layout.positionOffset + 4u, sizeof(float));
            std::memcpy(&sz, sv + layout.positionOffset + 8u, sizeof(float));
            std::memcpy(&rhw, sv + layout.positionOffset + 12u, sizeof(float));

            const float w = (std::isfinite(rhw) && rhw > 1.0e-7f) ? (1.0f / rhw) : 1.0f;
            const float ndcX = ((sx - vpX + halfPixelOffset) / vpW) * 2.0f - 1.0f;
            const float ndcY = 1.0f - ((sy - vpY + halfPixelOffset) / vpH) * 2.0f;
            const float ndcZ = hasZSpan ? ((sz - viewport.dvMinZ) / zSpan) : sz;

            dv.pos[0] = ndcX * w;
            dv.pos[1] = ndcY * w;
            dv.pos[2] = ndcZ * w;
            dv.pos[3] = w;

            dv.worldPos[0] = sx;
            dv.worldPos[1] = sy;
            dv.worldPos[2] = sz;
            dv.worldNormal[0] = 0.0f;
            dv.worldNormal[1] = 0.0f;
            dv.worldNormal[2] = 0.0f;
        } else {
            float x = 0.0f, y = 0.0f, z = 0.0f;
            std::memcpy(&x, sv + layout.positionOffset + 0u, sizeof(float));
            std::memcpy(&y, sv + layout.positionOffset + 4u, sizeof(float));
            std::memcpy(&z, sv + layout.positionOffset + 8u, sizeof(float));

            dv.pos[0] = x;
            dv.pos[1] = y;
            dv.pos[2] = z;
            dv.pos[3] = 1.0f;

            dv.worldPos[0] = x;
            dv.worldPos[1] = y;
            dv.worldPos[2] = z;

            if (layout.hasNormal) {
                std::memcpy(&dv.worldNormal[0], sv + layout.normalOffset + 0u, sizeof(float));
                std::memcpy(&dv.worldNormal[1], sv + layout.normalOffset + 4u, sizeof(float));
                std::memcpy(&dv.worldNormal[2], sv + layout.normalOffset + 8u, sizeof(float));
            } else {
                dv.worldNormal[0] = 0.0f;
                dv.worldNormal[1] = 0.0f;
                dv.worldNormal[2] = 0.0f;
            }
        }

        if (layout.hasDiffuse) {
            DWORD col = 0xFFFFFFFFu;
            std::memcpy(&col, sv + layout.diffuseOffset, sizeof(DWORD));
            UnpackD3DColorRgba(col, dv.diffuse);
        } else {
            dv.diffuse[0] = 1.0f;
            dv.diffuse[1] = 1.0f;
            dv.diffuse[2] = 1.0f;
            dv.diffuse[3] = 1.0f;
        }

        if (layout.hasSpecular) {
            DWORD spec = 0xFF000000u;
            std::memcpy(&spec, sv + layout.specularOffset, sizeof(DWORD));
            UnpackD3DColorRgba(spec, dv.specular);
        } else {
            dv.specular[0] = 0.0f;
            dv.specular[1] = 0.0f;
            dv.specular[2] = 0.0f;
            dv.specular[3] = 1.0f;
        }

        if (layout.texCoordCount >= 1u) {
            float u = 0.0f, v = 0.0f;
            std::memcpy(&u, sv + layout.texCoordOffset[0] + 0u, sizeof(float));
            if (layout.texCoordFloats[0] >= 2u) {
                std::memcpy(&v, sv + layout.texCoordOffset[0] + 4u, sizeof(float));
            }
            dv.uv0[0] = u;
            dv.uv0[1] = v;
        } else {
            dv.uv0[0] = 0.0f;
            dv.uv0[1] = 0.0f;
        }

        if (layout.texCoordCount >= 2u) {
            float u = 0.0f, v = 0.0f;
            std::memcpy(&u, sv + layout.texCoordOffset[1] + 0u, sizeof(float));
            if (layout.texCoordFloats[1] >= 2u) {
                std::memcpy(&v, sv + layout.texCoordOffset[1] + 4u, sizeof(float));
            }
            dv.uv1[0] = u;
            dv.uv1[1] = v;
        } else {
            dv.uv1[0] = 0.0f;
            dv.uv1[1] = 0.0f;
        }
    }

    return true;
}

// Populates FfpVsConstants and FfpPsConstants from live FfpState + active FVF.
inline void PopulateFfpConstants(
    const FfpState& state,
    DWORD fvf,
    bool hasBoundTex0,
    bool hasBoundTex1,
    FfpVsConstants& outVs,
    FfpPsConstants& outPs
) noexcept {
    std::memset(&outVs, 0, sizeof(outVs));
    std::memset(&outPs, 0, sizeof(outPs));

    const FvfLayout layout = DescribeFvf(fvf);

    outVs.world = state.world;
    outVs.view = state.view;
    outVs.proj = state.projection;
    outVs.worldInvTranspose = ComputeWorldInverseTranspose(state.world);

    outVs.matDiffuse[0] = state.material.diffuse.r;
    outVs.matDiffuse[1] = state.material.diffuse.g;
    outVs.matDiffuse[2] = state.material.diffuse.b;
    outVs.matDiffuse[3] = state.material.diffuse.a;

    outVs.matAmbient[0] = state.material.ambient.r;
    outVs.matAmbient[1] = state.material.ambient.g;
    outVs.matAmbient[2] = state.material.ambient.b;
    outVs.matAmbient[3] = state.material.ambient.a;

    outVs.matEmissive[0] = state.material.emissive.r;
    outVs.matEmissive[1] = state.material.emissive.g;
    outVs.matEmissive[2] = state.material.emissive.b;
    outVs.matEmissive[3] = state.material.emissive.a;

    outVs.matSpecular[0] = state.material.specular.r;
    outVs.matSpecular[1] = state.material.specular.g;
    outVs.matSpecular[2] = state.material.specular.b;
    outVs.matSpecular[3] = state.material.power;

    UnpackD3DColorRgba(state.renderStates[kD3DRENDERSTATE_AMBIENT], outVs.globalAmbient);

    const float fogStart = DwordBitsToFloat(state.renderStates[kD3DRENDERSTATE_FOGSTART]);
    const float fogEnd = DwordBitsToFloat(state.renderStates[kD3DRENDERSTATE_FOGEND]);
    const float fogDensity = DwordBitsToFloat(state.renderStates[kD3DRENDERSTATE_FOGDENSITY]);
    outVs.fogParams[0] = fogStart;
    outVs.fogParams[1] = fogEnd;
    outVs.fogParams[2] = fogDensity;
    outVs.fogParams[3] = 0.0f;

    uint32_t flags = 0u;
    if (layout.isTransformed)                                               flags |= kVsFlagTransformed;
    if (state.renderStates[kD3DRENDERSTATE_LIGHTING] != 0u)                 flags |= kVsFlagLighting;
    if (layout.hasNormal)                                                   flags |= kVsFlagHasNormal;
    if (layout.hasDiffuse)                                                  flags |= kVsFlagHasDiffuse;
    if (state.renderStates[kD3DRENDERSTATE_COLORVERTEX] != 0u)              flags |= kVsFlagColorVertex;
    if (state.renderStates[kD3DRENDERSTATE_NORMALIZENORMALS] != 0u)         flags |= kVsFlagNormalizeNormals;
    if (state.renderStates[kD3DRENDERSTATE_FOGENABLE] != 0u)                flags |= kVsFlagFogEnable;
    if (state.renderStates[kD3DRENDERSTATE_RANGEFOGENABLE] != 0u)           flags |= kVsFlagRangeFog;
    if (layout.hasSpecular)                                                 flags |= kVsFlagHasSpecular;

    const uint32_t fogVertexMode = state.renderStates[kD3DRENDERSTATE_FOGVERTEXMODE];
    const uint32_t diffSrc = state.renderStates[kD3DRENDERSTATE_DIFFUSEMATERIALSOURCE] & 0x3u;
    const uint32_t ambSrc  = state.renderStates[kD3DRENDERSTATE_AMBIENTMATERIALSOURCE] & 0x3u;
    const uint32_t emisSrc = state.renderStates[kD3DRENDERSTATE_EMISSIVEMATERIALSOURCE] & 0x3u;
    const uint32_t specSrc = state.renderStates[kD3DRENDERSTATE_SPECULARMATERIALSOURCE] & 0x3u;

    uint32_t activeLights = 0u;
    for (uint32_t i = 0u; i < kMaxLights; ++i) {
        const uint8_t bit = static_cast<uint8_t>(1u << i);
        if ((state.lightEnabledMask & bit) == 0u || (state.lightSetMask & bit) == 0u) {
            continue;
        }
        const D3DLIGHT7& src = state.lights[i];
        FfpLightGpu& dst = outVs.lights[activeLights++];

        dst.diffuse[0] = src.dcvDiffuse.r;
        dst.diffuse[1] = src.dcvDiffuse.g;
        dst.diffuse[2] = src.dcvDiffuse.b;
        dst.diffuse[3] = static_cast<float>(src.dltType);

        dst.ambient[0] = src.dcvAmbient.r;
        dst.ambient[1] = src.dcvAmbient.g;
        dst.ambient[2] = src.dcvAmbient.b;
        dst.ambient[3] = src.dvRange;

        dst.position[0] = src.dvPosition.x;
        dst.position[1] = src.dvPosition.y;
        dst.position[2] = src.dvPosition.z;
        dst.position[3] = src.dvAttenuation0;

        float dx = src.dvDirection.x;
        float dy = src.dvDirection.y;
        float dz = src.dvDirection.z;
        const float lenSq = dx * dx + dy * dy + dz * dz;
        if (lenSq > 1.0e-12f) {
            const float invLen = 1.0f / std::sqrt(lenSq);
            dx *= invLen;
            dy *= invLen;
            dz *= invLen;
        }
        dst.direction[0] = dx;
        dst.direction[1] = dy;
        dst.direction[2] = dz;
        dst.direction[3] = src.dvAttenuation1;

        dst.extra[0] = src.dvAttenuation2;
        dst.extra[1] = std::cos(src.dvTheta * 0.5f);
        dst.extra[2] = std::cos(src.dvPhi * 0.5f);
        dst.extra[3] = src.dvFalloff;
    }

    outVs.vsFlags[0] = flags;
    outVs.vsFlags[1] = fogVertexMode;
    outVs.vsFlags[2] = activeLights;
    outVs.vsFlags[3] = diffSrc | (ambSrc << 2u) | (emisSrc << 4u) | (specSrc << 6u);

    // Pixel shader constants.
    UnpackD3DColorRgba(state.renderStates[kD3DRENDERSTATE_TEXTUREFACTOR], outPs.textureFactor);
    UnpackD3DColorRgba(state.renderStates[kD3DRENDERSTATE_FOGCOLOR], outPs.fogColor);

    outPs.fogParams[0] = fogStart;
    outPs.fogParams[1] = fogEnd;
    outPs.fogParams[2] = fogDensity;
    outPs.fogParams[3] = static_cast<float>(state.renderStates[kD3DRENDERSTATE_ALPHAREF] & 0xFFu);

    const TextureStageState& s0 = state.stages[0];
    const TextureStageState& s1 = state.stages[1];

    outPs.stage0[0] = s0.colorOp;
    outPs.stage0[1] = s0.colorArg1;
    outPs.stage0[2] = s0.colorArg2;
    outPs.stage0[3] = s0.texCoordIndex & 0x7u;

    outPs.stage0Alpha[0] = s0.alphaOp;
    outPs.stage0Alpha[1] = s0.alphaArg1;
    outPs.stage0Alpha[2] = s0.alphaArg2;
    outPs.stage0Alpha[3] = hasBoundTex0 ? 1u : 0u;

    outPs.stage1[0] = s1.colorOp;
    outPs.stage1[1] = s1.colorArg1;
    outPs.stage1[2] = s1.colorArg2;
    outPs.stage1[3] = s1.texCoordIndex & 0x7u;

    outPs.stage1Alpha[0] = s1.alphaOp;
    outPs.stage1Alpha[1] = s1.alphaArg1;
    outPs.stage1Alpha[2] = s1.alphaArg2;
    outPs.stage1Alpha[3] = hasBoundTex1 ? 1u : 0u;

    outPs.psFlags[0] = (state.renderStates[kD3DRENDERSTATE_ALPHATESTENABLE] != 0u) ? 1u : 0u;
    outPs.psFlags[1] = state.renderStates[kD3DRENDERSTATE_ALPHAFUNC];
    outPs.psFlags[2] = (state.renderStates[kD3DRENDERSTATE_FOGENABLE] != 0u) ? 1u : 0u;
    outPs.psFlags[3] = state.renderStates[kD3DRENDERSTATE_FOGTABLEMODE];

    outPs.psExtra[0] = (state.renderStates[kD3DRENDERSTATE_SPECULARENABLE] != 0u) ? 1u : 0u;
    outPs.psExtra[1] = (fogVertexMode != kD3DFOG_NONE || (layout.isTransformed && layout.hasSpecular)) ? 1u : 0u;
    outPs.psExtra[2] = 0u;
    outPs.psExtra[3] = 0u;
}

// Populates CsmTerrainConstants (b2) from a computed CsmFrameData, TerrainConfig, and per-draw flags.
inline void PopulateCsmTerrainConstants(
    const CsmFrameData* csm,
    bool csmActiveForDraw,
    bool isTerrainDraw,
    bool isTransformed2D,
    bool hasNormal,
    CsmTerrainConstants& outCb,
    const TerrainConfig* terrainCfg = nullptr,
    const float* fallbackCameraWorldPos = nullptr,
    const float* fallbackSunDirWorld = nullptr,
    bool dynamicLightsEligible = false
) noexcept {
    std::memset(&outCb, 0, sizeof(outCb));
    uint32_t flags = 0u;
    if (isTerrainDraw)   flags |= kCsmFlagIsTerrainDraw;
    if (isTransformed2D) flags |= kCsmFlagIsTransformed2D;
    if (dynamicLightsEligible && !isTransformed2D) flags |= kCsmFlagDynamicLightsEligible;

    if (csm != nullptr && csm->valid) {
        for (uint32_t c = 0u; c < kCsmCascadeCount; ++c) {
            outCb.lightViewProj[c] = csm->cascades[c].lightViewProj;
        }

        const float invRes = (csm->resolution > 0u)
            ? (1.0f / static_cast<float>(csm->resolution))
            : (1.0f / 4096.0f);

        outCb.cascadeSplits[0] = csm->splitDistances[0];
        outCb.cascadeSplits[1] = csm->splitDistances[1];
        outCb.cascadeSplits[2] = csm->splitDistances[2];
        outCb.cascadeSplits[3] = std::max(csm->splitDistances[1], csm->splitDistances[2] * 0.88f);

        outCb.cascadeTexelSizes[0] = csm->cascades[0].worldUnitsPerTexel;
        outCb.cascadeTexelSizes[1] = csm->cascades[1].worldUnitsPerTexel;
        outCb.cascadeTexelSizes[2] = csm->cascades[2].worldUnitsPerTexel;
        outCb.cascadeTexelSizes[3] = invRes;

        outCb.shadowParams[0] = csm->strength;
        outCb.shadowParams[1] = csm->softness;
        outCb.shadowParams[2] = 1.5f;
        outCb.shadowParams[3] = invRes;

        outCb.sunDirWorld[0] = csm->sunDirection[0];
        outCb.sunDirWorld[1] = csm->sunDirection[1];
        outCb.sunDirWorld[2] = csm->sunDirection[2];
        outCb.sunDirWorld[3] = 0.0f;

        outCb.cameraWorldPos[0] = csm->cameraWorldPos[0];
        outCb.cameraWorldPos[1] = csm->cameraWorldPos[1];
        outCb.cameraWorldPos[2] = csm->cameraWorldPos[2];
        outCb.cameraWorldPos[3] = 0.0f;

        if (csmActiveForDraw && !isTransformed2D) {
            flags |= kCsmFlagActive;
        }
    } else {
        if (fallbackCameraWorldPos != nullptr &&
            std::isfinite(fallbackCameraWorldPos[0]) &&
            std::isfinite(fallbackCameraWorldPos[1]) &&
            std::isfinite(fallbackCameraWorldPos[2])) {
            outCb.cameraWorldPos[0] = fallbackCameraWorldPos[0];
            outCb.cameraWorldPos[1] = fallbackCameraWorldPos[1];
            outCb.cameraWorldPos[2] = fallbackCameraWorldPos[2];
            outCb.cameraWorldPos[3] = 0.0f;
        }

        if (fallbackSunDirWorld != nullptr) {
            const float sx = fallbackSunDirWorld[0];
            const float sy = fallbackSunDirWorld[1];
            const float sz = fallbackSunDirWorld[2];
            const float lenSq = sx * sx + sy * sy + sz * sz;
            if (std::isfinite(lenSq) && lenSq > 1.0e-12f) {
                const float invLen = 1.0f / std::sqrt(lenSq);
                outCb.sunDirWorld[0] = sx * invLen;
                outCb.sunDirWorld[1] = sy * invLen;
                outCb.sunDirWorld[2] = sz * invLen;
                outCb.sunDirWorld[3] = 0.0f;
            }
        }
    }

    if (terrainCfg != nullptr) {
        const float detailStr = std::isfinite(terrainCfg->microDetailStrength)
            ? std::clamp(terrainCfg->microDetailStrength, 0.0f, 1.0f)
            : 0.22f;
        const float normalStr = std::isfinite(terrainCfg->microNormalStrength)
            ? std::clamp(terrainCfg->microNormalStrength, 0.0f, 1.0f)
            : 0.18f;
        const float scale = std::isfinite(terrainCfg->microDetailScale)
            ? std::clamp(terrainCfg->microDetailScale, 0.1f, 16.0f)
            : 1.6f;
        const float fadeStart = std::isfinite(terrainCfg->microDetailFadeStart)
            ? std::max(0.0f, terrainCfg->microDetailFadeStart)
            : 35.0f;
        const float fadeEnd = std::isfinite(terrainCfg->microDetailFadeEnd)
            ? std::max(fadeStart, terrainCfg->microDetailFadeEnd)
            : 95.0f;

        outCb.terrainParams[0] = detailStr;
        outCb.terrainParams[1] = normalStr;
        outCb.terrainParams[2] = scale;
        outCb.terrainParams[3] = 0.0f;

        outCb.terrainFadeParams[0] = fadeStart;
        outCb.terrainFadeParams[1] = fadeEnd;
        outCb.terrainFadeParams[2] = 0.0f;
        outCb.terrainFadeParams[3] = 0.0f;

        if (terrainCfg->microDetail &&
            isTerrainDraw &&
            !isTransformed2D &&
            (detailStr > 0.0f || normalStr > 0.0f)) {
            flags |= kCsmFlagMicroDetailEnable;
        }
    }

    outCb.csmFlags[0] = flags;
    outCb.csmFlags[1] = hasNormal ? 1u : 0u;
}

// Populates ShadowPassConstants (b3) for a single caster draw in one CSM cascade.
inline void PopulateShadowPassConstants(
    const FfpState& state,
    const D3DMATRIX& lightViewProj,
    bool hasBoundTex0,
    ShadowPassConstants& outCb
) noexcept {
    std::memset(&outCb, 0, sizeof(outCb));
    outCb.worldLightViewProj = MultiplyD3DMatrix(state.world, lightViewProj);

    const bool alphaTest = (state.renderStates[kD3DRENDERSTATE_ALPHATESTENABLE] != 0u);
    outCb.alphaParams[0] = alphaTest ? 1.0f : 0.0f;
    outCb.alphaParams[1] = static_cast<float>(state.renderStates[kD3DRENDERSTATE_ALPHAFUNC]);
    outCb.alphaParams[2] = static_cast<float>(state.renderStates[kD3DRENDERSTATE_ALPHAREF] & 0xFFu);
    outCb.alphaParams[3] = hasBoundTex0 ? 1.0f : 0.0f;

    const TextureStageState& s0 = state.stages[0];
    // Per Direct3D 7 semantics, Stage 0 COLOROP == DISABLE disables Stage 0 completely
    // (both color and alpha), preventing stale Stage-0 texture sampling during alpha test.
    outCb.stage0Alpha[0] = (s0.colorOp == kD3DTOP_DISABLE) ? kD3DTOP_DISABLE : s0.alphaOp;
    outCb.stage0Alpha[1] = s0.alphaArg1;
    outCb.stage0Alpha[2] = s0.alphaArg2;
    outCb.stage0Alpha[3] = s0.texCoordIndex & 0x7u;

    UnpackD3DColorRgba(state.renderStates[kD3DRENDERSTATE_TEXTUREFACTOR], outCb.textureFactor);
}

// Deduplicates submitted lights by sourceId, prioritizes by intensity/radius/distance
// to camera focus, and populates up to 32 lights into DynamicLightsConstants (b3).
inline uint32_t SelectAndPopulateDynamicLights(
    const std::vector<BwDx7DynamicLight>& submittedLights,
    const float* cameraFocusWorldPos,
    float globalIntensity,
    bool enabled,
    DynamicLightsConstants& outCb
) noexcept {
    std::memset(&outCb, 0, sizeof(outCb));
    if (!enabled || !std::isfinite(globalIntensity) || globalIntensity <= 0.0f || submittedLights.empty()) {
        return 0u;
    }

    const float clampedGlobal = std::clamp(globalIntensity, 0.0f, 2.5f);
    const bool hasFocus =
        (cameraFocusWorldPos != nullptr) &&
        std::isfinite(cameraFocusWorldPos[0]) &&
        std::isfinite(cameraFocusWorldPos[1]) &&
        std::isfinite(cameraFocusWorldPos[2]);

    struct Candidate {
        BwDx7DynamicLight light;
        float score = 0.0f;
    };

    auto computeStrength = [](const BwDx7DynamicLight& l) noexcept -> float {
        return l.intensity * l.radius * l.radius;
    };

    std::vector<Candidate> deduped;
    deduped.reserve(std::min<size_t>(submittedLights.size(), dx7_bridge::kMaxSubmittedDynamicLights));

    for (const BwDx7DynamicLight& src : submittedLights) {
        if (src.type != dx7_bridge::kDynamicLightTypePoint &&
            src.type != dx7_bridge::kDynamicLightTypeSpot) {
            continue;
        }
        if (!std::isfinite(src.pos[0]) || !std::isfinite(src.pos[1]) || !std::isfinite(src.pos[2]) ||
            !std::isfinite(src.color[0]) || !std::isfinite(src.color[1]) || !std::isfinite(src.color[2]) ||
            !std::isfinite(src.radius) || src.radius <= 1.0e-4f ||
            !std::isfinite(src.intensity) || src.intensity <= 1.0e-4f) {
            continue;
        }

        BwDx7DynamicLight clean = src;
        clean.color[0] = std::max(0.0f, clean.color[0]);
        clean.color[1] = std::max(0.0f, clean.color[1]);
        clean.color[2] = std::max(0.0f, clean.color[2]);

        if (clean.type == dx7_bridge::kDynamicLightTypeSpot) {
            if (!std::isfinite(clean.dir[0]) || !std::isfinite(clean.dir[1]) || !std::isfinite(clean.dir[2]) ||
                !std::isfinite(clean.coneCos)) {
                continue;
            }
            const float lenSq =
                clean.dir[0] * clean.dir[0] +
                clean.dir[1] * clean.dir[1] +
                clean.dir[2] * clean.dir[2];
            if (!std::isfinite(lenSq) || lenSq <= 1.0e-8f) {
                continue;
            }
            const float invLen = 1.0f / std::sqrt(lenSq);
            clean.dir[0] *= invLen;
            clean.dir[1] *= invLen;
            clean.dir[2] *= invLen;
            clean.coneCos = std::clamp(clean.coneCos, -0.99f, 0.995f);
        }

        bool merged = false;
        if (clean.sourceId != 0u) {
            for (Candidate& existing : deduped) {
                if (existing.light.sourceId == clean.sourceId) {
                    // Merge duplicate sourceId submissions: preserve the stronger emission
                    // while retaining the max effective radius.
                    const float newStr = computeStrength(clean);
                    const float oldStr = computeStrength(existing.light);
                    const float maxRad = std::max(existing.light.radius, clean.radius);
                    if (newStr >= oldStr) {
                        existing.light = clean;
                    }
                    existing.light.radius = maxRad;
                    merged = true;
                    break;
                }
            }
        }
        if (!merged) {
            deduped.push_back(Candidate{clean, 0.0f});
        }
    }

    if (deduped.empty()) {
        return 0u;
    }

    for (Candidate& c : deduped) {
        const float str = computeStrength(c.light);
        if (hasFocus) {
            const float dx = c.light.pos[0] - cameraFocusWorldPos[0];
            const float dy = c.light.pos[1] - cameraFocusWorldPos[1];
            const float dz = c.light.pos[2] - cameraFocusWorldPos[2];
            const float distSq = dx * dx + dy * dy + dz * dz;
            c.score = str / (distSq + 25.0f);
        } else {
            c.score = str;
        }
    }

    std::stable_sort(deduped.begin(), deduped.end(), [](const Candidate& a, const Candidate& b) noexcept {
        if (a.score != b.score) {
            return a.score > b.score;
        }
        return a.light.sourceId < b.light.sourceId;
    });

    const uint32_t count = static_cast<uint32_t>(
        std::min<size_t>(deduped.size(), static_cast<size_t>(kMaxDynamicLights))
    );

    for (uint32_t i = 0u; i < count; ++i) {
        const BwDx7DynamicLight& l = deduped[i].light;
        outCb.posRadius[i][0] = l.pos[0];
        outCb.posRadius[i][1] = l.pos[1];
        outCb.posRadius[i][2] = l.pos[2];
        outCb.posRadius[i][3] = l.radius;

        if (l.type == dx7_bridge::kDynamicLightTypeSpot) {
            outCb.dirConeCos[i][0] = l.dir[0];
            outCb.dirConeCos[i][1] = l.dir[1];
            outCb.dirConeCos[i][2] = l.dir[2];
            outCb.dirConeCos[i][3] = l.coneCos;
        } else {
            outCb.dirConeCos[i][0] = 0.0f;
            outCb.dirConeCos[i][1] = 0.0f;
            outCb.dirConeCos[i][2] = -1.0f;
            outCb.dirConeCos[i][3] = -2.0f; // <= -1.5f indicates omnidirectional point light
        }

        outCb.colorIntensity[i][0] = l.color[0];
        outCb.colorIntensity[i][1] = l.color[1];
        outCb.colorIntensity[i][2] = l.color[2];
        outCb.colorIntensity[i][3] = l.intensity;
    }

    outCb.lightParams[0] = clampedGlobal;
    outCb.lightInfo[0] = count;
    outCb.lightInfo[1] = kDynLightFlagEnabled;
    return count;
}

// Exact case-insensitive match for spinning helicopter main-rotor blur disc textures only.
// Explicitly ignores vertical tail rotors (tailrotor.tga, tailrotor_2.tga) and all other textures.
inline bool IsMainRotorDiscTextureKey(std::string_view texKey) noexcept {
    auto asciiEqIgnoreCase = [](std::string_view a, std::string_view b) noexcept -> bool {
        if (a.size() != b.size()) {
            return false;
        }
        for (size_t i = 0u; i < a.size(); ++i) {
            unsigned char ca = static_cast<unsigned char>(a[i]);
            unsigned char cb = static_cast<unsigned char>(b[i]);
            if (ca >= 'A' && ca <= 'Z') {
                ca = static_cast<unsigned char>(ca - 'A' + 'a');
            }
            if (cb >= 'A' && cb <= 'Z') {
                cb = static_cast<unsigned char>(cb - 'A' + 'a');
            }
            if (ca != cb) {
                return false;
            }
        }
        return true;
    };
    return asciiEqIgnoreCase(texKey, "mainroto.tga") || asciiEqIgnoreCase(texKey, "oh58_rotor.tga");
}

// Extracts world-space disc center, inscribed radius, upward unit normal (N.z >= 0), and opacity
// from a spinning main-rotor blur quad draw call. Filters to outer-rim vertices
// (max(|u - 0.5|, |v - 0.5|) >= 0.4) and fits P(u,v) = C + (u-0.5)*AxisU + (v-0.5)*AxisV
// in double precision so raised inner hub-cone vertices (hind_h/m), local XZ orientation,
// pre-rotated quads (md500/oh58), and 0..360 deg spin produce exact rotation-invariant discs.
inline bool ExtractRotorDiscFromDraw(
    const D3DMATRIX& world,
    const NormalizedFfpVertex* verts,
    uint32_t vertexCount,
    float materialDiffuseAlpha,
    RotorShadowDisc& outDisc
) noexcept {
    outDisc = RotorShadowDisc{};
    if (!verts || vertexCount < 3u || !std::isfinite(materialDiffuseAlpha)) {
        return false;
    }

    const float opacity = std::clamp(materialDiffuseAlpha, 0.0f, 1.0f);
    if (opacity <= 0.01f) {
        return false;
    }

    for (int r = 0; r < 4; ++r) {
        for (int c = 0; c < 4; ++c) {
            if (!std::isfinite(world.m[r][c])) {
                return false;
            }
        }
    }

    auto transformWorld = [&](const NormalizedFfpVertex& v, double outPos[3]) noexcept -> bool {
        const double x = static_cast<double>(v.pos[0]);
        const double y = static_cast<double>(v.pos[1]);
        const double z = static_cast<double>(v.pos[2]);
        if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z)) {
            return false;
        }
        outPos[0] = x * static_cast<double>(world.m[0][0]) +
                    y * static_cast<double>(world.m[1][0]) +
                    z * static_cast<double>(world.m[2][0]) +
                    static_cast<double>(world.m[3][0]);
        outPos[1] = x * static_cast<double>(world.m[0][1]) +
                    y * static_cast<double>(world.m[1][1]) +
                    z * static_cast<double>(world.m[2][1]) +
                    static_cast<double>(world.m[3][1]);
        outPos[2] = x * static_cast<double>(world.m[0][2]) +
                    y * static_cast<double>(world.m[1][2]) +
                    z * static_cast<double>(world.m[2][2]) +
                    static_cast<double>(world.m[3][2]);
        return std::isfinite(outPos[0]) && std::isfinite(outPos[1]) && std::isfinite(outPos[2]);
    };

    auto isOuterRim = [](const NormalizedFfpVertex& v) noexcept -> bool {
        if (!std::isfinite(v.uv0[0]) || !std::isfinite(v.uv0[1])) {
            return false;
        }
        const float du = std::fabs(v.uv0[0] - 0.5f);
        const float dv = std::fabs(v.uv0[1] - 0.5f);
        return std::max(du, dv) >= 0.4f;
    };

    uint32_t finiteCount = 0u;
    uint32_t outerCount = 0u;
    for (uint32_t i = 0u; i < vertexCount; ++i) {
        double wp[3]{};
        if (!transformWorld(verts[i], wp)) {
            continue;
        }
        ++finiteCount;
        if (isOuterRim(verts[i])) {
            ++outerCount;
        }
    }
    if (finiteCount < 3u) {
        return false;
    }

    const bool useOuterOnly = (outerCount >= 3u);

    // 3x3 normal equations for P(u,v) = C + du * AxisU + dv * AxisV (du = u - 0.5, dv = v - 0.5).
    double a00 = 0.0, a01 = 0.0, a02 = 0.0;
    double a11 = 0.0, a12 = 0.0, a22 = 0.0;
    double b0[3]{0.0, 0.0, 0.0};
    double b1[3]{0.0, 0.0, 0.0};
    double b2[3]{0.0, 0.0, 0.0};

    bool anyBox = false;
    double minP[3]{0.0, 0.0, 0.0};
    double maxP[3]{0.0, 0.0, 0.0};

    for (uint32_t i = 0u; i < vertexCount; ++i) {
        if (useOuterOnly && !isOuterRim(verts[i])) {
            continue;
        }
        double wp[3]{};
        if (!transformWorld(verts[i], wp)) {
            continue;
        }
        if (!anyBox) {
            minP[0] = maxP[0] = wp[0];
            minP[1] = maxP[1] = wp[1];
            minP[2] = maxP[2] = wp[2];
            anyBox = true;
        } else {
            minP[0] = std::min(minP[0], wp[0]);
            maxP[0] = std::max(maxP[0], wp[0]);
            minP[1] = std::min(minP[1], wp[1]);
            maxP[1] = std::max(maxP[1], wp[1]);
            minP[2] = std::min(minP[2], wp[2]);
            maxP[2] = std::max(maxP[2], wp[2]);
        }

        if (std::isfinite(verts[i].uv0[0]) && std::isfinite(verts[i].uv0[1])) {
            const double du = static_cast<double>(verts[i].uv0[0]) - 0.5;
            const double dv = static_cast<double>(verts[i].uv0[1]) - 0.5;
            a00 += 1.0;
            a01 += du;
            a02 += dv;
            a11 += du * du;
            a12 += du * dv;
            a22 += dv * dv;
            for (int k = 0; k < 3; ++k) {
                b0[k] += wp[k];
                b1[k] += du * wp[k];
                b2[k] += dv * wp[k];
            }
        }
    }

    if (!anyBox) {
        return false;
    }

    double center[3]{0.0, 0.0, 0.0};
    double normal[3]{0.0, 0.0, 0.0};
    double radius = 0.0;
    bool solvedUv = false;

    if (a00 >= 3.0) {
        const double c00 = a11 * a22 - a12 * a12;
        const double c01 = a02 * a12 - a01 * a22;
        const double c02 = a01 * a12 - a02 * a11;
        const double c11 = a00 * a22 - a02 * a02;
        const double c12 = a01 * a02 - a00 * a12;
        const double c22 = a00 * a11 - a01 * a01;
        const double det = a00 * c00 + a01 * c01 + a02 * c02;

        if (std::isfinite(det) && std::fabs(det) > 1.0e-9) {
            const double invDet = 1.0 / det;
            double axisU[3]{};
            double axisV[3]{};
            for (int k = 0; k < 3; ++k) {
                center[k] = (c00 * b0[k] + c01 * b1[k] + c02 * b2[k]) * invDet;
                axisU[k]  = (c01 * b0[k] + c11 * b1[k] + c12 * b2[k]) * invDet;
                axisV[k]  = (c02 * b0[k] + c12 * b1[k] + c22 * b2[k]) * invDet;
            }
            const double lenU = std::sqrt(axisU[0] * axisU[0] + axisU[1] * axisU[1] + axisU[2] * axisU[2]);
            const double lenV = std::sqrt(axisV[0] * axisV[0] + axisV[1] * axisV[1] + axisV[2] * axisV[2]);
            const double nx = axisU[1] * axisV[2] - axisU[2] * axisV[1];
            const double ny = axisU[2] * axisV[0] - axisU[0] * axisV[2];
            const double nz = axisU[0] * axisV[1] - axisU[1] * axisV[0];
            const double nLen = std::sqrt(nx * nx + ny * ny + nz * nz);
            if (std::isfinite(lenU) && std::isfinite(lenV) && std::isfinite(nLen) && nLen > 1.0e-6) {
                radius = 0.25 * (lenU + lenV);
                normal[0] = nx / nLen;
                normal[1] = ny / nLen;
                normal[2] = nz / nLen;
                solvedUv = true;
            }
        }
    }

    if (!solvedUv) {
        // Fallback for singular UV systems (e.g. synthetic test quad without varied UVs):
        // bounding-box midpoint as center, maxDistFromCenter * sqrt(0.5) as inscribed radius,
        // and dominant plane normal from two non-collinear corner vectors (P_a - C) x (P_b - C).
        center[0] = 0.5 * (minP[0] + maxP[0]);
        center[1] = 0.5 * (minP[1] + maxP[1]);
        center[2] = 0.5 * (minP[2] + maxP[2]);

        double maxDistSq = -1.0;
        double vecA[3]{0.0, 0.0, 0.0};
        for (uint32_t i = 0u; i < vertexCount; ++i) {
            if (useOuterOnly && !isOuterRim(verts[i])) {
                continue;
            }
            double wp[3]{};
            if (!transformWorld(verts[i], wp)) {
                continue;
            }
            const double dx = wp[0] - center[0];
            const double dy = wp[1] - center[1];
            const double dz = wp[2] - center[2];
            const double dSq = dx * dx + dy * dy + dz * dz;
            if (dSq > maxDistSq) {
                maxDistSq = dSq;
                vecA[0] = dx;
                vecA[1] = dy;
                vecA[2] = dz;
            }
        }
        if (!std::isfinite(maxDistSq) || maxDistSq <= 1.0e-8) {
            return false;
        }
        radius = std::sqrt(maxDistSq) * 0.7071067811865475;

        double bestCrossSq = 0.0;
        double bestN[3]{0.0, 0.0, 0.0};
        for (uint32_t i = 0u; i < vertexCount; ++i) {
            if (useOuterOnly && !isOuterRim(verts[i])) {
                continue;
            }
            double wp[3]{};
            if (!transformWorld(verts[i], wp)) {
                continue;
            }
            const double bx = wp[0] - center[0];
            const double by = wp[1] - center[1];
            const double bz = wp[2] - center[2];
            const double cx = vecA[1] * bz - vecA[2] * by;
            const double cy = vecA[2] * bx - vecA[0] * bz;
            const double cz = vecA[0] * by - vecA[1] * bx;
            const double cSq = cx * cx + cy * cy + cz * cz;
            if (cSq > bestCrossSq) {
                bestCrossSq = cSq;
                bestN[0] = cx;
                bestN[1] = cy;
                bestN[2] = cz;
            }
        }
        if (!std::isfinite(bestCrossSq) || bestCrossSq <= 1.0e-10) {
            return false;
        }
        const double invNLen = 1.0 / std::sqrt(bestCrossSq);
        normal[0] = bestN[0] * invNLen;
        normal[1] = bestN[1] * invNLen;
        normal[2] = bestN[2] * invNLen;
    }

    if (normal[2] < 0.0) {
        normal[0] = -normal[0];
        normal[1] = -normal[1];
        normal[2] = -normal[2];
    }

    const float fCenter[3] = {
        static_cast<float>(center[0]),
        static_cast<float>(center[1]),
        static_cast<float>(center[2]),
    };
    const float fRadius = static_cast<float>(radius);
    const float fNormal[3] = {
        static_cast<float>(normal[0]),
        static_cast<float>(normal[1]),
        static_cast<float>(normal[2]),
    };
    const float nLenSq = fNormal[0] * fNormal[0] + fNormal[1] * fNormal[1] + fNormal[2] * fNormal[2];

    if (!std::isfinite(fCenter[0]) || !std::isfinite(fCenter[1]) || !std::isfinite(fCenter[2]) ||
        !std::isfinite(fRadius) || fRadius < 0.25f || fRadius > 30.0f ||
        !std::isfinite(fNormal[0]) || !std::isfinite(fNormal[1]) || !std::isfinite(fNormal[2]) ||
        !std::isfinite(nLenSq) || nLenSq < 0.5f) {
        return false;
    }

    outDisc.center[0] = fCenter[0];
    outDisc.center[1] = fCenter[1];
    outDisc.center[2] = fCenter[2];
    outDisc.radius = fRadius;
    outDisc.normal[0] = fNormal[0];
    outDisc.normal[1] = fNormal[1];
    outDisc.normal[2] = fNormal[2];
    outDisc.opacity = opacity;
    return true;
}

// Populates RotorShadowConstants (PS register b6) with up to kMaxRotorShadowDiscs (8) valid
// discs. When more than 8 valid discs exist, deterministically selects the 8 nearest to
// cameraWorldPos (preserving input order when cameraWorldPos is null or distances tie).
inline uint32_t PopulateRotorShadowConstants(
    const RotorShadowDisc* discs,
    uint32_t count,
    const float cameraWorldPos[3],
    RotorShadowConstants& outCb
) noexcept {
    std::memset(&outCb, 0, sizeof(outCb));
    if (!discs || count == 0u) {
        return 0u;
    }

    const bool hasCam =
        (cameraWorldPos != nullptr) &&
        std::isfinite(cameraWorldPos[0]) &&
        std::isfinite(cameraWorldPos[1]) &&
        std::isfinite(cameraWorldPos[2]);

    struct SelectedDisc {
        RotorShadowDisc disc{};
        float distSq = 0.0f;
        uint32_t origIdx = 0u;
    };

    SelectedDisc selected[kMaxRotorShadowDiscs]{};
    uint32_t selectedCount = 0u;

    for (uint32_t i = 0u; i < count; ++i) {
        const RotorShadowDisc& d = discs[i];
        if (!std::isfinite(d.center[0]) || !std::isfinite(d.center[1]) || !std::isfinite(d.center[2]) ||
            !std::isfinite(d.radius) || d.radius < 0.25f || d.radius > 30.0f ||
            !std::isfinite(d.normal[0]) || !std::isfinite(d.normal[1]) || !std::isfinite(d.normal[2]) ||
            !std::isfinite(d.opacity)) {
            continue;
        }
        const float opacity = std::clamp(d.opacity, 0.0f, 1.0f);
        if (opacity <= 0.01f) {
            continue;
        }
        const float nLenSq = d.normal[0] * d.normal[0] + d.normal[1] * d.normal[1] + d.normal[2] * d.normal[2];
        if (!std::isfinite(nLenSq) || nLenSq <= 1.0e-8f) {
            continue;
        }
        const float invNLen = 1.0f / std::sqrt(nLenSq);
        float nx = d.normal[0] * invNLen;
        float ny = d.normal[1] * invNLen;
        float nz = d.normal[2] * invNLen;
        if (nz < 0.0f) {
            nx = -nx;
            ny = -ny;
            nz = -nz;
        }

        float distSq = 0.0f;
        if (hasCam) {
            const float dx = d.center[0] - cameraWorldPos[0];
            const float dy = d.center[1] - cameraWorldPos[1];
            const float dz = d.center[2] - cameraWorldPos[2];
            distSq = dx * dx + dy * dy + dz * dz;
            if (!std::isfinite(distSq)) {
                continue;
            }
        }

        SelectedDisc cand{};
        cand.disc.center[0] = d.center[0];
        cand.disc.center[1] = d.center[1];
        cand.disc.center[2] = d.center[2];
        cand.disc.radius = d.radius;
        cand.disc.normal[0] = nx;
        cand.disc.normal[1] = ny;
        cand.disc.normal[2] = nz;
        cand.disc.opacity = opacity;
        cand.distSq = distSq;
        cand.origIdx = i;

        auto comesBefore = [](const SelectedDisc& a, const SelectedDisc& b) noexcept -> bool {
            if (a.distSq != b.distSq) {
                return a.distSq < b.distSq;
            }
            return a.origIdx < b.origIdx;
        };

        if (selectedCount < kMaxRotorShadowDiscs) {
            uint32_t pos = selectedCount;
            while (pos > 0u && comesBefore(cand, selected[pos - 1u])) {
                selected[pos] = selected[pos - 1u];
                --pos;
            }
            selected[pos] = cand;
            ++selectedCount;
        } else if (comesBefore(cand, selected[kMaxRotorShadowDiscs - 1u])) {
            uint32_t pos = kMaxRotorShadowDiscs - 1u;
            while (pos > 0u && comesBefore(cand, selected[pos - 1u])) {
                selected[pos] = selected[pos - 1u];
                --pos;
            }
            selected[pos] = cand;
        }
    }

    for (uint32_t i = 0u; i < selectedCount; ++i) {
        const RotorShadowDisc& d = selected[i].disc;
        outCb.discCenterRadius[i][0] = d.center[0];
        outCb.discCenterRadius[i][1] = d.center[1];
        outCb.discCenterRadius[i][2] = d.center[2];
        outCb.discCenterRadius[i][3] = d.radius;

        outCb.discNormalOpacity[i][0] = d.normal[0];
        outCb.discNormalOpacity[i][1] = d.normal[1];
        outCb.discNormalOpacity[i][2] = d.normal[2];
        outCb.discNormalOpacity[i][3] = d.opacity;
    }

    outCb.info[0] = selectedCount;
    return selectedCount;
}

// ---------------------------------------------------------------------------
// Clean-Room Embedded HLSL Fixed-Function Shaders (SM 4.0: vs_4_0 / ps_4_0)
// ---------------------------------------------------------------------------

inline constexpr const char kFfpHlslSource[] = R"HLSL(
// Soldiers of Anarchy: Basov Works - Clean-Room Direct3D 7 FFP HLSL Shaders

#if !defined(BW_GRASS_SHADER) && !defined(BW_INST_MESH_SHADER) && !defined(BW_SKINNED_CHAR_SHADER)
struct FfpLight
{
    float4 diffuse;   // rgb = diffuse, a = type (1=point, 2=spot, 3=directional)
    float4 ambient;   // rgb = ambient, a = range
    float4 position;  // xyz = position, w = atten0
    float4 direction; // xyz = normalized travel direction, w = atten1
    float4 extra;     // x = atten2, y = cosHalfTheta, z = cosHalfPhi, w = falloff
};

cbuffer FfpVsCB : register(b0)
{
    row_major float4x4 gWorld;
    row_major float4x4 gView;
    row_major float4x4 gProj;
    row_major float4x4 gWorldInvTranspose;
    float4 gMatDiffuse;
    float4 gMatAmbient;
    float4 gMatEmissive;
    float4 gMatSpecular;
    float4 gGlobalAmbient;
    float4 gVsFogParams; // x = start, y = end, z = density
    uint4  gVsFlags;     // x = bitflags, y = fogVertexMode, z = activeLightCount, w = packed mat sources
    FfpLight gLights[8];
};

cbuffer FfpPsCB : register(b1)
{
    float4 gTextureFactor;
    float4 gFogColor;
    float4 gPsFogParams; // x = start, y = end, z = density, w = alphaRef (0..255)
    uint4  gStage0;      // x = colorOp, y = colorArg1, z = colorArg2, w = texCoordIndex
    uint4  gStage0Alpha; // x = alphaOp, y = alphaArg1, z = alphaArg2, w = hasBoundTex0
    uint4  gStage1;      // x = colorOp, y = colorArg1, z = colorArg2, w = texCoordIndex
    uint4  gStage1Alpha; // x = alphaOp, y = alphaArg1, z = alphaArg2, w = hasBoundTex1
    uint4  gPsFlags;     // x = alphaTestEnable, y = alphaFunc, z = fogEnable, w = fogTableMode
    uint4  gPsExtra;     // x = specularEnable, y = fogVertexActive
};
#elif defined(BW_GRASS_SHADER)
cbuffer GrassFrameCB : register(b0)
{
    row_major float4x4 gGrassViewProj;
    row_major float4x4 gGrassView;
    float4 gGrassCameraPosTime;   // xyz = camera world pos, w = simTimeSec
    float4 gGrassSunDir;          // xyz = normalized sun travel dir
    float4 gGrassSunDiffuse;      // rgb = sun diffuse color
    float4 gGrassSunAmbient;      // rgb = ambient color
    float4 gGrassFogColorDensity; // rgb = fog color, w = fogDensity
    float4 gGrassParams0;         // x = grassHeight, y = grassDensity, z = fadeStart, w = fadeEnd
    float4 gGrassParams1;         // x = grassWind, y = grassCrackTufts, z = fogStart, w = fogEnd
    uint4  gGrassCounts;          // x = tuftsPerTri, y = triCount, z = flags, w = fogMode
};

cbuffer GrassBendersCB : register(b1)
{
    uint4  gGrassBenderInfo;              // x = benderCount (0..64)
    float4 gGrassBenderPosRadius[64];     // xyz = world pos, w = radius
    float4 gGrassBenderStrengthFlags[64]; // x = strength, y = flags
};
#elif defined(BW_INST_MESH_SHADER)
#ifdef BW_INST_MESH_CSM
cbuffer InstMeshCsmCB : register(b0)
{
    row_major float4x4 gInstLightViewProj;
    float4 gInstCsmCameraPosTime; // xyz = camera world pos, w = simTimeSec
    float4 gInstCsmSwayParams;    // x = swayAmp, y = leafFlutter, z = windScale, w = bushBend
    uint4  gInstCsmFlags;         // x = flags
};
#else
cbuffer InstMeshFrameCB : register(b0)
{
    row_major float4x4 gInstViewProj;
    row_major float4x4 gInstView;
    float4 gInstCameraPosTime;  // xyz = camera world pos, w = simTimeSec
    float4 gInstSunDir;         // xyz = normalized sun travel dir
    float4 gInstSunDiffuse;     // rgb = sun diffuse (sRGB), w = 1 if active
    float4 gInstSunAmbient;     // rgb = global + sun ambient (sRGB), w = iblStrength
    float4 gInstFogColorParams; // rgb = fog color (sRGB), w = fogDensity
    float4 gInstFogRange;       // x = fogStart, y = fogEnd
    float4 gInstSwayParams;     // x = swayAmp, y = leafFlutter, z = windScale, w = bushBend
    uint4  gInstFlags;          // x = INST_FRAME_FLAG_* mask, y = fogMode
};
#endif

cbuffer GrassBendersCB : register(b1)
{
    uint4  gGrassBenderInfo;              // x = benderCount (0..64)
    float4 gGrassBenderPosRadius[64];     // xyz = world pos, w = radius
    float4 gGrassBenderStrengthFlags[64]; // x = strength, y = flags
};
#else // BW_SKINNED_CHAR_SHADER
#ifdef BW_SKINNED_CHAR_SHADOW
cbuffer SkinnedCharShadowCB : register(b0)
{
    row_major float4x4 gCharLightViewProj;
};
#else
cbuffer SkinnedCharFrameCB : register(b0)
{
    row_major float4x4 gCharViewProj;
    row_major float4x4 gCharView;
    float4 gCharCameraPos;      // xyz = camera world pos
    float4 gCharSunDir;         // xyz = normalized sun travel dir
    float4 gCharSunDiffuse;     // rgb = sun diffuse (sRGB), w = 1 if active
    float4 gCharSunAmbient;     // rgb = global + sun ambient (sRGB), w = iblStrength
    float4 gCharFogColorParams; // rgb = fog color (sRGB), w = fogDensity
    float4 gCharFogRange;       // x = fogStart, y = fogEnd
    uint4  gCharFlags;          // x = SKINNED_FRAME_FLAG_* mask, y = fogMode
};
#endif

cbuffer BonePaletteCB : register(b1)
{
    row_major float4x4 gBones[64];
};
#endif

cbuffer CsmTerrainCB : register(b2)
{
    row_major float4x4 gLightViewProj[3];
    float4 gCascadeSplits;     // x = c0Far, y = c1Far, z = c2Far, w = fadeStart
    float4 gCascadeTexelSizes; // x = texel0, y = texel1, z = texel2, w = invRes
    float4 gShadowParams;      // x = strength, y = softness, z = normalBiasScale, w = constDepthBias
    float4 gSunDirWorld;       // xyz = normalized light travel direction
    float4 gCameraWorldPos;    // xyz = camera world position
    float4 gTerrainParams;     // x = microDetailStrength, y = microNormalStrength, z = scale
    float4 gTerrainFadeParams; // x = fadeStart, y = fadeEnd
    uint4  gCsmFlags;          // x = CSM_FLAG_* mask, y = hasNormal
};

#ifdef BW_SHADOW_PASS_SHADER
cbuffer ShadowPassCB : register(b3)
{
    row_major float4x4 gShadowWorldLightViewProj;
    float4 gShadowAlphaParams; // x = alphaTestEnable, y = alphaFunc, z = alphaRef, w = hasTex0
    uint4  gShadowStage0Alpha; // x = alphaOp, y = alphaArg1, z = alphaArg2, w = texCoordIndex
    float4 gShadowTexFactor;
};
#else
cbuffer DynamicLightsCB : register(b3)
{
    float4 gDynLightPosRadius[32];      // xyz = world pos, w = radius
    float4 gDynLightDirConeCos[32];     // xyz = normalized spot dir, w = outer coneCos (<= -1.5f => point light)
    float4 gDynLightColorIntensity[32]; // rgb = tint, w = intensity
    float4 gDynLightParams;             // x = globalIntensity
    uint4  gDynLightInfo;               // x = activeCount (0..32), y = flags
};
#endif

#ifdef BW_PBR_PIXEL_SHADER
cbuffer PbrMaterialCB : register(b4)
{
    float4 gPbrSunDiffuse;   // rgb = sRGB directional sun diffuse, w = 1 if active
    float4 gPbrSunAmbient;   // rgb = sRGB global + sun ambient, w = iblStrength
    float4 gPbrMatParams;    // x = normalStrength, y = roughScale, z = metalScale, w = aoStrength
    float4 gPbrMatTint;      // rgb = matDiffuse tint, w = emissiveIntensity
    uint4  gPbrFlags;        // x = PBR_FLAG_* mask
    float4 gPbrWindowParams; // x = windowDepth, y = windowRoomSize, z = windowGlassRough, w = windowNightGlow
};
#elif defined(BW_INST_MESH_SHADER)
cbuffer InstMeshMatCB : register(b4)
{
    float4 gInstMatParams;     // x = normalStrength, y = roughScale, z = metalScale, w = aoStrength
    float4 gInstFoliageParams; // x = sssStrength, y = snowAmount, z = alphaCutoutRef, w = reserved
    uint4  gInstMatFlags;      // x = INST_MAT_FLAG_* mask
};
#elif defined(BW_SKINNED_CHAR_SHADER)
cbuffer SkinnedCharObjectCB : register(b4)
{
    row_major float4x4 gCharWorld;
    row_major float4x4 gCharWorldInvTranspose;
    float4 gCharTintFade;  // rgb = sRGB tint, a = fadeAlpha
    float4 gCharFowParams; // rgb = FoW RGB modulation, a = worldDetSign (+1 or -1)
};

cbuffer SkinnedCharMatCB : register(b5)
{
    float4 gCharMatParams; // x = normalStrength, y = roughScale, z = metalScale, w = aoStrength
    float4 gCharMatExtra;  // x = emissiveScale, y = defaultRoughness, z = defaultMetallic
    uint4  gCharMatFlags;  // x = SKINNED_MAT_FLAG_* mask
};
#endif

#ifndef BW_SKINNED_CHAR_SHADER
cbuffer BlastMaskCB : register(b5)
{
    float4 gBlastMapParams; // x = invWorldWidth, y = invWorldHeight, z = terrainScorchStrength, w = asfloat(blastFlags)
    float4 gBlastTune;      // x = 0.68f grass cutout threshold, y = 0.15f grass singe start, z = 0.85f max terrain char blend
};
#endif

#ifndef BW_SHADOW_PASS_SHADER
cbuffer RotorShadowCB : register(b6)
{
    float4 gRotorCenterRadius[8];   // xyz = world center, w = radius
    float4 gRotorNormalOpacity[8];  // xyz = unit world normal, w = opacity [0..1]
    uint4  gRotorShadowInfo;        // x = activeCount (0..8)
};
#endif

struct VSIn
{
    float4 pos         : POSITION;
    float3 worldPos    : TEXCOORD2;
    float3 worldNormal : NORMAL;
    float4 diffuse     : COLOR0;
    float4 specular    : COLOR1;
    float2 uv0         : TEXCOORD0;
    float2 uv1         : TEXCOORD1;
};

struct VSOut
{
    float4 pos          : SV_Position;
    float3 worldPos     : TEXCOORD0;
    float3 worldNormal  : TEXCOORD1;
    float4 diffuse      : COLOR0;
    float4 specular     : COLOR1;
    float2 uv0          : TEXCOORD2;
    float2 uv1          : TEXCOORD3;
    float3 fogData      : TEXCOORD4; // x = vertex fog factor [0..1], y = fog distance, z = abs(viewZ)
    float4 ambientLight : TEXCOORD5; // rgb = ambient + emissive + non-sun point/spot lighting, w = 1 if HW lit else 0
    float3 directLight  : TEXCOORD6; // rgb = direct directional sun diffuse lighting
};

struct ShadowVSOut
{
    float4 pos     : SV_Position;
    float4 diffuse : COLOR0;
    float2 uv0     : TEXCOORD0;
    float2 uv1     : TEXCOORD1;
};

static const uint CSM_FLAG_ACTIVE                  = 1u << 0;
static const uint CSM_FLAG_IS_TERRAIN_DRAW         = 1u << 1;
static const uint CSM_FLAG_IS_TRANSFORMED_2D       = 1u << 2;
static const uint CSM_FLAG_MICRO_DETAIL_ENABLE     = 1u << 3;
static const uint CSM_FLAG_DYNAMIC_LIGHTS_ELIGIBLE = 1u << 4;

static const uint DYN_LIGHT_FLAG_ENABLED           = 1u << 0;

static const uint BLAST_FLAG_ACTIVE                = 1u << 0;
static const uint BLAST_FLAG_GRASS_CUTOUT          = 1u << 1;
static const uint BLAST_FLAG_TERRAIN_SCORCH        = 1u << 2;

static const uint VS_FLAG_TRANSFORMED       = 1u << 0;
static const uint VS_FLAG_LIGHTING          = 1u << 1;
static const uint VS_FLAG_HAS_NORMAL        = 1u << 2;
static const uint VS_FLAG_HAS_DIFFUSE       = 1u << 3;
static const uint VS_FLAG_COLOR_VERTEX      = 1u << 4;
static const uint VS_FLAG_NORMALIZE_NORMALS = 1u << 5;
static const uint VS_FLAG_FOG_ENABLE        = 1u << 6;
static const uint VS_FLAG_RANGE_FOG         = 1u << 7;
static const uint VS_FLAG_HAS_SPECULAR      = 1u << 8;

float ComputeFogEquation(uint mode, float dist, float fogStart, float fogEnd, float fogDensity)
{
    if (mode == 1u) // EXP
    {
        return saturate(exp(-fogDensity * dist));
    }
    if (mode == 2u) // EXP2
    {
        float fd = fogDensity * dist;
        return saturate(exp(-(fd * fd)));
    }
    if (mode == 3u) // LINEAR
    {
        float span = fogEnd - fogStart;
        float f = (abs(span) > 1.0e-6f) ? ((fogEnd - dist) / span) : 0.0f;
        return saturate(f);
    }
    return 1.0f;
}

#if !defined(BW_GRASS_SHADER) && !defined(BW_INST_MESH_SHADER) && !defined(BW_SKINNED_CHAR_SHADER)
float4 SelectMaterialColor(uint srcCode, float4 matColor, float4 vtxDiffuse, float4 vtxSpecular, bool allowVtxDiff, bool allowVtxSpec)
{
    if (srcCode == 1u && allowVtxDiff) return vtxDiffuse;
    if (srcCode == 2u && allowVtxSpec) return vtxSpecular;
    return matColor;
}

VSOut FfpVSMain(VSIn input)
{
    VSOut o;
    const uint flags = gVsFlags.x;
    const bool isTransformed   = (flags & VS_FLAG_TRANSFORMED) != 0u;
    const bool lighting        = (flags & VS_FLAG_LIGHTING) != 0u;
    const bool hasNormal       = (flags & VS_FLAG_HAS_NORMAL) != 0u;
    const bool hasDiffuse      = (flags & VS_FLAG_HAS_DIFFUSE) != 0u;
    const bool colorVertex     = (flags & VS_FLAG_COLOR_VERTEX) != 0u;
    const bool normNormals     = (flags & VS_FLAG_NORMALIZE_NORMALS) != 0u;
    const bool fogEnable       = (flags & VS_FLAG_FOG_ENABLE) != 0u;
    const bool rangeFog        = (flags & VS_FLAG_RANGE_FOG) != 0u;
    const bool hasSpecular     = (flags & VS_FLAG_HAS_SPECULAR) != 0u;

    o.uv0 = input.uv0;
    o.uv1 = input.uv1;
    o.specular = input.specular;

    if (isTransformed)
    {
        o.pos = input.pos;
        o.worldPos = input.worldPos;
        o.worldNormal = input.worldNormal;
        o.diffuse = input.diffuse;
        o.ambientLight = float4(0.0f, 0.0f, 0.0f, 0.0f);
        o.directLight = float3(0.0f, 0.0f, 0.0f);

        float vtxFog = (fogEnable && hasSpecular) ? saturate(input.specular.a) : 1.0f;
        float tableDist = abs(input.pos.w);
        o.fogData = float3(vtxFog, tableDist, 0.0f);
        return o;
    }

    float4 worldPos4 = mul(float4(input.pos.xyz, 1.0f), gWorld);
    float4 viewPos4  = mul(worldPos4, gView);
    o.pos = mul(viewPos4, gProj);
    o.worldPos = worldPos4.xyz;

    float3 rawWorldNormal = mul(float4(input.worldNormal, 0.0f), gWorldInvTranspose).xyz;
    float wnLenSq = dot(rawWorldNormal, rawWorldNormal);
    float3 unitWorldNormal = (hasNormal && wnLenSq > 1.0e-12f) ? (rawWorldNormal * rsqrt(wnLenSq)) : float3(0.0f, 0.0f, 0.0f);
    o.worldNormal = unitWorldNormal;

    if (lighting)
    {
        const bool allowVtxDiff = colorVertex && hasDiffuse;
        const bool allowVtxSpec = colorVertex && hasSpecular;
        const uint packedSrc = gVsFlags.w;
        const uint diffSrc = (packedSrc >> 0u) & 3u;
        const uint ambSrc  = (packedSrc >> 2u) & 3u;
        const uint emisSrc = (packedSrc >> 4u) & 3u;

        float4 matDiff = SelectMaterialColor(diffSrc, gMatDiffuse, input.diffuse, input.specular, allowVtxDiff, allowVtxSpec);
        float4 matAmb  = SelectMaterialColor(ambSrc,  gMatAmbient, input.diffuse, input.specular, allowVtxDiff, allowVtxSpec);
        float4 matEmis = SelectMaterialColor(emisSrc, gMatEmissive, input.diffuse, input.specular, allowVtxDiff, allowVtxSpec);

        float3 lightN = normNormals ? unitWorldNormal : rawWorldNormal;
        float3 ambientAccum = matEmis.rgb + matAmb.rgb * gGlobalAmbient.rgb;
        float3 directSunAccum = float3(0.0f, 0.0f, 0.0f);

        const uint lightCount = min(gVsFlags.z, 8u);
        [loop]
        for (uint i = 0u; i < lightCount; ++i)
        {
            uint ltype = (uint)(gLights[i].diffuse.a + 0.5f);
            if (ltype == 3u) // D3DLIGHT_DIRECTIONAL
            {
                float3 L = -gLights[i].direction.xyz;
                float ndotl = hasNormal ? max(0.0f, dot(lightN, L)) : 0.0f;
                ambientAccum += matAmb.rgb * gLights[i].ambient.rgb;
                directSunAccum += matDiff.rgb * gLights[i].diffuse.rgb * ndotl;
            }
            else if (ltype == 1u || ltype == 2u) // D3DLIGHT_POINT / D3DLIGHT_SPOT
            {
                float3 toLight = gLights[i].position.xyz - worldPos4.xyz;
                float dist = length(toLight);
                float range = gLights[i].ambient.a;
                if (dist > 1.0e-6f && (range <= 0.0f || dist <= range))
                {
                    float3 L = toLight / dist;
                    float denom = gLights[i].position.w + gLights[i].direction.w * dist + gLights[i].extra.x * dist * dist;
                    float atten = (denom > 1.0e-6f) ? (1.0f / denom) : 1.0f;
                    if (ltype == 2u)
                    {
                        float rho = dot(-L, gLights[i].direction.xyz);
                        float cosHalfTheta = gLights[i].extra.y;
                        float cosHalfPhi = gLights[i].extra.z;
                        if (rho <= cosHalfPhi)
                        {
                            atten = 0.0f;
                        }
                        else if (rho < cosHalfTheta)
                        {
                            float t = saturate((rho - cosHalfPhi) / max(1.0e-6f, cosHalfTheta - cosHalfPhi));
                            atten *= pow(t, max(0.0f, gLights[i].extra.w));
                        }
                    }
                    float ndotl = hasNormal ? max(0.0f, dot(lightN, L)) : 0.0f;
                    ambientAccum += atten * (matAmb.rgb * gLights[i].ambient.rgb + matDiff.rgb * gLights[i].diffuse.rgb * ndotl);
                }
            }
        }

        float3 safeAmbient = max(ambientAccum, 0.0f);
        float3 safeDirect = max(directSunAccum, 0.0f);
        o.ambientLight = float4(safeAmbient, 1.0f);
        o.directLight = safeDirect;
        o.diffuse = float4(saturate(safeAmbient + safeDirect), saturate(matDiff.a));
    }
    else
    {
        o.diffuse = input.diffuse;
        o.ambientLight = float4(0.0f, 0.0f, 0.0f, 0.0f);
        o.directLight = float3(0.0f, 0.0f, 0.0f);
    }

    float fogDist = rangeFog ? length(viewPos4.xyz) : abs(viewPos4.z);
    float vtxFog = 1.0f;
    if (fogEnable)
    {
        if (gVsFlags.y != 0u)
        {
            vtxFog = ComputeFogEquation(gVsFlags.y, fogDist, gVsFogParams.x, gVsFogParams.y, gVsFogParams.z);
        }
        else if (hasSpecular)
        {
            vtxFog = saturate(input.specular.a);
        }
    }
    o.fogData = float3(vtxFog, fogDist, abs(viewPos4.z));
    return o;
}

#ifdef BW_SHADOW_PASS_SHADER
ShadowVSOut ShadowVSMain(VSIn input)
{
    ShadowVSOut o;
    o.pos = mul(float4(input.pos.xyz, 1.0f), gShadowWorldLightViewProj);
    o.diffuse = input.diffuse;
    o.uv0 = input.uv0;
    o.uv1 = input.uv1;
    return o;
}
#endif
#endif // !BW_GRASS_SHADER && !BW_INST_MESH_SHADER && !BW_SKINNED_CHAR_SHADER

Texture2D              gTex0          : register(t0);
#if !defined(BW_GRASS_SHADER) && !defined(BW_INST_MESH_SHADER) && !defined(BW_SKINNED_CHAR_SHADER)
Texture2D              gTex1          : register(t1);
#elif defined(BW_GRASS_SHADER)
#ifdef BW_GRASS_PS
Texture2D              gGrassAtlas    : register(t1);
#else
Buffer<float4>         gGrassTris     : register(t1);
#endif
#endif
Texture2DArray         gShadowMap     : register(t2);
#if defined(BW_PBR_PIXEL_SHADER) || defined(BW_INST_MESH_SHADER) || defined(BW_SKINNED_CHAR_SHADER)
Texture2D              gPbrNormal     : register(t3);
Texture2D              gPbrOrm        : register(t4);
#endif
#ifdef BW_PBR_PIXEL_SHADER
Texture2D              gPbrEmissive   : register(t5);
#endif
SamplerState           gSamp0         : register(s0);
#if !defined(BW_GRASS_SHADER) && !defined(BW_INST_MESH_SHADER) && !defined(BW_SKINNED_CHAR_SHADER)
SamplerState           gSamp1         : register(s1);
#elif defined(BW_GRASS_SHADER) && defined(BW_GRASS_PS)
SamplerState           gGrassAtlasSamp : register(s1);
#endif
SamplerComparisonState gShadowSampler : register(s2);
#ifndef BW_SKINNED_CHAR_SHADER
Texture2D<float>       gBlastMask     : register(t6);
SamplerState           gBlastMaskSamp : register(s3);
#endif

float4 ResolveTexArg(uint arg, float4 current, float4 diffuse, float4 specular, float4 texSample, float4 tfactor)
{
    uint sel = arg & 0xFu;
    float4 v = current;
    if (sel == 0u)      v = diffuse;
    else if (sel == 1u) v = current;
    else if (sel == 2u) v = texSample;
    else if (sel == 3u) v = tfactor;
    else if (sel == 4u) v = specular;

    if ((arg & 0x10u) != 0u) v = 1.0f - v;
    if ((arg & 0x20u) != 0u) v = v.aaaa;
    return v;
}

float4 ApplyTexOp(uint op, float4 a1, float4 a2, float4 current, float4 diffuse, float4 texSample, float4 tfactor)
{
    if (op == 2u)  return a1;                                                  // SELECTARG1
    if (op == 3u)  return a2;                                                  // SELECTARG2
    if (op == 4u)  return a1 * a2;                                             // MODULATE
    if (op == 5u)  return saturate(a1 * a2 * 2.0f);                            // MODULATE2X
    if (op == 6u)  return saturate(a1 * a2 * 4.0f);                            // MODULATE4X
    if (op == 7u)  return saturate(a1 + a2);                                   // ADD
    if (op == 8u)  return saturate(a1 + a2 - 0.5f);                            // ADDSIGNED
    if (op == 9u)  return saturate((a1 + a2 - 0.5f) * 2.0f);                   // ADDSIGNED2X
    if (op == 10u) return saturate(a1 - a2);                                   // SUBTRACT
    if (op == 11u) return saturate(a1 + a2 - a1 * a2);                         // ADDSMOOTH
    if (op == 12u) return lerp(a2, a1, diffuse.a);                             // BLENDDIFFUSEALPHA
    if (op == 13u) return lerp(a2, a1, texSample.a);                           // BLENDTEXTUREALPHA
    if (op == 14u) return lerp(a2, a1, tfactor.a);                             // BLENDFACTORALPHA
    if (op == 15u) return saturate(a1 + a2 * (1.0f - texSample.a));            // BLENDTEXTUREALPHAPM
    if (op == 16u) return lerp(a2, a1, current.a);                             // BLENDCURRENTALPHA
    return current;
}

bool StageOpUsesTexture(uint op, uint arg1, uint arg2)
{
    if (op == 1u) return false;
    bool a1Tex = ((arg1 & 0xFu) == 2u);
    bool a2Tex = ((arg2 & 0xFu) == 2u);
    if (op == 2u) return a1Tex;
    if (op == 3u) return a2Tex;
    if (op == 13u || op == 15u) return true;
    return a1Tex || a2Tex;
}

bool EvaluateAlphaTest(float alpha, float refByte, uint func)
{
    int a8 = (int)floor(saturate(alpha) * 255.0f + 0.5f);
    int r8 = (int)floor(clamp(refByte, 0.0f, 255.0f) + 0.5f);
    if (func == 1u) return false;       // NEVER
    if (func == 2u) return a8 < r8;     // LESS
    if (func == 3u) return a8 == r8;    // EQUAL
    if (func == 4u) return a8 <= r8;    // LESSEQUAL
    if (func == 5u) return a8 > r8;     // GREATER
    if (func == 6u) return a8 != r8;    // NOTEQUAL
    if (func == 7u) return a8 >= r8;    // GREATEREQUAL
    return true;                        // ALWAYS (8)
}

#ifdef BW_SHADOW_PASS_SHADER
void ShadowPSMain(ShadowVSOut i)
{
    if (gShadowAlphaParams.x < 0.5f)
    {
        return;
    }

    float4 current = i.diffuse;
    uint alphaOp = gShadowStage0Alpha.x;
    if (alphaOp != 1u) // != D3DTOP_DISABLE
    {
        float2 uvS0 = ((gShadowStage0Alpha.w & 1u) != 0u) ? i.uv1 : i.uv0;
        bool hasTex0 = (gShadowAlphaParams.w > 0.5f);
        float4 tex0 = hasTex0 ? gTex0.Sample(gSamp0, uvS0) : float4(1.0f, 1.0f, 1.0f, 1.0f);
        bool alphaSkip = (!hasTex0) && StageOpUsesTexture(alphaOp, gShadowStage0Alpha.y, gShadowStage0Alpha.z);
        if (!alphaSkip)
        {
            float4 aa1 = ResolveTexArg(gShadowStage0Alpha.y, current, i.diffuse, float4(0.0f, 0.0f, 0.0f, 1.0f), tex0, gShadowTexFactor);
            float4 aa2 = ResolveTexArg(gShadowStage0Alpha.z, current, i.diffuse, float4(0.0f, 0.0f, 0.0f, 1.0f), tex0, gShadowTexFactor);
            current.a = ApplyTexOp(alphaOp, aa1, aa2, current, i.diffuse, tex0, gShadowTexFactor).a;
        }
    }

    if (!EvaluateAlphaTest(current.a, gShadowAlphaParams.z, (uint)(gShadowAlphaParams.y + 0.5f)))
    {
        discard;
    }
}
#endif

float SampleCascadePcf9(uint cascadeIdx, float3 worldPos, float3 unitNormal, float sinTheta)
{
    float texelWorld = (cascadeIdx == 0u) ? gCascadeTexelSizes.x
                     : ((cascadeIdx == 1u) ? gCascadeTexelSizes.y : gCascadeTexelSizes.z);
    float normalBias = gShadowParams.z * texelWorld;
    float3 biasedPos = worldPos + unitNormal * (normalBias * (0.35f + 0.65f * sinTheta));
    float4 lightClip = mul(float4(biasedPos, 1.0f), gLightViewProj[cascadeIdx]);
    float invW = 1.0f / max(abs(lightClip.w), 1.0e-6f);
    float3 ndc = lightClip.xyz * invW;

    float2 uv = float2(ndc.x * 0.5f + 0.5f, -ndc.y * 0.5f + 0.5f);
    float compareZ = ndc.z - gShadowParams.w;

    if (uv.x < 0.0f || uv.x > 1.0f || uv.y < 0.0f || uv.y > 1.0f || compareZ <= 0.0f || compareZ >= 1.0f)
    {
        return 1.0f;
    }

    float texelStep = gCascadeTexelSizes.w * gShadowParams.y;
    float sum = 0.0f;
#ifdef BW_NO_TEX2DARRAY_CMP
    return 1.0f;
#else
    [unroll]
    for (int dy = -1; dy <= 1; ++dy)
    {
        [unroll]
        for (int dx = -1; dx <= 1; ++dx)
        {
            float2 sampleUv = uv + float2((float)dx, (float)dy) * texelStep;
            sum += gShadowMap.SampleCmpLevelZero(gShadowSampler, float3(sampleUv, (float)cascadeIdx), compareZ);
        }
    }
    return sum * (1.0f / 9.0f);
#endif
}

#ifndef BW_SHADOW_PASS_SHADER
float EvaluateRotorDiscShadows(float3 worldPos, float3 sunDirWorld)
{
    uint count = min(gRotorShadowInfo.x, 8u);
    if (count == 0u)
    {
        return 1.0f;
    }

    float sunLenSq = dot(sunDirWorld, sunDirWorld);
    if (sunLenSq <= 1.0e-12f)
    {
        return 1.0f;
    }
    float3 L = -sunDirWorld * rsqrt(sunLenSq);

    float rotorVis = 1.0f;
    const float kRotorMaxDensity = 0.32f;

    [loop]
    for (uint ri = 0u; ri < count; ++ri)
    {
        float3 center = gRotorCenterRadius[ri].xyz;
        float radius = gRotorCenterRadius[ri].w;
        float3 N = gRotorNormalOpacity[ri].xyz;
        float opacity = gRotorNormalOpacity[ri].w;

        float denom = dot(L, N);
        if (abs(denom) <= 1.0e-4f)
        {
            continue;
        }

        float t = dot(center - worldPos, N) / denom;
        if (t <= 0.25f)
        {
            continue;
        }

        float3 hitPos = worldPos + L * t;
        float rNorm = length(hitPos - center) / max(radius, 1.0e-4f);
        float penumbra = clamp(0.10f + t * 0.025f, 0.10f, 0.32f);
        if (rNorm >= 1.0f + penumbra * 0.35f)
        {
            continue;
        }

        float edgeMask = 1.0f - smoothstep(1.0f - penumbra, 1.0f + penumbra * 0.35f, rNorm);
        float radialWeight = lerp(1.0f, 0.65f, saturate(rNorm));
        float altFade = 1.0f - smoothstep(14.0f, 32.0f, t) * 0.45f;
        float discVis = 1.0f - saturate(opacity * kRotorMaxDensity * edgeMask * radialWeight * altFade);
        rotorVis = min(rotorVis, discVis);
    }

    return rotorVis;
}
#endif

float ComputeCsmVisibility(float3 worldPos, float3 worldNormal, float viewDepth)
{
    float c0 = gCascadeSplits.x;
    float c1 = gCascadeSplits.y;
    float c2 = gCascadeSplits.z;
    if (viewDepth >= c2)
    {
        return 1.0f;
    }

    float nLenSq = dot(worldNormal, worldNormal);
    float3 N = (nLenSq > 1.0e-6f) ? (worldNormal * rsqrt(nLenSq)) : float3(0.0f, 0.0f, 0.0f);
    float3 L = -gSunDirWorld.xyz;
    float sinTheta = saturate(1.0f - saturate(dot(N, L)));

    float blend0Start = max(0.0f, c0 * 0.85f);
    float blend1Start = max(c0, c1 * 0.85f);
    float vis = 1.0f;

    if (viewDepth < blend0Start)
    {
        vis = SampleCascadePcf9(0u, worldPos, N, sinTheta);
    }
    else if (viewDepth < c0)
    {
        float v0 = SampleCascadePcf9(0u, worldPos, N, sinTheta);
        float v1 = SampleCascadePcf9(1u, worldPos, N, sinTheta);
        float t = saturate((viewDepth - blend0Start) / max(1.0e-4f, c0 - blend0Start));
        vis = lerp(v0, v1, t);
    }
    else if (viewDepth < blend1Start)
    {
        vis = SampleCascadePcf9(1u, worldPos, N, sinTheta);
    }
    else if (viewDepth < c1)
    {
        float v1 = SampleCascadePcf9(1u, worldPos, N, sinTheta);
        float v2 = SampleCascadePcf9(2u, worldPos, N, sinTheta);
        float t = saturate((viewDepth - blend1Start) / max(1.0e-4f, c1 - blend1Start));
        vis = lerp(v1, v2, t);
    }
    else
    {
        vis = SampleCascadePcf9(2u, worldPos, N, sinTheta);
    }

    // Smooth fade-out near Cascade 2 far boundary (fadeStart ~ 0.88*c2 to c2) so shadows never pop.
    float fadeStart = gCascadeSplits.w;
    if (viewDepth > fadeStart)
    {
        float fadeT = saturate((viewDepth - fadeStart) / max(1.0e-4f, c2 - fadeStart));
        vis = lerp(vis, 1.0f, fadeT);
    }

#ifndef BW_SHADOW_PASS_SHADER
    if (gRotorShadowInfo.x > 0u)
    {
        float rotorVis = EvaluateRotorDiscShadows(worldPos, gSunDirWorld.xyz);
        if (viewDepth > fadeStart)
        {
            float fadeT = saturate((viewDepth - fadeStart) / max(1.0e-4f, c2 - fadeStart));
            rotorVis = lerp(rotorVis, 1.0f, fadeT);
        }
        vis = min(vis, rotorVis);
    }
#endif

    return vis;
}

// Deterministic integer lattice hash mapping 2D integer cell to exact zero-mean [-1, +1].
float TerrainHash21(int2 cell)
{
    uint ux = asuint(cell.x);
    uint uy = asuint(cell.y);
    uint h = ux * 374761393u + uy * 668265263u;
    h = (h ^ (h >> 13u)) * 1274126177u;
    h = h ^ (h >> 16u);
    return ((float)(h & 0x00FFFFFFu) * (1.0f / 8388607.5f)) - 1.0f;
}

// 2D C2 quintic value noise with exact analytical gradient:
// returns float3(zero-mean value in [-1, 1], dValue/dx, dValue/dy).
float3 TerrainValueNoise2D(float2 p)
{
    float2 fl = floor(p);
    float2 f = p - fl;
    int2 cell = int2((int)fl.x, (int)fl.y);

    float a = TerrainHash21(cell + int2(0, 0));
    float b = TerrainHash21(cell + int2(1, 0));
    float c = TerrainHash21(cell + int2(0, 1));
    float d = TerrainHash21(cell + int2(1, 1));

    float2 u = f * f * f * (f * (f * 6.0f - 15.0f) + 10.0f);
    float2 du = 30.0f * f * f * (f * (f - 2.0f) + 1.0f);

    float k0 = a;
    float k1 = b - a;
    float k2 = c - a;
    float k3 = a - b - c + d;

    float val = k0 + k1 * u.x + k2 * u.y + k3 * u.x * u.y;
    float ddx = du.x * (k1 + k3 * u.y);
    float ddy = du.y * (k2 + k3 * u.x);
    return float3(val, ddx, ddy);
}

// World-space procedural terrain micro-detail (SoA Z-up ground plane: worldPos.xy, normal Z).
// Preserves mean brightness (zero-mean multi-octave noise), fades smoothly with camera distance,
// and applies per-octave Nyquist attenuation from screen-space world XY derivatives to prevent
// grazing-angle and camera-motion shimmering.
float3 ApplyTerrainMicroDetail(float3 colorRgb, float3 worldPos, float3 worldNormal, bool hasNormal, float sunVis)
{
    // Compute world-space pixel footprint in uniform control flow before any per-pixel early return.
    float2 dWorldDx = ddx(worldPos.xy);
    float2 dWorldDy = ddy(worldPos.xy);
    float footprint = max(length(dWorldDx), length(dWorldDy));

    float nLenSq = dot(worldNormal, worldNormal);
    bool validNormal = hasNormal && (nLenSq > 1.0e-6f);
    float3 unitNormal = validNormal ? (worldNormal * rsqrt(nLenSq)) : float3(0.0f, 0.0f, 1.0f);

    // Attenuate planar XY projection on steep vertical cliffs where abs(unitNormal.z) -> 0.
    float slopeWeight = hasNormal ? (validNormal ? smoothstep(0.15f, 0.50f, abs(unitNormal.z)) : 0.0f) : 1.0f;

    float camDist = distance(gCameraWorldPos.xyz, worldPos);
    float fadeStart = gTerrainFadeParams.x;
    float fadeEnd = gTerrainFadeParams.y;
    float distFade = (fadeEnd > fadeStart + 1.0e-4f)
        ? (1.0f - smoothstep(fadeStart, fadeEnd, camDist))
        : ((camDist <= fadeStart) ? 1.0f : 0.0f);

    float fade = distFade * slopeWeight;
    if (fade <= 1.0e-4f)
    {
        return colorRgb;
    }

    float baseFreq = gTerrainParams.z;
    float nyq0 = 1.0f - smoothstep(0.15f, 0.65f, footprint * baseFreq);
    float nyq1 = 1.0f - smoothstep(0.15f, 0.65f, footprint * (baseFreq * 2.13f));
    float nyq2 = 1.0f - smoothstep(0.15f, 0.65f, footprint * (baseFreq * 4.51f));
    if (nyq0 <= 1.0e-4f)
    {
        return colorRgb;
    }

    float2 p0 = worldPos.xy * baseFreq;

    // 3 rotated octaves (exact 3-4-5 orthonormal rotations to avoid axis-aligned grid artifacts),
    // each attenuated independently by its Nyquist footprint factor.
    float3 n0 = TerrainValueNoise2D(p0);
    float detail = 0.55f * nyq0 * n0.x;
    float2 grad = 0.55f * nyq0 * n0.yz;

    if (nyq1 > 1.0e-4f)
    {
        float2 q1 = float2(0.8f * p0.x - 0.6f * p0.y, 0.6f * p0.x + 0.8f * p0.y) * 2.13f;
        float3 n1 = TerrainValueNoise2D(q1);
        float2 g1 = float2(0.8f * n1.y + 0.6f * n1.z, -0.6f * n1.y + 0.8f * n1.z);
        detail += 0.30f * nyq1 * n1.x;
        grad += 0.45f * nyq1 * g1;
    }

    if (nyq2 > 1.0e-4f)
    {
        float2 q2 = float2(0.6f * p0.x + 0.8f * p0.y, -0.8f * p0.x + 0.6f * p0.y) * 4.51f;
        float3 n2 = TerrainValueNoise2D(q2);
        float2 g2 = float2(0.6f * n2.y - 0.8f * n2.z, 0.8f * n2.y + 0.6f * n2.z);
        detail += 0.15f * nyq2 * n2.x;
        grad += 0.35f * nyq2 * g2;
    }

    // Zero-mean micro-albedo contrast modulation preserving 2002 terrain luminance & palette.
    float albedoMod = 1.0f + detail * gTerrainParams.x * fade;

    // Subtle tangent-plane procedural micro-normal directional sun lighting modulation.
    // Projecting perturbedNormal onto the tangent plane perpendicular to unitNormal yields an
    // exact odd (zero-mean) bounded tilt vector so average terrain luminance never drifts darker.
    float normalMod = 1.0f;
    float sunLenSq = dot(gSunDirWorld.xyz, gSunDirWorld.xyz);
    if (gTerrainParams.y > 1.0e-4f && sunLenSq > 1.0e-6f && sunVis > 1.0e-4f)
    {
        float3 L = -gSunDirWorld.xyz * rsqrt(sunLenSq);
        float baseNdotL = max(0.0f, dot(unitNormal, L));
        float litWeight = smoothstep(0.0f, 0.20f, baseNdotL) * saturate(sunVis);
        if (litWeight > 1.0e-4f)
        {
            float3 rawGrad3 = float3(grad.x, grad.y, 0.0f);
            float3 tangentPerturb = rawGrad3 - unitNormal * dot(rawGrad3, unitNormal);
            float3 perturbedNormal = normalize(unitNormal - tangentPerturb * (gTerrainParams.y * fade));
            float3 tangentTilt = perturbedNormal - unitNormal * dot(perturbedNormal, unitNormal);
            normalMod = 1.0f + dot(tangentTilt, L) * litWeight;
        }
    }

    return saturate(colorRgb * max(0.0f, albedoMod * normalMod));
}

#ifndef BW_SHADOW_PASS_SHADER
float3 ComputeDynamicLightsContribution(float3 worldPos, float3 worldNormal, bool hasNormal)
{
    uint count = min(gDynLightInfo.x, 32u);
    if (count == 0u || (gDynLightInfo.y & DYN_LIGHT_FLAG_ENABLED) == 0u)
    {
        return float3(0.0f, 0.0f, 0.0f);
    }

    float nLenSq = dot(worldNormal, worldNormal);
    float3 N = (hasNormal && nLenSq > 1.0e-6f) ? (worldNormal * rsqrt(nLenSq)) : float3(0.0f, 0.0f, 1.0f);
    float3 accum = float3(0.0f, 0.0f, 0.0f);

    [loop]
    for (uint li = 0u; li < count; ++li)
    {
        float4 pr = gDynLightPosRadius[li];
        float3 toLight = pr.xyz - worldPos;
        float distSq = dot(toLight, toLight);
        float radius = max(pr.w, 1.0e-4f);
        if (distSq >= radius * radius)
        {
            continue;
        }

        float dist = sqrt(max(distSq, 1.0e-8f));
        float falloff = 1.0f - saturate(dist / radius);
        float atten = falloff * falloff;

        float3 L = toLight / dist;
        // Gentle wrapped Lambert so grazing vehicle/building faces still catch nearby lights.
        float ndotl = 0.35f + 0.65f * saturate(dot(N, L));

        float4 dc = gDynLightDirConeCos[li];
        if (dc.w > -1.5f)
        {
            float cosAngle = dot(-L, dc.xyz);
            float innerCos = lerp(dc.w, 1.0f, 0.35f);
            float spotAtten = smoothstep(dc.w, max(dc.w + 0.02f, innerCos), cosAngle);
            atten *= spotAtten;
        }

        float4 ci = gDynLightColorIntensity[li];
        accum += ci.rgb * (ci.w * atten * ndotl);
    }

    return accum;
}
#endif

#if defined(BW_PBR_PIXEL_SHADER) || (defined(BW_INST_MESH_SHADER) && defined(BW_INST_MESH_PS)) || (defined(BW_SKINNED_CHAR_SHADER) && defined(BW_SKINNED_CHAR_PS))
static const float PBR_PI = 3.14159265359f;

float3 PbrSrgbToLinear(float3 c)
{
    return pow(max(c, 0.0f), 2.2f);
}

float3 PbrLinearToSrgb(float3 c)
{
    return pow(saturate(c), 1.0f / 2.2f);
}

float PbrDistributionGGX(float NdotH, float rough)
{
    float a = rough * rough;
    float a2 = a * a;
    float denom = NdotH * NdotH * (a2 - 1.0f) + 1.0f;
    return a2 / max(PBR_PI * denom * denom, 1.0e-6f);
}

float PbrGeometrySchlickGGX(float NdotX, float rough)
{
    float r = rough + 1.0f;
    float k = (r * r) * 0.125f;
    return NdotX / max(NdotX * (1.0f - k) + k, 1.0e-6f);
}

float PbrGeometrySmith(float NdotV, float NdotL, float rough)
{
    return PbrGeometrySchlickGGX(NdotV, rough) * PbrGeometrySchlickGGX(NdotL, rough);
}

float3 PbrFresnelSchlick(float cosTheta, float3 F0)
{
    return F0 + (1.0f - F0) * pow(saturate(1.0f - cosTheta), 5.0f);
}

float3 PbrEvalCookTorrance(float3 N, float3 V, float3 L, float3 albedoLin, float rough, float metal, float3 F0)
{
    float NdotL = saturate(dot(N, L));
    if (NdotL <= 1.0e-5f)
    {
        return float3(0.0f, 0.0f, 0.0f);
    }
    float NdotV = max(dot(N, V), 1.0e-4f);
    float3 H = normalize(V + L);
    float NdotH = saturate(dot(N, H));
    float HdotV = saturate(dot(H, V));

    float D = PbrDistributionGGX(NdotH, rough);
    float G = PbrGeometrySmith(NdotV, NdotL, rough);
    float3 F = PbrFresnelSchlick(HdotV, F0);

    float3 spec = (D * G * F) / max(4.0f * NdotV * NdotL, 1.0e-4f);
    float3 kD = (1.0f - F) * (1.0f - metal);
    return (kD * albedoLin / PBR_PI + spec) * NdotL;
}

float3x3 PbrCotangentFrameD3D11(float3 N, float3 p, float2 uv)
{
    // D3D11 screen-space ddy points downward (+V image axis), so swap cross order vs OpenGL
    // to yield T = +dP/du and B = +dP/dv matching our WebGL2 authoring viewer convention.
    float3 dp1 = ddx(p);
    float3 dp2 = ddy(p);
    float2 duv1 = ddx(uv);
    float2 duv2 = ddy(uv);

    float3 dp2perp = cross(N, dp2);
    float3 dp1perp = cross(dp1, N);
    float3 T = dp2perp * duv1.x + dp1perp * duv2.x;
    float3 B = dp2perp * duv1.y + dp1perp * duv2.y;
    float maxSq = max(dot(T, T), dot(B, B));
    if (maxSq <= 1.0e-12f)
    {
        float3 up = (abs(N.z) < 0.99f) ? float3(0.0f, 0.0f, 1.0f) : float3(1.0f, 0.0f, 0.0f);
        T = normalize(cross(up, N));
        B = cross(N, T);
        return float3x3(T, B, N);
    }
    float invmax = rsqrt(maxSq);
    return float3x3(T * invmax, B * invmax, N);
}
#endif

#if (defined(BW_INST_MESH_SHADER) && defined(BW_INST_MESH_PS)) || (defined(BW_SKINNED_CHAR_SHADER) && defined(BW_SKINNED_CHAR_PS))
static const float kBayer4x4Matrix[16] = {
     0.0f,  8.0f,  2.0f, 10.0f,
    12.0f,  4.0f, 14.0f,  6.0f,
     3.0f, 11.0f,  1.0f,  9.0f,
    15.0f,  7.0f, 13.0f,  5.0f
};

float Bayer4x4Threshold(float2 svPosXy)
{
    uint2 p = uint2(svPosXy) & uint2(3u, 3u);
    return (kBayer4x4Matrix[(p.y << 2u) | p.x] + 0.5f) * (1.0f / 16.0f);
}
#endif

#if !defined(BW_GRASS_SHADER) && !defined(BW_INST_MESH_SHADER) && !defined(BW_SKINNED_CHAR_SHADER)
float4 FfpPSMain(VSOut i) : SV_Target
{
    float4 current = i.diffuse;
    bool csmActive             = (gCsmFlags.x & CSM_FLAG_ACTIVE) != 0u;
    bool isTerrainDraw         = (gCsmFlags.x & CSM_FLAG_IS_TERRAIN_DRAW) != 0u;
    bool isTransformed2D       = (gCsmFlags.x & CSM_FLAG_IS_TRANSFORMED_2D) != 0u;
    bool microDetailEnable     = (gCsmFlags.x & CSM_FLAG_MICRO_DETAIL_ENABLE) != 0u;
    bool dynamicLightsEligible = (gCsmFlags.x & CSM_FLAG_DYNAMIC_LIGHTS_ELIGIBLE) != 0u;
    bool hasNormal             = (gCsmFlags.y != 0u);
    bool stage1IsModulate2X = (gStage1.x == 5u);
    bool bypassStage1Blob   = csmActive && isTerrainDraw && stage1IsModulate2X;

    // Stage 0
    if (gStage0.x != 1u) // != D3DTOP_DISABLE
    {
        float2 uvS0 = ((gStage0.w & 1u) != 0u) ? i.uv1 : i.uv0;
        bool hasTex0 = (gStage0Alpha.w != 0u);
        float4 tex0 = hasTex0 ? gTex0.Sample(gSamp0, uvS0) : float4(1.0f, 1.0f, 1.0f, 1.0f);

        bool colorSkip = (!hasTex0) && StageOpUsesTexture(gStage0.x, gStage0.y, gStage0.z);
        bool alphaSkip = (!hasTex0) && StageOpUsesTexture(gStage0Alpha.x, gStage0Alpha.y, gStage0Alpha.z);

        float3 nextRgb = current.rgb;
        float nextA = current.a;

        if (!colorSkip)
        {
            float4 ca1 = ResolveTexArg(gStage0.y, current, i.diffuse, i.specular, tex0, gTextureFactor);
            float4 ca2 = ResolveTexArg(gStage0.z, current, i.diffuse, i.specular, tex0, gTextureFactor);
            nextRgb = ApplyTexOp(gStage0.x, ca1, ca2, current, i.diffuse, tex0, gTextureFactor).rgb;
        }
        if (gStage0Alpha.x != 1u && !alphaSkip)
        {
            float4 aa1 = ResolveTexArg(gStage0Alpha.y, current, i.diffuse, i.specular, tex0, gTextureFactor);
            float4 aa2 = ResolveTexArg(gStage0Alpha.z, current, i.diffuse, i.specular, tex0, gTextureFactor);
            nextA = ApplyTexOp(gStage0Alpha.x, aa1, aa2, current, i.diffuse, tex0, gTextureFactor).a;
        }
        current = float4(nextRgb, nextA);

        // Stage 1 (only runs when Stage 0 COLOROP is active, not disabled by missing texture,
        // and not bypassed by Mission CSM replacing stock 128x128 MODULATE2X blob shadows)
        if (!colorSkip && gStage1.x != 1u && !bypassStage1Blob)
        {
            float2 uvS1 = ((gStage1.w & 1u) != 0u) ? i.uv1 : i.uv0;
            bool hasTex1 = (gStage1Alpha.w != 0u);
            float4 tex1 = hasTex1 ? gTex1.Sample(gSamp1, uvS1) : float4(1.0f, 1.0f, 1.0f, 1.0f);

            bool s1ColorSkip = (!hasTex1) && StageOpUsesTexture(gStage1.x, gStage1.y, gStage1.z);
            bool s1AlphaSkip = (!hasTex1) && StageOpUsesTexture(gStage1Alpha.x, gStage1Alpha.y, gStage1Alpha.z);

            float3 s1Rgb = current.rgb;
            float s1A = current.a;

            if (!s1ColorSkip)
            {
                float4 ca1 = ResolveTexArg(gStage1.y, current, i.diffuse, i.specular, tex1, gTextureFactor);
                float4 ca2 = ResolveTexArg(gStage1.z, current, i.diffuse, i.specular, tex1, gTextureFactor);
                s1Rgb = ApplyTexOp(gStage1.x, ca1, ca2, current, i.diffuse, tex1, gTextureFactor).rgb;
            }
            // Per D3D7 stage-disable cascade rules (f4), Stage 0 ALPHAOP == DISABLE blocks Stage 1 alpha.
            if (gStage0Alpha.x != 1u && gStage1Alpha.x != 1u && !s1AlphaSkip)
            {
                float4 aa1 = ResolveTexArg(gStage1Alpha.y, current, i.diffuse, i.specular, tex1, gTextureFactor);
                float4 aa2 = ResolveTexArg(gStage1Alpha.z, current, i.diffuse, i.specular, tex1, gTextureFactor);
                s1A = ApplyTexOp(gStage1Alpha.x, aa1, aa2, current, i.diffuse, tex1, gTextureFactor).a;
            }
            current = float4(s1Rgb, s1A);
        }
    }

    // Alpha test discard (before CSM sampling so discarded foliage pixels skip PCF taps)
    if (gPsFlags.x != 0u)
    {
        if (!EvaluateAlphaTest(current.a, gPsFogParams.w, gPsFlags.y))
        {
            discard;
        }
    }

    // Stage 5.6 world-space blast/fire ground scorch (strictly 3D Mission terrain, pre-CSM/lights/fog)
    uint blastFlags = asuint(gBlastMapParams.w);
    if (isTerrainDraw && !isTransformed2D &&
        (blastFlags & (BLAST_FLAG_ACTIVE | BLAST_FLAG_TERRAIN_SCORCH)) == (BLAST_FLAG_ACTIVE | BLAST_FLAG_TERRAIN_SCORCH) &&
        gBlastMapParams.x > 0.0f && gBlastMapParams.y > 0.0f && gBlastMapParams.z > 0.0f)
    {
        float2 maskUv = i.worldPos.xy * gBlastMapParams.xy;
        if (all(maskUv >= 0.0f) && all(maskUv <= 1.0f))
        {
            float rawBlast = gBlastMask.SampleLevel(gBlastMaskSamp, maskUv, 0.0f);
            if (rawBlast > 0.01f)
            {
                float grain0 = TerrainValueNoise2D(i.worldPos.xy * 2.4f).x;
                float grain1 = TerrainValueNoise2D(i.worldPos.xy * 6.7f + float2(11.3f, 5.7f)).x;
                float grain = (0.65f * grain0 + 0.35f * grain1) * 0.12f;
                float soot = smoothstep(0.12f, 0.82f, saturate(rawBlast + grain)) * gBlastMapParams.z * gBlastTune.z;
                float3 charColor = current.rgb * float3(0.28f, 0.25f, 0.22f);
                current.rgb = lerp(current.rgb, charColor, soot);
            }
        }
    }

    // 3-cascade PCF shadow darkening (ambient-preserving with gentle sky-occlusion) on Mission terrain and 3D objects
    float csmVis = 1.0f;
    if (csmActive && !isTransformed2D)
    {
        csmVis = ComputeCsmVisibility(i.worldPos, i.worldNormal, i.fogData.z);
        float strength = saturate(gShadowParams.x);
        if (i.ambientLight.w > 0.5f)
        {
            // HW-lit geometry: attenuate direct directional sun by strength and apply gentle
            // sky-occlusion dimming to ambient in shadow so high retail ambient (~0.5) still
            // produces crisp, rich shadows while preserving a clean non-zero ambient floor.
            float sunScale = lerp(1.0f - strength, 1.0f, csmVis);
            float ambientFactor = lerp(1.0f - saturate(strength * 0.45f), 1.0f, csmVis);
            float3 litTotal = saturate(i.ambientLight.rgb + i.directLight);
            float3 shadowedTotal = saturate(i.ambientLight.rgb * ambientFactor + i.directLight * sunScale);
            float3 shadowRatio = float3(
                (litTotal.r > 1.0e-4f) ? (shadowedTotal.r / litTotal.r) : 1.0f,
                (litTotal.g > 1.0e-4f) ? (shadowedTotal.g / litTotal.g) : 1.0f,
                (litTotal.b > 1.0e-4f) ? (shadowedTotal.b / litTotal.b) : 1.0f
            );
            current.rgb *= shadowRatio;
        }
        else
        {
            // Unlit / pre-lit terrain or vertices: deep contrast with a readable non-zero floor.
            float shadowFactor = lerp(1.0f - saturate(strength * 0.68f), 1.0f, csmVis);
            current.rgb *= shadowFactor;
        }
    }

    // LOD-independent world-space procedural terrain micro-detail (3D terrain only, never 2D UI/HUD)
    if (microDetailEnable && isTerrainDraw && !isTransformed2D)
    {
        current.rgb = ApplyTerrainMicroDetail(current.rgb, i.worldPos, i.worldNormal, hasNormal, csmVis);
    }

#ifndef BW_SHADOW_PASS_SHADER
    // Stage 4 dynamic point & spot lights (3D world draws only, excluded on HUD/RTT/unlit sprites,
    // applied before fog blend with ambient-aware night boost)
    if (dynamicLightsEligible && !isTransformed2D && gDynLightInfo.x > 0u)
    {
        float3 dynLight = ComputeDynamicLightsContribution(i.worldPos, i.worldNormal, hasNormal);
        float baseLum = dot(current.rgb, float3(0.299f, 0.587f, 0.114f));
        float3 surfaceAlbedo;
        if (i.ambientLight.w > 0.5f)
        {
            float3 hwLit = max(saturate(i.ambientLight.rgb + i.directLight), float3(0.25f, 0.25f, 0.25f));
            surfaceAlbedo = saturate(current.rgb / hwLit);
        }
        else
        {
            surfaceAlbedo = max(current.rgb, float3(0.35f, 0.35f, 0.35f) * (0.5f + 0.5f * saturate(current.rgb * 3.0f)));
        }
        float ambientBoost = lerp(1.35f, 0.55f, smoothstep(0.15f, 0.75f, baseLum));
        current.rgb = saturate(current.rgb + surfaceAlbedo * dynLight * (gDynLightParams.x * ambientBoost));
    }
#endif

    // Optional specular color add
    if (gPsExtra.x != 0u)
    {
        current.rgb = saturate(current.rgb + i.specular.rgb);
    }

    // Fog blend (table fog takes precedence over vertex fog when active)
    if (gPsFlags.z != 0u)
    {
        float fogFactor = 1.0f;
        if (gPsFlags.w != 0u)
        {
            fogFactor = ComputeFogEquation(gPsFlags.w, i.fogData.y, gPsFogParams.x, gPsFogParams.y, gPsFogParams.z);
        }
        else if (gPsExtra.y != 0u)
        {
            fogFactor = saturate(i.fogData.x);
        }
        current.rgb = lerp(gFogColor.rgb, current.rgb, fogFactor);
    }

    return current;
}

#ifdef BW_PBR_PIXEL_SHADER
static const uint PBR_FLAG_HAS_NORMAL        = 1u << 0;
static const uint PBR_FLAG_HAS_ORM           = 1u << 1;
static const uint PBR_FLAG_HAS_EMISSIVE      = 1u << 2;
static const uint PBR_FLAG_FLIP_NORMAL_Y     = 1u << 3;
static const uint PBR_FLAG_BC5_NORMAL        = 1u << 4;
static const uint PBR_FLAG_HAS_VERTEX_NORMAL = 1u << 5;
static const uint PBR_FLAG_WINDOW_PARALLAX   = 1u << 6;

float3 PbrEvalGlassSpecular(float3 N, float3 V, float3 L, float rough, float3 F0)
{
    float NdotL = saturate(dot(N, L));
    if (NdotL <= 1.0e-5f)
    {
        return float3(0.0f, 0.0f, 0.0f);
    }
    float NdotV = max(dot(N, V), 1.0e-4f);
    float3 H = normalize(V + L);
    float NdotH = saturate(dot(N, H));
    float HdotV = saturate(dot(H, V));

    float D = PbrDistributionGGX(NdotH, rough);
    float G = PbrGeometrySmith(NdotV, NdotL, rough);
    float3 F = PbrFresnelSchlick(HdotV, F0);
    return ((D * G * F) / max(4.0f * NdotV * NdotL, 1.0e-4f)) * NdotL;
}

float3 PbrWindowHash3(int3 cell)
{
    uint hx = asuint(cell.x) * 374761393u + asuint(cell.y) * 668265263u + asuint(cell.z) * 2147483647u;
    hx = (hx ^ (hx >> 13u)) * 1274126177u;
    hx = hx ^ (hx >> 16u);
    uint hy = hx * 1664525u + 1013904223u;
    uint hz = hy * 1664525u + 1013904223u;
    return float3(
        (float)(hx & 0x00FFFFFFu) * (1.0f / 16777215.0f),
        (float)(hy & 0x00FFFFFFu) * (1.0f / 16777215.0f),
        (float)(hz & 0x00FFFFFFu) * (1.0f / 16777215.0f)
    );
}

float4 PbrPSMain(VSOut i) : SV_Target
{
    const uint pbrFlags = gPbrFlags.x;
    const bool csmActive = (gCsmFlags.x & CSM_FLAG_ACTIVE) != 0u;
    const bool dynamicLightsEligible = (gCsmFlags.x & CSM_FLAG_DYNAMIC_LIGHTS_ELIGIBLE) != 0u;

    float2 uv = ((gStage0.w & 1u) != 0u) ? i.uv1 : i.uv0;

    // gTex0 is bound as *_SRGB so hardware decodes Albedo RGB directly to linear space.
    float4 albedoSample = gTex0.Sample(gSamp0, uv);
    float outAlpha = albedoSample.a * i.diffuse.a;

    // Alpha test discard before PBR + CSM sampling so cutout silhouettes stay razor crisp.
    if (gPsFlags.x != 0u)
    {
        if (!EvaluateAlphaTest(outAlpha, gPsFogParams.w, gPsFlags.y))
        {
            discard;
        }
    }

    // gTex0 is bound as *_SRGB so hardware decodes Albedo RGB directly to linear space.
    // For unlit draws (ambientLight.w <= 0.5), respect vertex diffuse tint as in FfpPSMain.
    const bool hwLit = (i.ambientLight.w > 0.5f);
    float3 albedoLin = hwLit ? albedoSample.rgb : (albedoSample.rgb * PbrSrgbToLinear(i.diffuse.rgb));

    // Base geometric normal (fallback to screen-space face normal if vertex normals absent).
    float nLenSq = dot(i.worldNormal, i.worldNormal);
    float3 geomN = ((pbrFlags & PBR_FLAG_HAS_VERTEX_NORMAL) != 0u && nLenSq > 1.0e-6f)
        ? (i.worldNormal * rsqrt(nLenSq))
        : normalize(cross(ddx(i.worldPos), ddy(i.worldPos)) + float3(0.0f, 0.0f, 1.0e-6f));
    float3 N = geomN;

    // Perturb normal via tangent-space Normal map (BC5 XY or RGBA8 XYZ) using screen-space TBN.
    if ((pbrFlags & PBR_FLAG_HAS_NORMAL) != 0u && gPbrMatParams.x > 1.0e-4f)
    {
        float3 mapN;
        if ((pbrFlags & PBR_FLAG_BC5_NORMAL) != 0u)
        {
            float2 nxy = gPbrNormal.Sample(gSamp0, uv).rg * 2.0f - 1.0f;
            float nz = sqrt(saturate(1.0f - dot(nxy, nxy)));
            mapN = float3(nxy, nz);
        }
        else
        {
            mapN = gPbrNormal.Sample(gSamp0, uv).rgb * 2.0f - 1.0f;
        }
        if ((pbrFlags & PBR_FLAG_FLIP_NORMAL_Y) != 0u)
        {
            mapN.y = -mapN.y;
        }
        mapN.xy *= gPbrMatParams.x;
        mapN = normalize(mapN);
        float3x3 tbn = PbrCotangentFrameD3D11(geomN, i.worldPos, uv);
        N = normalize(mul(mapN, tbn));
    }

    // Channel-packed ORM: R = AO, G = Roughness, B = Metallic, A = WindowMask (Stage 7).
    float ao = 1.0f;
    float rough = clamp(0.75f * gPbrMatParams.y, 0.04f, 1.0f);
    float metal = 0.0f;
    float windowAlpha = 0.0f;
    if ((pbrFlags & PBR_FLAG_HAS_ORM) != 0u)
    {
        float4 ormSample = gPbrOrm.Sample(gSamp0, uv);
        ao = lerp(1.0f, ormSample.r, gPbrMatParams.w);
        rough = clamp(ormSample.g * gPbrMatParams.y, 0.04f, 1.0f);
        metal = saturate(ormSample.b * gPbrMatParams.z);
        windowAlpha = ormSample.a;
    }

    // Dust-coated high-roughness dielectrics scatter incoherently rather than acting like smooth plastic
    // (F0 tapers from 0.04 on smooth surfaces to 0.015 on dusty matte paint; metallic F0 is unaffected).
    float dielectricF0 = lerp(0.04f, 0.015f, rough * rough);
    float3 F0 = lerp(float3(dielectricF0, dielectricF0, dielectricF0), albedoLin, metal);
    float3 toCam = gCameraWorldPos.xyz - i.worldPos;
    float camLenSq = dot(toCam, toCam);
    float3 V = (camLenSq > 1.0e-8f) ? (toCam * rsqrt(camLenSq)) : float3(0.0f, 0.0f, 1.0f);
    float NdotV = max(dot(N, V), 1.0e-4f);

    // 3-cascade PCF shadow visibility (uses geometric normal for clean bias).
    float csmVis = 1.0f;
    if (csmActive)
    {
        csmVis = ComputeCsmVisibility(i.worldPos, geomN, i.fogData.z);
    }
    float shadowStrength = csmActive ? saturate(gShadowParams.x) : 0.0f;
    float sunVis = lerp(1.0f - shadowStrength, 1.0f, csmVis);
    float skyOcc = lerp(1.0f - shadowStrength * 0.35f, 1.0f, csmVis);

    // Energy-matched FFP-parity lighting:
    // Vanilla FFP shades in gamma space as albedo_srgb * saturate(A + D * NdotL) (* 2 on MODULATE2X).
    // Linearizing A and D separately loses >50% energy because A^2.2 + D^2.2 << (A + D)^2.2,
    // and Cook-Torrance divides diffuse by PI. Computing sunRadiance = PI * ((A + D)^2.2 - A^2.2)
    // preserves exact 1:1 midtone parity with vanilla terrain/vehicles across day, night, bunker,
    // and editor lighting while keeping matte dusty surfaces free of plastic sheen.
    float stageMult = (gStage0.x == 5u) ? 2.0f : 1.0f; // D3DTOP_MODULATE2X
    float3 ambientSrgb = hwLit
        ? (max(i.ambientLight.rgb, 0.0f) * stageMult)
        : (gPbrSunAmbient.rgb * stageMult);
    float3 sunDiffSrgb = hwLit
        ? ((gPbrSunDiffuse.w > 0.5f)
            ? (gPbrSunDiffuse.rgb * gPbrMatTint.rgb * stageMult)
            : (max(i.directLight, 0.0f) * stageMult))
        : (gPbrSunDiffuse.rgb * stageMult);

    float3 sunAmbientLin = PbrSrgbToLinear(min(ambientSrgb, 1.08f));
    float3 peakLitLin = PbrSrgbToLinear(min(ambientSrgb + sunDiffSrgb, 1.12f));
    float3 sunDiffOnlyLin = PbrSrgbToLinear(min(sunDiffSrgb, 1.12f));
    float3 sunRadiance = PBR_PI * max(peakLitLin - sunAmbientLin, sunDiffOnlyLin);

    float3 Lsun = float3(0.45f, -0.55f, 0.70f);
    float sunLenSq = dot(gSunDirWorld.xyz, gSunDirWorld.xyz);
    if (sunLenSq > 1.0e-6f)
    {
        Lsun = -gSunDirWorld.xyz * rsqrt(sunLenSq);
    }

    float3 directLit = PbrEvalCookTorrance(N, V, Lsun, albedoLin, rough, metal, F0) *
                       sunRadiance * sunVis;

    // Stage 4 dynamic point & spot lights with full GGX diffuse + specular.
    float3 dynLit = float3(0.0f, 0.0f, 0.0f);
    if (dynamicLightsEligible && gDynLightInfo.x > 0u && (gDynLightInfo.y & DYN_LIGHT_FLAG_ENABLED) != 0u)
    {
        uint count = min(gDynLightInfo.x, 32u);
        [loop]
        for (uint li = 0u; li < count; ++li)
        {
            float4 pr = gDynLightPosRadius[li];
            float3 toLight = pr.xyz - i.worldPos;
            float distSq = dot(toLight, toLight);
            float radius = max(pr.w, 1.0e-4f);
            if (distSq >= radius * radius)
            {
                continue;
            }
            float dist = sqrt(max(distSq, 1.0e-8f));
            float falloff = 1.0f - saturate(dist / radius);
            float atten = falloff * falloff;
            float3 L = toLight / dist;

            float4 dc = gDynLightDirConeCos[li];
            if (dc.w > -1.5f)
            {
                float cosAngle = dot(-L, dc.xyz);
                float innerCos = lerp(dc.w, 1.0f, 0.35f);
                atten *= smoothstep(dc.w, max(dc.w + 0.02f, innerCos), cosAngle);
            }

            float4 ci = gDynLightColorIntensity[li];
            float3 lightRad = PbrSrgbToLinear(ci.rgb) * (ci.w * atten * gDynLightParams.x * PBR_PI);
            dynLit += PbrEvalCookTorrance(N, V, L, albedoLin, rough, metal, F0) * lightRad;
        }
    }

    // Mission-calibrated hemisphere IBL (SoA is Z-up: N.z / R.z = vertical).
    // Mean of (skyCol, groundCol) equals sunAmbientLin for 1:1 FFP shadow-side parity;
    // restrained environment specular keeps high-roughness dusty paint strictly matte.
    float3 fogLin = PbrSrgbToLinear(gFogColor.rgb);
    float3 skyCol = sunAmbientLin * 1.25f + fogLin * 0.08f;
    float3 groundCol = sunAmbientLin * 0.75f;
    float3 hemiDiff = lerp(groundCol, skyCol, N.z * 0.5f + 0.5f);

    float3 R = reflect(-V, N);
    float3 hemiSpec = lerp(groundCol, skyCol * 1.15f, saturate(R.z * 0.5f + 0.5f));
    float3 F90 = max(float3(1.0f - rough, 1.0f - rough, 1.0f - rough), F0);
    float3 F_env = lerp(F0, F90, pow(saturate(1.0f - NdotV), 5.0f));
    float3 kD_env = (1.0f - F_env) * (1.0f - metal);
    float specAtten = lerp(0.85f, 0.04f, rough * rough);
    float3 ambientLit = (kD_env * albedoLin * hemiDiff + hemiSpec * F_env * specAtten) *
                        (ao * skyOcc * gPbrSunAmbient.w);

    float3 emissiveLin = float3(0.0f, 0.0f, 0.0f);
    if ((pbrFlags & PBR_FLAG_HAS_EMISSIVE) != 0u)
    {
        emissiveLin = gPbrEmissive.Sample(gSamp0, uv).rgb * gPbrMatTint.w;
    }

    // Soft highlight roll-off (preserves midtone parity with FFP terrain while preventing harsh clipping).
    float3 linearCol = directLit + dynLit + ambientLit + emissiveLin;

    // Stage 7 Building Recessed Window Parallax (analytical world-space room + Fresnel glass).
    // Strictly gated on PBR_FLAG_WINDOW_PARALLAX, PBR_FLAG_HAS_ORM, and orm.a > 0.08 so
    // vehicles and non-window wall/frame/roof pixels incur zero cost and zero pixel change.
    if ((pbrFlags & PBR_FLAG_WINDOW_PARALLAX) != 0u &&
        (pbrFlags & PBR_FLAG_HAS_ORM) != 0u &&
        windowAlpha > 0.08f)
    {
        float winMask = smoothstep(0.15f, 0.55f, windowAlpha);

        // Build orthonormal world-space wall frame (W_right, W_up, W_in) from geomN.
        // Never shifts atlas UV (zero UV-atlas bleeding on packed building sheets).
        float3 W_in = -geomN;
        float3 worldUp = (abs(geomN.z) < 0.95f) ? float3(0.0f, 0.0f, 1.0f) : float3(1.0f, 0.0f, 0.0f);
        float3 W_right = normalize(cross(worldUp, geomN));
        float3 W_up = normalize(cross(geomN, W_right));

        // Project inward view ray D = -V into wall frame with safe dz clamp.
        float3 D = -V;
        float dx = dot(D, W_right);
        float dy = dot(D, W_up);
        float dz = max(dot(D, W_in), 0.12f);

        float winDepth = max(gPbrWindowParams.x, 0.2f);
        float roomSize = max(gPbrWindowParams.y, 1.0f);
        float glassRough = clamp(gPbrWindowParams.z, 0.04f, 0.50f);
        float nightGlow = max(gPbrWindowParams.w, 0.0f);

        // Analytical world-space room grid aligned to the wall plane (biased inward along W_in
        // to avoid floating-point cell flicker on axis-aligned walls at integer multiples).
        float coordU = dot(i.worldPos, W_right) / roomSize;
        float coordV = dot(i.worldPos, W_up) / roomSize;
        float u = frac(coordU);
        float v = frac(coordV);
        int3 roomCell = int3(
            (int)floor(coordU),
            (int)floor(coordV),
            (int)floor((dot(i.worldPos, W_in) + 0.25f * roomSize) / roomSize)
        );
        float3 cellSeed = PbrWindowHash3(roomCell);

        // Analytical ray-box intersection inside normalized room [0,1] x [0,1] x [0, depthRatio].
        float depthRatio = winDepth / roomSize;
        float tBack = depthRatio / dz;
        float tSide = (dx > 1.0e-5f) ? ((1.0f - u) / dx) : ((dx < -1.0e-5f) ? (-u / dx) : 1.0e6f);
        float tVert = (dy > 1.0e-5f) ? ((1.0f - v) / dy) : ((dy < -1.0e-5f) ? (-v / dy) : 1.0e6f);
        float tHit = min(tBack, min(tSide, tVert));

        float3 hitP = float3(saturate(u + dx * tHit), saturate(v + dy * tHit), dz * tHit);
        float hitDepthM = hitP.z * roomSize;
        float depthFrac = saturate(hitDepthM / winDepth);

        // Muted dusty post-apocalyptic interior palette varied per room cell.
        float3 coolPlaster = float3(0.085f, 0.092f, 0.098f);
        float3 warmPlaster = float3(0.115f, 0.100f, 0.082f);
        float3 roomBase = lerp(coolPlaster, warmPlaster, cellSeed.x) * lerp(0.80f, 1.18f, cellSeed.y);

        float3 interiorCol = roomBase;
        float roomCornerAo = 1.0f;
        if (tBack <= tSide && tBack <= tVert)
        {
            // Back wall: depth-darkened plaster with subtle wainscot and recessed doorway/partition band.
            float wainscot = lerp(0.70f, 1.0f, smoothstep(0.24f, 0.30f, hitP.y));
            float doorCenter = 0.28f + 0.44f * cellSeed.y;
            float inDoorX = 1.0f - smoothstep(0.12f, 0.17f, abs(hitP.x - doorCenter));
            float inDoorY = 1.0f - smoothstep(0.68f, 0.74f, hitP.y);
            float doorDark = lerp(1.0f, 0.48f, inDoorX * inDoorY);
            interiorCol = roomBase * (0.82f * wainscot * doorDark);

            float cU = smoothstep(0.0f, 0.14f, hitP.x) * smoothstep(1.0f, 0.86f, hitP.x);
            float cV = smoothstep(0.0f, 0.14f, hitP.y) * smoothstep(1.0f, 0.86f, hitP.y);
            roomCornerAo = lerp(0.68f, 1.0f, cU * cV);
        }
        else if (tVert <= tSide)
        {
            if (dy < 0.0f)
            {
                // Floor: darker dusty concrete/timber with subtle plank bands.
                float plank = lerp(0.86f, 1.06f, smoothstep(0.15f, 0.85f, frac(hitP.x * 4.0f)));
                interiorCol = roomBase * (0.50f * plank);
            }
            else
            {
                // Ceiling: lighter dusty plaster with subtle beam strip at mid-depth.
                float beam = 1.0f - 0.18f * smoothstep(0.40f, 0.46f, depthFrac) *
                                    (1.0f - smoothstep(0.54f, 0.60f, depthFrac));
                interiorCol = roomBase * (1.38f * beam);
            }
            float cU = smoothstep(0.0f, 0.14f, hitP.x) * smoothstep(1.0f, 0.86f, hitP.x);
            float cD = smoothstep(1.0f, 0.82f, depthFrac);
            roomCornerAo = lerp(0.72f, 1.0f, cU * cD);
        }
        else
        {
            // Left / right side wall: mid-tone plaster with directional asymmetry and wainscot.
            float sideShade = (dx > 0.0f) ? 0.98f : 0.82f;
            float wainscot = lerp(0.72f, 1.0f, smoothstep(0.22f, 0.28f, hitP.y));
            interiorCol = roomBase * (sideShade * wainscot);

            float cV = smoothstep(0.0f, 0.14f, hitP.y) * smoothstep(1.0f, 0.86f, hitP.y);
            float cD = smoothstep(1.0f, 0.82f, depthFrac);
            roomCornerAo = lerp(0.72f, 1.0f, cV * cD);
        }

        // Depth falloff, ~0.20 m recessed jamb/sill shadow, and frame border AO.
        float depthFade = lerp(1.0f, 0.34f, depthFrac);
        float jambDepth = min(0.22f, winDepth * 0.35f);
        float jambMask = 1.0f - smoothstep(jambDepth * 0.55f, jambDepth, hitDepthM);
        float jambAo = lerp(1.0f, 0.50f, jambMask);
        float edgeAo = lerp(0.58f, 1.0f, smoothstep(0.15f, 0.85f, windowAlpha));

        // Per-object Fog-of-War / material tint attenuation in linear space.
        float3 fowLin = hwLit ? PbrSrgbToLinear(saturate(gPbrMatTint.rgb)) : float3(1.0f, 1.0f, 1.0f);

        float sunNdotW = saturate(dot(geomN, Lsun));
        float3 interiorEnv = sunAmbientLin * (0.95f * skyOcc) +
                             sunRadiance * (0.08f * sunNdotW * sunVis / PBR_PI);
        float3 interiorLit = interiorCol * (depthFade * jambAo * roomCornerAo * edgeAo) * interiorEnv;

        // Restrained warm interior glow only when un-tinted scene sun/ambient luminance is low
        // (dusk/night missions), attenuated by per-object FoW so daytime Fog of War never triggers
        // false night lights and night glow never leaks through FoW or shroud.
        float3 sceneAmbSrgb = gPbrSunAmbient.rgb * stageMult;
        float3 sceneSunSrgb = ((!hwLit || gPbrSunDiffuse.w > 0.5f)
            ? gPbrSunDiffuse.rgb
            : max(i.directLight, 0.0f)) * stageMult;
        float3 sceneAmbLin = PbrSrgbToLinear(min(sceneAmbSrgb, 1.08f));
        float3 sceneSunLin = PbrSrgbToLinear(min(sceneSunSrgb, 1.12f));
        float sunLuma = dot(sceneAmbLin + sceneSunLin * 0.65f, float3(0.2126f, 0.7152f, 0.0722f));
        float nightFactor = smoothstep(0.32f, 0.08f, sunLuma);
        float roomLitMask = smoothstep(0.58f, 0.72f, cellSeed.z);
        float glowStrength = nightGlow * nightFactor * roomLitMask;
        if (glowStrength > 1.0e-4f)
        {
            float3 warmLamp = float3(1.0f, 0.68f, 0.34f);
            float lampFalloff = lerp(0.55f, 1.15f, smoothstep(0.15f, 0.85f, hitP.y)) *
                                lerp(0.65f, 1.0f, depthFrac);
            interiorLit += interiorCol * warmLamp * (glowStrength * lampFalloff * 2.2f) * fowLin;
        }

        // Physical outer glass Fresnel & specular (F0 = 0.04, subtle world-space glass waviness).
        float waveX = sin(dot(i.worldPos, W_right) * 3.1f + dot(i.worldPos, W_up) * 1.7f) * 0.018f;
        float waveY = cos(dot(i.worldPos, W_up) * 2.9f - dot(i.worldPos, W_right) * 1.3f) * 0.018f;
        float3 glassN = normalize(geomN + W_right * waveX + W_up * waveY);
        float glassNdotV = max(dot(glassN, V), 1.0e-4f);
        float3 F0_glass = float3(0.04f, 0.04f, 0.04f);
        float3 F_glass = PbrFresnelSchlick(glassNdotV, F0_glass);

        // Sky / horizon hemisphere IBL reflection on outer glass plane.
        float3 glassR = reflect(-V, glassN);
        float3 glassSkyCol = sunAmbientLin * 1.65f + fogLin * fowLin * 0.22f + sunDiffOnlyLin * 0.28f;
        float3 glassHorizonCol = sunAmbientLin * 1.15f + fogLin * fowLin * 0.35f;
        float3 glassGroundCol = sunAmbientLin * 0.48f;
        float3 glassEnvCol = (glassR.z >= 0.0f)
            ? lerp(glassHorizonCol, glassSkyCol, saturate(glassR.z * 1.6f))
            : lerp(glassHorizonCol, glassGroundCol, saturate(-glassR.z * 2.2f));
        float glassEnvAtten = lerp(1.0f, 0.28f, glassRough * glassRough);
        float3 glassSpec = glassEnvCol * F_glass * (glassEnvAtten * skyOcc * gPbrSunAmbient.w);

        // Direct sun Cook-Torrance specular (CSM-attenuated).
        glassSpec += PbrEvalGlassSpecular(glassN, V, Lsun, glassRough, F0_glass) * sunRadiance * sunVis;

        // Specular reflections from all 32 Stage 4 dynamic point & spot lights.
        if (dynamicLightsEligible && gDynLightInfo.x > 0u && (gDynLightInfo.y & DYN_LIGHT_FLAG_ENABLED) != 0u)
        {
            uint winLightCount = min(gDynLightInfo.x, 32u);
            [loop]
            for (uint wli = 0u; wli < winLightCount; ++wli)
            {
                float4 pr = gDynLightPosRadius[wli];
                float3 toLight = pr.xyz - i.worldPos;
                float distSq = dot(toLight, toLight);
                float radius = max(pr.w, 1.0e-4f);
                if (distSq >= radius * radius)
                {
                    continue;
                }
                float dist = sqrt(max(distSq, 1.0e-8f));
                float falloff = 1.0f - saturate(dist / radius);
                float atten = falloff * falloff;
                float3 L = toLight / dist;

                float4 dc = gDynLightDirConeCos[wli];
                if (dc.w > -1.5f)
                {
                    float cosAngle = dot(-L, dc.xyz);
                    float innerCos = lerp(dc.w, 1.0f, 0.35f);
                    atten *= smoothstep(dc.w, max(dc.w + 0.02f, innerCos), cosAngle);
                }

                float4 ci = gDynLightColorIntensity[wli];
                float3 lightRad = PbrSrgbToLinear(ci.rgb) * (ci.w * atten * gDynLightParams.x * PBR_PI);
                glassSpec += PbrEvalGlassSpecular(glassN, V, L, glassRough, F0_glass) * lightRad * fowLin;
            }
        }

        float3 windowLinear = interiorLit * (1.0f - F_glass) + glassSpec;
        linearCol = lerp(linearCol, windowLinear, winMask);
    }

    linearCol = linearCol / (1.0f + max(linearCol - 0.85f, 0.0f) * 0.50f);

    float3 outRgb = PbrLinearToSrgb(linearCol);

    // Apply Adaptive EXP2 / table / vertex fog identically to FfpPSMain.
    if (gPsFlags.z != 0u)
    {
        float fogFactor = 1.0f;
        if (gPsFlags.w != 0u)
        {
            fogFactor = ComputeFogEquation(gPsFlags.w, i.fogData.y, gPsFogParams.x, gPsFogParams.y, gPsFogParams.z);
        }
        else if (gPsExtra.y != 0u)
        {
            fogFactor = saturate(i.fogData.x);
        }
        outRgb = lerp(gFogColor.rgb, outRgb, fogFactor);
    }

    return float4(outRgb, saturate(outAlpha));
}
#endif
#elif defined(BW_GRASS_SHADER)
// ---------------------------------------------------------------------------
// Stage 5.5 Textured Curved 3D Post-Apocalyptic GPU Grass Shaders (SM 4.0/4.1)
// Reuses ComputeCsmVisibility (3-cascade PCF), ComputeDynamicLightsContribution
// (32-slot lights), ComputeFogEquation (Adaptive EXP2 Fog), and TerrainHash21.
// ---------------------------------------------------------------------------

static const uint GRASS_FLAG_CSM_ACTIVE     = 1u << 0;
static const uint GRASS_FLAG_DYNAMIC_LIGHTS = 1u << 1;
static const uint GRASS_FLAG_FOG_ENABLE     = 1u << 2;
static const uint GRASS_FLAG_INTERACTIVE    = 1u << 3;
static const uint GRASS_FLAG_RANGE_FOG      = 1u << 4;
static const uint GRASS_FLAG_HAS_ATLAS      = 1u << 5;

static const uint GRASS_BENDER_FLAG_PUSH    = 1u << 0;
static const uint GRASS_BENDER_FLAG_RUSTLE  = 1u << 1;

struct GrassVSOut
{
    float4 pos         : SV_Position;
    float3 worldPos    : TEXCOORD0;
    float3 worldNormal : TEXCOORD1;
    float3 tileAlbedo  : TEXCOORD2;
    float3 fowRgb      : TEXCOORD3;
    float4 bladeMeta   : TEXCOORD4; // x = heightT [0..1], y = dryness, z = wildFactor, w = shadeJitter
    float2 depthFog    : TEXCOORD5; // x = viewDepth, y = fogDist
    float4 uvData      : TEXCOORD6; // xy = atlasUv, zw = (localU, heightT)
};

#ifndef BW_GRASS_PS
uint GrassHashU32(uint x)
{
    x ^= x >> 16u;
    x *= 0x7FEB352Du;
    x ^= x >> 15u;
    x *= 0x846CA68Bu;
    x ^= x >> 16u;
    return x;
}

float GrassRand01(uint seed)
{
    return (float)(GrassHashU32(seed) & 0x00FFFFFFu) * (1.0f / 16777216.0f);
}

float GrassNoise01(float2 p)
{
    float2 fl = floor(p);
    float2 f = p - fl;
    int2 cell = int2((int)fl.x, (int)fl.y);

    float a = TerrainHash21(cell + int2(0, 0)) * 0.5f + 0.5f;
    float b = TerrainHash21(cell + int2(1, 0)) * 0.5f + 0.5f;
    float c = TerrainHash21(cell + int2(0, 1)) * 0.5f + 0.5f;
    float d = TerrainHash21(cell + int2(1, 1)) * 0.5f + 0.5f;

    float2 u = f * f * (3.0f - 2.0f * f);
    return lerp(lerp(a, b, u.x), lerp(c, d, u.x), u.y);
}

float3 RgbToHsvDeg(float3 c)
{
    float maxC = max(c.r, max(c.g, c.b));
    float minC = min(c.r, min(c.g, c.b));
    float delta = maxC - minC;
    float h = 0.0f;
    if (delta > 1.0e-5f)
    {
        if (maxC == c.r)
        {
            h = 60.0f * fmod(((c.g - c.b) / delta) + 6.0f, 6.0f);
        }
        else if (maxC == c.g)
        {
            h = 60.0f * (((c.b - c.r) / delta) + 2.0f);
        }
        else
        {
            h = 60.0f * (((c.r - c.g) / delta) + 4.0f);
        }
    }
    float s = (maxC > 1.0e-5f) ? (delta / maxC) : 0.0f;
    return float3(h, s, maxC);
}

// 12 vertices per frond card (2 stacked quads = 4 triangles: t = 0.0 -> 0.5 -> 1.0, side = -1 -> +1).
static const float2 kGrassCardVerts[12] =
{
    // Lower quad (2 triangles)
    float2(0.0f, -1.0f), // 0
    float2(0.0f,  1.0f), // 1
    float2(0.5f, -1.0f), // 2
    float2(0.0f,  1.0f), // 3
    float2(0.5f,  1.0f), // 4
    float2(0.5f, -1.0f), // 5
    // Upper quad (2 triangles)
    float2(0.5f, -1.0f), // 6
    float2(0.5f,  1.0f), // 7
    float2(1.0f, -1.0f), // 8
    float2(0.5f,  1.0f), // 9
    float2(1.0f,  1.0f), // 10
    float2(1.0f, -1.0f)  // 11
};

GrassVSOut GrassVSMain(uint vertexId : SV_VertexID, uint instanceId : SV_InstanceID)
{
    GrassVSOut o = (GrassVSOut)0;

    uint tuftsPerTri = max(gGrassCounts.x, 1u);
    uint triCount = gGrassCounts.y;
    uint triIdx = instanceId / tuftsPerTri;
    uint localIdx = instanceId - triIdx * tuftsPerTri;
    if (triIdx >= triCount)
    {
        return o;
    }

    int baseIdx = (int)(triIdx * 9u);
    float4 t0 = gGrassTris.Load(baseIdx + 0);
    float4 t1 = gGrassTris.Load(baseIdx + 1);
    float4 t2 = gGrassTris.Load(baseIdx + 2);
    float4 t3 = gGrassTris.Load(baseIdx + 3);
    float4 t4 = gGrassTris.Load(baseIdx + 4);
    float4 t5 = gGrassTris.Load(baseIdx + 5);
    float4 t6 = gGrassTris.Load(baseIdx + 6);
    float4 t7 = gGrassTris.Load(baseIdx + 7);
    float4 t8 = gGrassTris.Load(baseIdx + 8);

    float3 v0Pos = t0.xyz;
    float3 v1Pos = t3.xyz;
    float3 v2Pos = t6.xyz;

    // Deterministic world-locked seed independent of triangle draw order.
    float2 centroidXY = (v0Pos.xy + v1Pos.xy + v2Pos.xy) * (1.0f / 3.0f);
    uint hx = asuint((int)floor(centroidXY.x * 64.0f + 0.5f));
    uint hy = asuint((int)floor(centroidXY.y * 64.0f + 0.5f));
    uint hv = asuint((int)floor(v0Pos.x * 16.0f + 0.5f)) ^ (asuint((int)floor(v0Pos.y * 16.0f + 0.5f)) * 2654435761u);
    uint baseSeed = GrassHashU32(hx * 374761393u + hy * 668265263u + hv) ^ (localIdx * 2246822519u + 3266489917u);

    float r1 = GrassRand01(baseSeed + 1u);
    float r2 = GrassRand01(baseSeed + 2u);
    float spawnRand = GrassRand01(baseSeed + 3u);
    float yawRand = GrassRand01(baseSeed + 4u);
    float sizeRand = GrassRand01(baseSeed + 5u);
    float tiltRand = GrassRand01(baseSeed + 6u);
    float shadeJitter = GrassRand01(baseSeed + 29u);
    float variantRand = GrassRand01(baseSeed + 37u);

    // Square-root-folded uniform barycentric sampling over the triangle.
    float su = sqrt(r1);
    float b0 = 1.0f - su;
    float b1 = r2 * su;
    float b2 = 1.0f - b0 - b1;

    float3 baseWorldPos = v0Pos * b0 + v1Pos * b1 + v2Pos * b2;
    float3 rawNormal = t1.xyz * b0 + t4.xyz * b1 + t7.xyz * b2;
    float nLenSq = dot(rawNormal, rawNormal);
    float3 worldNormal = (nLenSq > 1.0e-6f) ? (rawNormal * rsqrt(nLenSq)) : float3(0.0f, 0.0f, 1.0f);
    float2 uv0 = float2(t0.w, t1.w) * b0 + float2(t3.w, t4.w) * b1 + float2(t6.w, t7.w) * b2;
    float3 fowRgb = t2.xyz * b0 + t5.xyz * b1 + t8.xyz * b2;

    // 2x near-camera density with smooth zero-pop-in near-to-mid thinning and far fade.
    float dist = length(baseWorldPos.xy - gGrassCameraPosTime.xy);
    float fadeStart = gGrassParams0.z;
    float fadeEnd = max(gGrassParams0.w, fadeStart + 0.5f);
    float nearBoostThin = lerp(1.0f, 0.50f, smoothstep(22.0f, 42.0f, dist));
    float densityThin = nearBoostThin * smoothstep(fadeEnd, fadeStart * 0.85f, dist);
    float heightFade = smoothstep(fadeEnd, fadeStart, dist);
    if (heightFade <= 0.01f || densityThin <= 0.005f)
    {
        return o;
    }

    // Steep slope / cliff fade.
    float slopeFade = smoothstep(0.68f, 0.84f, worldNormal.z);
    if (slopeFade <= 0.01f)
    {
        return o;
    }

    // Sample terrain stage-0 texture and classify via calibrated terrain.ubn HSV rules.
    float3 tileAlbedo = gTex0.SampleLevel(gSamp0, uv0, 0.0f).rgb;
    float3 hsv = RgbToHsvDeg(tileAlbedo);
    float H = hsv.x;
    float S = hsv.y;
    float V = hsv.z;

    float biomeDensity = 0.0f;
    float dryness = 0.25f;
    float biomeHeightScale = 1.0f;
    bool isCrackTuft = false;

    float patchNoise = GrassNoise01(baseWorldPos.xy * 0.18f);
    float crackPatchNoise = 0.65f * GrassNoise01(baseWorldPos.xy * 0.42f)
                          + 0.35f * GrassNoise01(baseWorldPos.xy * 1.15f + float2(13.7f, 7.3f));
    float wildNoise = GrassNoise01(baseWorldPos.xy * 0.28f + float2(37.3f, 19.1f));

    if (V < 0.04f)
    {
        biomeDensity = 0.0f;
    }
    else if (V > 0.56f && S < 0.14f)
    {
        // Snow / winter ice exclusion.
        biomeDensity = 0.0f;
    }
    else if (H >= 165.0f && H <= 260.0f && S > 0.15f)
    {
        // Flooded cyan mudflat exclusion (base_7.png).
        biomeDensity = 0.0f;
    }
    else if (H >= 43.0f && H <= 145.0f && S >= 0.22f && (tileAlbedo.g - tileAlbedo.b) >= 0.06f && V <= 0.58f)
    {
        // Lush / olive / moss grass (including retail base_1 R=0.34,G=0.34,B=0.16, H=60.8 deg).
        biomeDensity = 1.0f;
        dryness = lerp(0.05f, 0.25f, 1.0f - saturate((H - 43.0f) / 45.0f));
        biomeHeightScale = 1.0f;
    }
    else if (H >= 28.0f && H < 43.0f && S >= 0.25f && V <= 0.56f)
    {
        // Dry steppe / earth (base_9, base_12, erde).
        biomeDensity = 0.65f;
        dryness = 0.70f;
        biomeHeightScale = 0.90f;
    }
    else if ((V > 0.56f && S >= 0.25f) || (H < 27.0f && (tileAlbedo.r - tileAlbedo.g) >= 0.11f))
    {
        // Desert sand & redrock sparse scrub.
        biomeDensity = 0.14f * patchNoise;
        dryness = 0.90f;
        biomeHeightScale = 0.75f;
    }
    else if (S < 0.24f && V >= 0.16f && V <= 0.56f)
    {
        // Post-apocalyptic asphalt / concrete / stone crack tufts.
        biomeDensity = gGrassParams1.y * smoothstep(0.62f, 0.86f, crackPatchNoise);
        dryness = 0.65f;
        biomeHeightScale = lerp(0.60f, 0.85f, sizeRand);
        isCrackTuft = true;
    }

    // Stage 5.6 static baked crater dark-char fade and dynamic blast/fire cutout + singed rim.
    uint blastFlags = asuint(gBlastMapParams.w);
    if ((blastFlags & BLAST_FLAG_GRASS_CUTOUT) != 0u)
    {
        biomeDensity *= smoothstep(0.11f, 0.19f, V);
    }

    float blastSinge = 0.0f;
    if ((blastFlags & (BLAST_FLAG_ACTIVE | BLAST_FLAG_GRASS_CUTOUT)) == (BLAST_FLAG_ACTIVE | BLAST_FLAG_GRASS_CUTOUT) &&
        gBlastMapParams.x > 0.0f && gBlastMapParams.y > 0.0f)
    {
        float2 maskUv = baseWorldPos.xy * gBlastMapParams.xy;
        if (all(maskUv >= 0.0f) && all(maskUv <= 1.0f))
        {
            float rawBlast = gBlastMask.SampleLevel(gBlastMaskSamp, maskUv, 0.0f);
            float edgeJitter = (GrassNoise01(baseWorldPos.xy * 1.85f) - 0.5f) * 0.14f;
            float blast = saturate(rawBlast + edgeJitter * step(0.05f, rawBlast));
            if (blast >= gBlastTune.x)
            {
                return o;
            }
            blastSinge = smoothstep(gBlastTune.y, gBlastTune.x, blast);
        }
    }

    float finalDensity = saturate(biomeDensity * slopeFade * densityThin * (1.0f - 0.72f * blastSinge));
    if (finalDensity <= 0.005f || spawnRand > finalDensity)
    {
        return o;
    }

    // Smooth anti-pop-in height ramp as tufts approach their distance/biome cull threshold.
    float cullRamp = saturate((finalDensity - spawnRand) / 0.14f);
    if (cullRamp <= 0.005f)
    {
        return o;
    }

    // Wild-weed cluster variation (~12% taller dried clusters) + blast rim singe darkening.
    float wildFactor = smoothstep(0.72f, 0.88f, wildNoise);
    float wildHeightScale = lerp(1.0f, lerp(1.25f, 1.45f, sizeRand), wildFactor);
    dryness = saturate(dryness + 0.25f * wildFactor + 0.85f * blastSinge);
    tileAlbedo *= lerp(1.0f, 0.52f, blastSinge);

    // Curved 2-segment textured 3D frond rosette (36 verts: 3 cards x 12 verts = 4 tris/card).
    uint bladeIdx = min(vertexId / 12u, 2u);
    uint bladeVert = vertexId - bladeIdx * 12u;
    float2 bv = kGrassCardVerts[bladeVert];
    float t = bv.x;
    float side = bv.y;

    float bladeJitter = GrassRand01(baseSeed + 7u + bladeIdx * 17u);
    float bladeSizeJitter = GrassRand01(baseSeed + 13u + bladeIdx * 31u);
    float mirrorRand = GrassRand01(baseSeed + 41u + bladeIdx * 19u);

    float tuftYaw = yawRand * 6.2831853f;
    float bladeAngle = tuftYaw + (float)bladeIdx * 2.0943951f + (bladeJitter - 0.5f) * 0.45f;
    float2 outDir = float2(cos(bladeAngle), sin(bladeAngle));
    float2 sideDir = float2(-outDir.y, outDir.x);

    float grassHeight = gGrassParams0.x;
    float finalHeight = grassHeight * heightFade * cullRamp * biomeHeightScale
                      * lerp(0.78f, 1.22f, sizeRand)
                      * wildHeightScale
                      * lerp(0.85f, 1.15f, bladeSizeJitter)
                      * lerp(1.0f, 0.35f, blastSinge);
    float halfWidth = finalHeight * 0.58f;

    // 2x2 botanical atlas cell selection by biome / wildness / crack-tuft.
    // 0=(0,0) meadow, 1=(1,0) wild, 2=(0,1) broadleaf weed, 3=(1,1) dry seedhead.
    uint cellIdx = 0u;
    if (wildFactor > 0.35f)
    {
        cellIdx = (variantRand < 0.65f) ? 3u : 1u;
    }
    else if (isCrackTuft)
    {
        if (variantRand < 0.55f)      cellIdx = 2u;
        else if (variantRand < 0.90f) cellIdx = 1u;
        else                          cellIdx = 3u;
    }
    else if (dryness > 0.50f)
    {
        if (variantRand < 0.40f)      cellIdx = 1u;
        else if (variantRand < 0.75f) cellIdx = 3u;
        else                          cellIdx = 0u;
    }
    else
    {
        if (variantRand < 0.45f)      cellIdx = 0u;
        else if (variantRand < 0.75f) cellIdx = 1u;
        else if (variantRand < 0.93f) cellIdx = 2u;
        else                          cellIdx = 3u;
    }

    float localU = (mirrorRand >= 0.5f) ? (0.5f - 0.5f * side) : (0.5f + 0.5f * side);
    float localV = 1.0f - t;
    float cellCol = (float)(cellIdx & 1u);
    float cellRow = (float)((cellIdx >> 1u) & 1u);
    float2 atlasUv = float2(cellCol * 0.5f + 0.002f, cellRow * 0.5f + 0.002f)
                   + float2(localU, localV) * 0.496f;

    // Outward rosette tilt (24..42 deg) + graceful upper arch for both RTS top-down and low 3D views.
    float fanLean = lerp(0.42f, 0.78f, tiltRand);
    float radialReach = finalHeight * (fanLean * t + 0.22f * t * t);
    float verticalRise = finalHeight * (t - 0.12f * t * t);

    // Pause-aware dual-wave world-space wind.
    float simTime = gGrassCameraPosTime.w;
    float windStrength = gGrassParams1.x;
    float wave1 = sin(dot(baseWorldPos.xy, float2(0.32f, 0.21f)) + simTime * 2.1f);
    float wave2 = sin(dot(baseWorldPos.xy, float2(-0.55f, 0.68f)) + simTime * 4.3f + tuftYaw);
    float2 windDisp = (float2(0.86f, 0.51f) * (0.14f * wave1 + 0.04f)
                     + float2(-0.45f, 0.89f) * (0.055f * wave2))
                    * (windStrength * finalHeight * t * t);

    // Stage 5.7 nearest-64 3D interactive bending:
    //   - Push (vehicles & grounded helicopter spin-up): length-preserving sin/cos rigid radial tilt
    //     + smooth rosette reorientation + terrain tangent-plane slope projection.
    //   - Rustle (moving infantry & helicopter rotor wash): multi-phase organic sway with bendZ = 0.
    float2 pushVec = float2(0.0f, 0.0f);
    float pushMaxW = 0.0f;
    float2 rustleXY = float2(0.0f, 0.0f);
    uint grassFlags = gGrassCounts.z;
    if ((grassFlags & GRASS_FLAG_INTERACTIVE) != 0u && gGrassBenderInfo.x > 0u)
    {
        uint benderCount = min(gGrassBenderInfo.x, 64u);
        [loop]
        for (uint bi = 0u; bi < benderCount; ++bi)
        {
            float4 pr = gGrassBenderPosRadius[bi];
            float3 delta = baseWorldPos - pr.xyz;
            float distSq = dot(delta, delta);
            float rad = max(pr.w, 1.0e-4f);
            if (distSq < rad * rad)
            {
                float bDist = sqrt(max(distSq, 1.0e-8f));
                float falloff = smoothstep(rad, 0.0f, bDist);
                float strength = gGrassBenderStrengthFlags[bi].x;
                uint bFlags = (uint)(gGrassBenderStrengthFlags[bi].y + 0.5f);
                float xyLenSq = dot(delta.xy, delta.xy);
                float2 pushDir = (xyLenSq > 1.0e-6f) ? (delta.xy * rsqrt(xyLenSq)) : outDir;

                bool isPush = ((bFlags & GRASS_BENDER_FLAG_PUSH) != 0u) || (bFlags == 0u);
                bool isRustle = ((bFlags & GRASS_BENDER_FLAG_RUSTLE) != 0u);

                if (isPush)
                {
                    float wPush = saturate(falloff * strength);
                    pushVec += pushDir * wPush;
                    pushMaxW = max(pushMaxW, wPush);
                }
                if (isRustle)
                {
                    float wRustle = saturate(falloff * strength);
                    float2 perpDir = float2(-pushDir.y, pushDir.x);
                    float tuftPhase = tuftYaw * 2.13f + dot(baseWorldPos.xy, float2(1.7f, 2.3f));
                    float rWaveA = sin(simTime * 11.5f + tuftPhase + (float)bladeIdx * 1.9f);
                    float rWaveB = sin(simTime * 17.3f - tuftPhase * 1.37f + shadeJitter * 6.2831853f);
                    float rGust = 0.55f + 0.45f * sin(simTime * 5.2f + tuftPhase * 0.5f);
                    float2 jitterDir = pushDir * (0.38f + 0.62f * rWaveA) + perpDir * (0.72f * rWaveB);
                    rustleXY += jitterDir * (wRustle * rGust * finalHeight * 0.46f * (0.35f * t + 0.65f * t * t));
                }
            }
        }

        float rustleLenSq = dot(rustleXY, rustleXY);
        float maxRustle = finalHeight * 0.55f;
        if (rustleLenSq > maxRustle * maxRustle)
        {
            rustleXY *= maxRustle * rsqrt(rustleLenSq);
        }
    }

    float pushLen = length(pushVec);
    float bendAmt = saturate(max(pushMaxW, pushLen));

    // Sink root slightly (-0.015 Z). Compute the unbent 3D blade vector first, then smoothly
    // bend it over the top in 3D toward the terrain-aligned outward target direction (v1).
    // Because both v0 and v1 lie in the upper hemisphere above worldNormal (dot(v0, v1) > -0.6),
    // normalized lerp is C-infinity continuous across all 360 deg (zero +-pi flip), has zero
    // discontinuity at bendAmt -> 0 on slopes, preserves exact 3D blade length everywhere, and
    // keeps Rustle strictly horizontal (bendZ == 0).
    float3 rootPos = baseWorldPos - float3(0.0f, 0.0f, 0.015f);
    float3 upAxis = normalize(lerp(float3(0.0f, 0.0f, 1.0f), worldNormal, 0.25f));
    float3 unbentBlade = float3(outDir * radialReach, 0.0f) + upAxis * max(0.0f, verticalRise);
    float bladeLenSq = dot(unbentBlade, unbentBlade);
    float3 bladePos = unbentBlade;
    float3 normalTilt = float3(outDir * 0.35f, 0.15f);

    if (bendAmt > 0.0f && bladeLenSq > 1.0e-8f)
    {
        float bladeLen = sqrt(bladeLenSq);
        float3 v0 = unbentBlade / bladeLen;
        float2 effPushDir = (pushLen > 1.0e-5f) ? (pushVec / pushLen) : outDir;
        float3 pushDir3 = float3(effPushDir, 0.0f);
        float3 rawPushTan = pushDir3 - worldNormal * dot(pushDir3, worldNormal);
        float ptLenSq = dot(rawPushTan, rawPushTan);
        float3 pushTan = (ptLenSq > 1.0e-6f) ? (rawPushTan * rsqrt(ptLenSq)) : pushDir3;
        // ~81.4 deg outward tilt from terrain normal (sin = 0.9887, cos = 0.1494) keeps clearance on slopes.
        float3 v1 = pushTan * 0.9887f + worldNormal * 0.1494f;
        float3 rawDir = lerp(v0, v1, bendAmt);
        float3 bladeDir = rawDir * rsqrt(max(dot(rawDir, rawDir), 1.0e-6f));
        bladePos = bladeDir * bladeLen;
        normalTilt = lerp(float3(outDir * 0.35f, 0.15f), pushTan * 0.35f + worldNormal * 0.15f, bendAmt);
    }

    float2 effWindDisp = windDisp * (1.0f - 0.65f * bendAmt);
    float2 flatXY = outDir * (0.04f * finalHeight)
                  + sideDir * (side * halfWidth)
                  + effWindDisp
                  + rustleXY;
    float3 vertWorldPos = rootPos + float3(flatXY, 0.0f) + bladePos;

    float4 viewPos = mul(float4(vertWorldPos, 1.0f), gGrassView);
    o.pos = mul(float4(vertWorldPos, 1.0f), gGrassViewProj);
    o.worldPos = vertWorldPos;
    o.worldNormal = normalize(worldNormal + normalTilt);
    o.tileAlbedo = tileAlbedo;
    o.fowRgb = fowRgb;
    o.bladeMeta = float4(t, dryness, wildFactor, shadeJitter);
    float fogDist = ((grassFlags & GRASS_FLAG_RANGE_FOG) != 0u) ? length(viewPos.xyz) : abs(viewPos.z);
    o.depthFog = float2(abs(viewPos.z), fogDist);
    o.uvData = float4(atlasUv, localU, t);
    return o;
}
#else
float4 GrassPSMain(GrassVSOut i) : SV_Target
{
    float t = saturate(i.bladeMeta.x);
    float dryness = saturate(i.bladeMeta.y);
    float wildFactor = saturate(i.bladeMeta.z);
    float shadeJitter = i.bladeMeta.w;
    uint grassFlags = gGrassCounts.z;

    float3 albedo = i.tileAlbedo;
    if ((grassFlags & GRASS_FLAG_HAS_ATLAS) != 0u)
    {
        float4 atlasSample = gGrassAtlas.Sample(gGrassAtlasSamp, i.uvData.xy);
        clip(atlasSample.a - 0.38f);

        // Brightness-preserving terrain-harmonized botanical shading.
        float atlasLum = dot(atlasSample.rgb, float3(0.299f, 0.587f, 0.114f));
        float detailScale = clamp(atlasLum / 0.38f, 0.35f, 1.85f);

        float3 lushTarget = saturate(i.tileAlbedo * float3(1.16f, 1.30f, 0.92f) + float3(0.03f, 0.06f, 0.01f));
        float3 dryTarget  = saturate(i.tileAlbedo * float3(1.30f, 1.18f, 0.82f) + float3(0.09f, 0.07f, 0.02f));
        float3 groundTint = lerp(lushTarget, dryTarget, dryness)
                          * lerp(0.90f, 1.10f, shadeJitter)
                          * (1.0f + 0.10f * wildFactor);

        float rootAO = lerp(0.62f, 1.08f, pow(t, 0.65f));
        albedo = saturate(lerp(atlasSample.rgb * 1.18f, groundTint * detailScale, 0.52f) * rootAO);
    }
    else
    {
        // Procedural multi-blade alpha-cutout fallback when external atlas is absent.
        float localU = saturate(i.uvData.z);
        float bladeMask = 0.0f;
        [unroll]
        for (int b = 0; b < 5; ++b)
        {
            float fb = (float)b;
            float center0 = 0.14f + fb * 0.18f;
            float lean = (fb - 2.0f) * 0.06f;
            float bladeHeight = 0.76f + 0.22f * frac(sin(fb * 12.9898f + shadeJitter * 78.233f) * 43758.5453f);
            float normT = saturate(t / max(bladeHeight, 0.25f));
            float center = center0 + lean * normT * normT;
            float halfW = lerp(0.065f, 0.008f, normT);
            float edgeDist = abs(localU - center);
            float inHeight = step(t, bladeHeight);
            float coverage = smoothstep(halfW + 0.015f, max(halfW - 0.01f, 0.0f), edgeDist) * inHeight;
            bladeMask = max(bladeMask, coverage);
        }
        clip(bladeMask - 0.38f);

        float3 rootColor = i.tileAlbedo * 0.55f;
        float3 lushTip = saturate(i.tileAlbedo * float3(1.18f, 1.32f, 0.92f) + float3(0.04f, 0.07f, 0.01f));
        float3 dryTip = saturate(i.tileAlbedo * float3(1.32f, 1.20f, 0.82f) + float3(0.11f, 0.08f, 0.02f));
        float3 tipColor = lerp(lushTip, dryTip, dryness)
                        * lerp(0.88f, 1.12f, shadeJitter)
                        * (1.0f + 0.12f * wildFactor);
        albedo = lerp(rootColor, tipColor, pow(t, 0.75f));
    }

    // Sun wrap diffuse + backlit tip translucency + 3-cascade CSM shadow.
    float nLenSq = dot(i.worldNormal, i.worldNormal);
    float3 N = (nLenSq > 1.0e-6f) ? (i.worldNormal * rsqrt(nLenSq)) : float3(0.0f, 0.0f, 1.0f);
    float3 L = -gGrassSunDir.xyz;
    float3 toCam = gGrassCameraPosTime.xyz - i.worldPos;
    float vLenSq = dot(toCam, toCam);
    float3 V = (vLenSq > 1.0e-6f) ? (toCam * rsqrt(vLenSq)) : float3(0.0f, 0.0f, 1.0f);

    float wrapNdotL = saturate((dot(N, L) + 0.45f) / 1.45f);
    float backScatter = pow(saturate(dot(V, -L)), 3.0f) * t * 0.35f;

    float csmVis = 1.0f;
    if ((grassFlags & GRASS_FLAG_CSM_ACTIVE) != 0u)
    {
        csmVis = ComputeCsmVisibility(i.worldPos, N, i.depthFog.x);
    }

    float strength = saturate(gShadowParams.x);
    float sunScale = lerp(1.0f - strength, 1.0f, csmVis);
    float ambScale = lerp(1.0f - saturate(strength * 0.45f), 1.0f, csmVis);

    float3 directSun = gGrassSunDiffuse.rgb * (wrapNdotL + backScatter) * sunScale;
    float3 ambient = gGrassSunAmbient.rgb * ambScale * lerp(0.70f, 1.0f, t);
    float3 litColor = albedo * (ambient + directSun);

    // 32-slot dynamic point/spot lights.
    if ((grassFlags & GRASS_FLAG_DYNAMIC_LIGHTS) != 0u && gDynLightInfo.x > 0u)
    {
        float3 dynLight = ComputeDynamicLightsContribution(i.worldPos, N, true);
        float baseLum = dot(litColor, float3(0.299f, 0.587f, 0.114f));
        float ambientBoost = lerp(1.35f, 0.55f, smoothstep(0.15f, 0.75f, baseLum));
        litColor = saturate(litColor + albedo * dynLight * (gDynLightParams.x * ambientBoost));
    }

    // Interpolated terrain Fog of War.
    litColor *= i.fowRgb;

    // Adaptive EXP2 (or EXP/LINEAR) Fog matching terrain draws.
    if ((grassFlags & GRASS_FLAG_FOG_ENABLE) != 0u && gGrassCounts.w != 0u)
    {
        float fogFactor = ComputeFogEquation(
            gGrassCounts.w,
            i.depthFog.y,
            gGrassParams1.z,
            gGrassParams1.w,
            gGrassFogColorDensity.w
        );
        litColor = lerp(gGrassFogColorDensity.rgb, litColor, fogFactor);
    }

    return float4(saturate(litColor), 1.0f);
}
#endif // !BW_GRASS_PS
#elif defined(BW_INST_MESH_SHADER)
// ---------------------------------------------------------------------------
// Stage 7 GPU-Instanced Static Mesh & 3D Foliage Shaders (SM 4.0 / 4.1)
// Reuses ComputeCsmVisibility, ComputeDynamicLightsContribution, ComputeFogEquation,
// PbrEvalCookTorrance, PbrCotangentFrameD3D11, PbrSrgbToLinear, and PbrLinearToSrgb.
// ---------------------------------------------------------------------------

static const uint INST_FRAME_FLAG_CSM_ACTIVE     = 1u << 0;
static const uint INST_FRAME_FLAG_DYNAMIC_LIGHTS = 1u << 1;
static const uint INST_FRAME_FLAG_FOG_ENABLE     = 1u << 2;
static const uint INST_FRAME_FLAG_RANGE_FOG      = 1u << 3;
static const uint INST_FRAME_FLAG_BUSH_BEND      = 1u << 4;

static const uint INST_BENDER_FLAG_PUSH          = 1u << 0;
static const uint INST_BENDER_FLAG_RUSTLE        = 1u << 1;

static const uint INST_MAT_FLAG_HAS_ALBEDO       = 1u << 0;
static const uint INST_MAT_FLAG_HAS_NORMAL       = 1u << 1;
static const uint INST_MAT_FLAG_HAS_ORM          = 1u << 2;
static const uint INST_MAT_FLAG_BC5_NORMAL       = 1u << 3;
static const uint INST_MAT_FLAG_FOLIAGE          = 1u << 4;
static const uint INST_MAT_FLAG_ALPHA_CUTOUT     = 1u << 5;

struct InstMeshVSIn
{
    float3 pos       : POSITION;
    float3 normal    : NORMAL;
    float2 uv        : TEXCOORD0;
    float4 color     : COLOR0;
    float4 worldRow0 : TEXCOORD1;
    float4 worldRow1 : TEXCOORD2;
    float4 worldRow2 : TEXCOORD3;
    float4 worldRow3 : TEXCOORD4;
    float4 fowFade   : TEXCOORD5;
};

struct InstMeshVSOut
{
    float4 pos         : SV_Position;
    float3 worldPos    : TEXCOORD0;
    float3 worldNormal : TEXCOORD1;
    float2 uv          : TEXCOORD2;
    float4 vColor      : COLOR0;
    float4 fowFade     : TEXCOORD3;
    float2 depthFog    : TEXCOORD4; // x = abs(viewZ), y = fogDist
};

struct InstMeshCsmVSOut
{
    float4 pos       : SV_Position;
    float2 uv        : TEXCOORD0;
    float  fadeAlpha : TEXCOORD1;
};

#ifndef BW_INST_MESH_PS
// Shared pause-aware gentle wind sway + optional GrassBendersCB bush bending.
// Invoked identically in both InstMeshVSMain and InstMeshCsmVSMain so cast shadows track crowns.
float3 ApplyInstMeshSway(
    float3 worldPos,
    float3 baseWorldPos,
    float4 vColor,
    float simTime,
    float swayAmp,
    float leafFlutter,
    float windScale,
    float bushBend
)
{
    float3 outPos = worldPos;
    float effWind = max(windScale, 0.0f);
    float phase = dot(baseWorldPos.xy, float2(0.37f, 0.53f));

    if (effWind > 1.0e-5f)
    {
        float swayWave = sin(simTime * 0.75f + phase) + 0.45f * sin(simTime * 1.35f + phase * 1.7f);
        float swayDist = vColor.r * swayAmp * effWind * swayWave;
        outPos.xy += float2(0.82f, 0.57f) * swayDist;

        float flutterWave = sin(simTime * 2.8f + phase + vColor.g * 6.2831853f);
        float flutterDist = vColor.b * leafFlutter * effWind * flutterWave;
        outPos += float3(-0.57f, 0.82f, 0.25f) * flutterDist;
    }

    if (bushBend > 0.5f && gGrassBenderInfo.x > 0u)
    {
        uint benderCount = min(gGrassBenderInfo.x, 64u);
        float2 bendXY = float2(0.0f, 0.0f);
        float bendZ = 0.0f;
        float flexWeight = saturate(max(vColor.r, vColor.b));
        float bushHeight = max(abs(worldPos.z - baseWorldPos.z), 0.25f);
        [loop]
        for (uint bi = 0u; bi < benderCount; ++bi)
        {
            float4 pr = gGrassBenderPosRadius[bi];
            float3 delta = baseWorldPos - pr.xyz;
            float distSq = dot(delta, delta);
            float rad = max(pr.w, 1.0e-4f);
            if (distSq < rad * rad)
            {
                float bDist = sqrt(max(distSq, 1.0e-8f));
                float falloff = smoothstep(rad, 0.0f, bDist);
                float strength = gGrassBenderStrengthFlags[bi].x;
                uint bFlags = (uint)(gGrassBenderStrengthFlags[bi].y + 0.5f);
                float w = saturate(falloff * strength) * flexWeight;
                float xyLenSq = dot(delta.xy, delta.xy);
                float2 pushDir = (xyLenSq > 1.0e-6f) ? (delta.xy * rsqrt(xyLenSq)) : float2(1.0f, 0.0f);

                bool isPush = ((bFlags & INST_BENDER_FLAG_PUSH) != 0u) || (bFlags == 0u);
                bool isRustle = ((bFlags & INST_BENDER_FLAG_RUSTLE) != 0u);

                if (isPush)
                {
                    bendXY += pushDir * (w * bushHeight * 0.65f);
                    bendZ -= w * bushHeight * 0.30f;
                }
                if (isRustle)
                {
                    // Gentler, lower-frequency sway than grass blades to avoid CSM shadow flicker.
                    float2 perpDir = float2(-pushDir.y, pushDir.x);
                    float rWave1 = sin(simTime * 5.2f + phase * 1.3f);
                    float rWave2 = sin(simTime * 7.4f - phase * 0.9f);
                    bendXY += (pushDir * (0.35f + 0.65f * rWave1) + perpDir * (0.55f * rWave2))
                            * (w * bushHeight * 0.22f);
                }
            }
        }
        float bendLenSq = dot(bendXY, bendXY);
        float maxBend = bushHeight * 0.90f;
        if (bendLenSq > maxBend * maxBend)
        {
            bendXY *= maxBend * rsqrt(bendLenSq);
        }
        outPos.xy += bendXY;
        outPos.z = max(baseWorldPos.z, outPos.z + bendZ);
    }

    return outPos;
}

#ifdef BW_INST_MESH_CSM
InstMeshCsmVSOut InstMeshCsmVSMain(InstMeshVSIn input)
{
    InstMeshCsmVSOut o;
    float4x4 instWorld = float4x4(input.worldRow0, input.worldRow1, input.worldRow2, input.worldRow3);
    float3 baseWorldPos = input.worldRow3.xyz;
    float3 worldPos = mul(float4(input.pos, 1.0f), instWorld).xyz;
    worldPos = ApplyInstMeshSway(
        worldPos,
        baseWorldPos,
        input.color,
        gInstCsmCameraPosTime.w,
        gInstCsmSwayParams.x,
        gInstCsmSwayParams.y,
        gInstCsmSwayParams.z,
        gInstCsmSwayParams.w
    );
    o.pos = mul(float4(worldPos, 1.0f), gInstLightViewProj);
    o.uv = input.uv;
    o.fadeAlpha = saturate(input.fowFade.a);
    return o;
}
#else
InstMeshVSOut InstMeshVSMain(InstMeshVSIn input)
{
    InstMeshVSOut o;
    float4x4 instWorld = float4x4(input.worldRow0, input.worldRow1, input.worldRow2, input.worldRow3);
    float3 baseWorldPos = input.worldRow3.xyz;
    float3 worldPos = mul(float4(input.pos, 1.0f), instWorld).xyz;
    worldPos = ApplyInstMeshSway(
        worldPos,
        baseWorldPos,
        input.color,
        gInstCameraPosTime.w,
        gInstSwayParams.x,
        gInstSwayParams.y,
        gInstSwayParams.z,
        gInstSwayParams.w
    );

    // Cofactor transpose (inverse-transpose * det) preserves normal accuracy under non-uniform scale.
    float3 r0 = input.worldRow0.xyz;
    float3 r1 = input.worldRow1.xyz;
    float3 r2 = input.worldRow2.xyz;
    float3 c0 = cross(r1, r2);
    float3 c1 = cross(r2, r0);
    float3 c2 = cross(r0, r1);
    float det = dot(r0, c0);
    float3 worldN;
    if (abs(det) > 1.0e-12f)
    {
        float signDet = (det < 0.0f) ? -1.0f : 1.0f;
        worldN = (input.normal.x * c0 + input.normal.y * c1 + input.normal.z * c2) * signDet;
    }
    else
    {
        worldN = input.normal.x * r0 + input.normal.y * r1 + input.normal.z * r2;
    }
    float wnLenSq = dot(worldN, worldN);
    o.worldNormal = (wnLenSq > 1.0e-12f) ? (worldN * rsqrt(wnLenSq)) : float3(0.0f, 0.0f, 1.0f);

    float4 viewPos = mul(float4(worldPos, 1.0f), gInstView);
    o.pos = mul(float4(worldPos, 1.0f), gInstViewProj);
    o.worldPos = worldPos;
    o.uv = input.uv;
    o.vColor = input.color;
    o.fowFade = input.fowFade;
    float fogDist = ((gInstFlags.x & INST_FRAME_FLAG_RANGE_FOG) != 0u) ? length(viewPos.xyz) : abs(viewPos.z);
    o.depthFog = float2(abs(viewPos.z), fogDist);
    return o;
}
#endif
#else // BW_INST_MESH_PS
#ifdef BW_INST_MESH_CSM
void InstMeshCsmPSMain(InstMeshCsmVSOut i)
{
    float fadeAlpha = saturate(i.fadeAlpha);
    if (fadeAlpha < 0.995f && fadeAlpha < Bayer4x4Threshold(i.pos.xy))
    {
        discard;
    }
    if ((gInstMatFlags.x & INST_MAT_FLAG_ALPHA_CUTOUT) == 0u)
    {
        return;
    }
    float4 albedoSample = ((gInstMatFlags.x & INST_MAT_FLAG_HAS_ALBEDO) != 0u)
        ? gTex0.Sample(gSamp0, i.uv)
        : float4(1.0f, 1.0f, 1.0f, 1.0f);
    float cutoff = (gInstFoliageParams.z > 0.0f) ? gInstFoliageParams.z : 0.45f;
    if (albedoSample.a < cutoff)
    {
        discard;
    }
}
#else
float3 InstMeshEvalOpaqueDirect(
    float3 N,
    float3 V,
    float3 L,
    float3 albedoLin,
    float rough,
    float metal,
    float3 F0
)
{
    float NdotL = saturate(dot(N, L));
    if (NdotL <= 1.0e-5f)
    {
        return float3(0.0f, 0.0f, 0.0f);
    }
    float rawNdotV = dot(N, V);
    float NdotV = max(rawNdotV, 1.0e-4f);
    float3 Hsum = V + L;
    float hLenSq = dot(Hsum, Hsum);
    if (hLenSq <= 1.0e-8f)
    {
        float3 kD0 = (1.0f - F0) * (1.0f - metal);
        return (kD0 * albedoLin / PBR_PI) * NdotL;
    }
    float3 H = Hsum * rsqrt(hLenSq);
    float NdotH = saturate(dot(N, H));
    float HdotV = saturate(dot(H, V));

    float D = PbrDistributionGGX(NdotH, rough);
    float G = PbrGeometrySmith(NdotV, NdotL, rough);
    float3 F90 = max(float3(1.0f - rough, 1.0f - rough, 1.0f - rough), F0);
    float3 F = F0 + (F90 - F0) * pow(saturate(1.0f - HdotV), 5.0f);
    float frontGate = saturate(rawNdotV * 4.0f);

    float3 spec = ((D * G * F) / max(4.0f * NdotV * NdotL, 1.0e-4f)) * frontGate;
    float3 kD = (1.0f - F * frontGate) * (1.0f - metal);
    return (kD * albedoLin / PBR_PI + spec) * NdotL;
}

float4 InstMeshPSMain(InstMeshVSOut i) : SV_Target
{
    const uint matFlags = gInstMatFlags.x;
    const bool isFoliage = (matFlags & INST_MAT_FLAG_FOLIAGE) != 0u;
    const bool csmActive = (gInstFlags.x & INST_FRAME_FLAG_CSM_ACTIVE) != 0u;
    const bool dynLightsActive = (gInstFlags.x & INST_FRAME_FLAG_DYNAMIC_LIGHTS) != 0u;

    float fadeAlpha = saturate(i.fowFade.a);
    if (fadeAlpha < 0.995f && fadeAlpha < Bayer4x4Threshold(i.pos.xy))
    {
        discard;
    }

    float4 albedoSample = ((matFlags & INST_MAT_FLAG_HAS_ALBEDO) != 0u)
        ? gTex0.Sample(gSamp0, i.uv)
        : float4(1.0f, 1.0f, 1.0f, 1.0f);

    if ((matFlags & INST_MAT_FLAG_ALPHA_CUTOUT) != 0u)
    {
        float cutoff = (gInstFoliageParams.z > 0.0f) ? gInstFoliageParams.z : 0.45f;
        if (albedoSample.a < cutoff)
        {
            discard;
        }
    }

    float nLenSq = dot(i.worldNormal, i.worldNormal);
    float3 geomN = (nLenSq > 1.0e-6f)
        ? (i.worldNormal * rsqrt(nLenSq))
        : normalize(cross(ddx(i.worldPos), ddy(i.worldPos)) + float3(0.0f, 0.0f, 1.0e-6f));
    // Preserve authored outward canopy-bent spherical normals on double-sided foliage cards
    // (matching GrassPSMain) so front- and back-viewed cards in the same crown cluster shade
    // cohesively and bias CSM outward without 180-degree dark-facet inversions.
    float3 N = geomN;

    float effNormalStrength = isFoliage ? min(gInstMatParams.x, 0.40f) : gInstMatParams.x;
    if ((matFlags & INST_MAT_FLAG_HAS_NORMAL) != 0u && effNormalStrength > 1.0e-4f)
    {
        float3 mapN;
        if ((matFlags & INST_MAT_FLAG_BC5_NORMAL) != 0u)
        {
            float2 nxy = gPbrNormal.Sample(gSamp0, i.uv).rg * 2.0f - 1.0f;
            float nz = sqrt(saturate(1.0f - dot(nxy, nxy)));
            mapN = float3(nxy, nz);
        }
        else
        {
            mapN = gPbrNormal.Sample(gSamp0, i.uv).rgb * 2.0f - 1.0f;
        }
        mapN.xy *= effNormalStrength;
        mapN = normalize(mapN);
        float3x3 tbn = PbrCotangentFrameD3D11(geomN, i.worldPos, i.uv);
        N = normalize(mul(mapN, tbn));
    }

    float ao = 1.0f;
    float rough = clamp((isFoliage ? 0.68f : 0.78f) * gInstMatParams.y, 0.04f, 1.0f);
    float metal = 0.0f;
    if ((matFlags & INST_MAT_FLAG_HAS_ORM) != 0u)
    {
        float4 ormSample = gPbrOrm.Sample(gSamp0, i.uv);
        ao = lerp(1.0f, ormSample.r, gInstMatParams.w);
        rough = clamp(ormSample.g * gInstMatParams.y, 0.04f, 1.0f);
        metal = saturate(ormSample.b * gInstMatParams.z);
    }

    float3 albedoLin = albedoSample.rgb;
    float snowAmount = saturate(gInstFoliageParams.y);
    if (snowAmount > 0.001f)
    {
        float snowBlend = smoothstep(0.45f, 0.82f, N.z) * snowAmount;
        float3 snowAlbedoLin = PbrSrgbToLinear(float3(0.86f, 0.89f, 0.93f));
        albedoLin = lerp(albedoLin, snowAlbedoLin, snowBlend);
        rough = lerp(rough, 0.88f, snowBlend);
        metal = lerp(metal, 0.0f, snowBlend);
    }

    float effRough = isFoliage ? max(rough, 0.78f) : rough;
    float dielectricF0 = isFoliage ? 0.015f : lerp(0.04f, 0.015f, effRough * effRough);
    float3 F0 = lerp(float3(dielectricF0, dielectricF0, dielectricF0), albedoLin, metal);
    float3 toCam = gInstCameraPosTime.xyz - i.worldPos;
    float camLenSq = dot(toCam, toCam);
    float3 V = (camLenSq > 1.0e-8f) ? (toCam * rsqrt(camLenSq)) : float3(0.0f, 0.0f, 1.0f);
    float NdotV = max(dot(N, V), 1.0e-4f);

    float csmVis = 1.0f;
    if (csmActive)
    {
        csmVis = ComputeCsmVisibility(i.worldPos, geomN, i.depthFog.x);
    }
    float shadowStrength = csmActive ? saturate(gShadowParams.x) : 0.0f;
    float sunVis = lerp(1.0f - shadowStrength, 1.0f, csmVis);
    if (isFoliage)
    {
        sunVis = lerp(0.62f, 1.0f, sunVis);
    }
    float skyOcc = lerp(1.0f - shadowStrength * (isFoliage ? 0.18f : 0.35f), 1.0f, csmVis);

    const bool hasDirSun = (gInstSunDiffuse.w > 0.5f);
    float3 ambientSrgb = max(gInstSunAmbient.rgb, 0.0f);
    float3 sunAmbientLin = PbrSrgbToLinear(min(ambientSrgb, 1.08f));

    float3 directLit = float3(0.0f, 0.0f, 0.0f);
    if (hasDirSun)
    {
        float3 sunDiffSrgb = max(gInstSunDiffuse.rgb, 0.0f);
        float3 peakLitLin = PbrSrgbToLinear(min(ambientSrgb + sunDiffSrgb, 1.12f));
        float3 sunDiffOnlyLin = PbrSrgbToLinear(min(sunDiffSrgb, 1.12f));
        float3 sunRadiance = PBR_PI * max(peakLitLin - sunAmbientLin, sunDiffOnlyLin);

        float3 Lsun = float3(0.45f, -0.55f, 0.70f);
        float sunLenSq = dot(gInstSunDir.xyz, gInstSunDir.xyz);
        if (sunLenSq > 1.0e-6f)
        {
            Lsun = -gInstSunDir.xyz * rsqrt(sunLenSq);
        }

        if (isFoliage)
        {
            // Pure matte wrapped foliage diffuse (zero direct Cook-Torrance specular, zero Fresnel kD loss)
            // plus restrained albedo-tinted backlit translucency, preventing sunset grazing mirror glare
            // on outward canopy-bent cards where dot(N, V) <= 0.
            float rawNdotL = dot(N, Lsun);
            float wrapDiff = saturate((rawNdotL + 0.55f) / 1.55f);
            float sssStrength = max(gInstFoliageParams.x, 0.0f);
            float backScatter = pow(saturate(dot(V, -Lsun)), 3.0f) * sssStrength;
            float3 sssTint = albedoLin * float3(1.18f, 1.32f, 0.72f);
            directLit = (albedoLin * wrapDiff + sssTint * (backScatter * 0.28f)) * (sunRadiance / PBR_PI) * sunVis;
        }
        else
        {
            directLit = InstMeshEvalOpaqueDirect(N, V, Lsun, albedoLin, effRough, metal, F0) * sunRadiance * sunVis;
        }
    }

    float3 dynLit = float3(0.0f, 0.0f, 0.0f);
    if (dynLightsActive && gDynLightInfo.x > 0u && (gDynLightInfo.y & DYN_LIGHT_FLAG_ENABLED) != 0u)
    {
        uint count = min(gDynLightInfo.x, 32u);
        [loop]
        for (uint li = 0u; li < count; ++li)
        {
            float4 pr = gDynLightPosRadius[li];
            float3 toLight = pr.xyz - i.worldPos;
            float distSq = dot(toLight, toLight);
            float radius = max(pr.w, 1.0e-4f);
            if (distSq >= radius * radius)
            {
                continue;
            }
            float dist = sqrt(max(distSq, 1.0e-8f));
            float falloff = 1.0f - saturate(dist / radius);
            float atten = falloff * falloff;
            float3 L = toLight / dist;

            float4 dc = gDynLightDirConeCos[li];
            if (dc.w > -1.5f)
            {
                float cosAngle = dot(-L, dc.xyz);
                float innerCos = lerp(dc.w, 1.0f, 0.35f);
                atten *= smoothstep(dc.w, max(dc.w + 0.02f, innerCos), cosAngle);
            }

            float4 ci = gDynLightColorIntensity[li];
            float3 lightRad = PbrSrgbToLinear(ci.rgb) * (ci.w * atten * gDynLightParams.x * PBR_PI);
            if (isFoliage)
            {
                float dynWrap = saturate((dot(N, L) + 0.45f) / 1.45f);
                dynLit += albedoLin * dynWrap * (lightRad / PBR_PI);
            }
            else
            {
                dynLit += InstMeshEvalOpaqueDirect(N, V, L, albedoLin, effRough, metal, F0) * lightRad;
            }
        }
    }

    float3 fogLin = PbrSrgbToLinear(gInstFogColorParams.rgb);
    float3 skyCol = sunAmbientLin * 1.06f + fogLin * 0.04f;
    float3 groundCol = sunAmbientLin * 0.72f;
    float3 hemiDiff = lerp(groundCol, skyCol, N.z * 0.5f + 0.5f);

    float3 R = reflect(-V, N);
    float3 hemiSpec = lerp(groundCol, skyCol * 1.15f, saturate(R.z * 0.5f + 0.5f));
    float3 F90 = max(float3(1.0f - effRough, 1.0f - effRough, 1.0f - effRough), F0);
    float3 F_env = lerp(F0, F90, pow(saturate(1.0f - NdotV), 5.0f));
    float3 kD_env = (1.0f - F_env) * (1.0f - metal);
    float specAtten = lerp(0.85f, 0.04f, effRough * effRough);
    if (isFoliage)
    {
        specAtten *= 0.10f;
    }
    float vertexAo = saturate(i.vColor.a);
    float combinedAo = isFoliage ? max(0.40f, ao * vertexAo) : (ao * vertexAo);
    float3 ambientLit = (kD_env * albedoLin * hemiDiff + hemiSpec * F_env * specAtten) *
                        (combinedAo * skyOcc * gInstSunAmbient.w);

    // Exact Fog-of-War parity in linear space (matches PbrPSMain & retail CY2K3DObject::Render).
    float3 fowLin = PbrSrgbToLinear(saturate(i.fowFade.rgb));
    float3 linearCol = (directLit + dynLit + ambientLit) * fowLin;
    linearCol = linearCol / (1.0f + max(linearCol - 0.85f, 0.0f) * 0.50f);

    float3 outRgb = PbrLinearToSrgb(linearCol);

    if ((gInstFlags.x & INST_FRAME_FLAG_FOG_ENABLE) != 0u && gInstFlags.y != 0u)
    {
        float fogFactor = ComputeFogEquation(
            gInstFlags.y,
            i.depthFog.y,
            gInstFogRange.x,
            gInstFogRange.y,
            gInstFogColorParams.w
        );
        outRgb = lerp(gInstFogColorParams.rgb, outRgb, fogFactor);
    }

    return float4(outRgb, 1.0f);
}
#endif
#endif // !BW_INST_MESH_PS
#else // BW_SKINNED_CHAR_SHADER
// ---------------------------------------------------------------------------
// Stage 8 GPU-Skinned PBR Combat Character Shaders (4-Bone LBS + GGX PBR)
// Reuses ComputeCsmVisibility, ComputeFogEquation, PbrEvalCookTorrance,
// PbrCotangentFrameD3D11, PbrSrgbToLinear, and PbrLinearToSrgb.
// ---------------------------------------------------------------------------

static const uint SKINNED_FRAME_FLAG_CSM_ACTIVE     = 1u << 0;
static const uint SKINNED_FRAME_FLAG_DYNAMIC_LIGHTS = 1u << 1;
static const uint SKINNED_FRAME_FLAG_FOG_ENABLE     = 1u << 2;
static const uint SKINNED_FRAME_FLAG_RANGE_FOG      = 1u << 3;

static const uint SKINNED_MAT_FLAG_HAS_ALBEDO       = 1u << 0;
static const uint SKINNED_MAT_FLAG_HAS_NORMAL       = 1u << 1;
static const uint SKINNED_MAT_FLAG_HAS_ORM          = 1u << 2;
static const uint SKINNED_MAT_FLAG_BC5_NORMAL       = 1u << 3;

struct SkinnedCharVSIn
{
    float3 pos     : POSITION;
    float3 normal  : NORMAL;
    float4 tangent : TANGENT;
    float2 uv      : TEXCOORD0;
    uint4  joints  : BLENDINDICES;
    float4 weights : BLENDWEIGHT;
};

struct SkinnedCharVSOut
{
    float4 pos          : SV_Position;
    float3 worldPos     : TEXCOORD0;
    float3 worldNormal  : TEXCOORD1;
    float4 worldTangent : TEXCOORD2;
    float2 uv           : TEXCOORD3;
    float2 depthFog     : TEXCOORD4; // x = abs(viewZ), y = fogDist
};

#ifndef BW_SKINNED_CHAR_PS
float4x4 ComputeSkinnedBoneMatrix(uint4 joints, float4 weights)
{
    uint4 j = min(joints, uint4(63u, 63u, 63u, 63u));
    float4 w = weights;
    float wSum = w.x + w.y + w.z + w.w;
    if (wSum > 1.0e-5f)
    {
        w /= wSum;
    }
    else
    {
        w = float4(1.0f, 0.0f, 0.0f, 0.0f);
    }

    return gBones[j.x] * w.x
         + gBones[j.y] * w.y
         + gBones[j.z] * w.z
         + gBones[j.w] * w.w;
}

#ifdef BW_SKINNED_CHAR_SHADOW
float4 SkinnedCharShadowVSMain(SkinnedCharVSIn input) : SV_Position
{
    float4x4 skinMat = ComputeSkinnedBoneMatrix(input.joints, input.weights);
    float3 skinnedPos = mul(float4(input.pos, 1.0f), skinMat).xyz;
    float4 worldPos4 = mul(float4(skinnedPos, 1.0f), gCharWorld);
    return mul(worldPos4, gCharLightViewProj);
}
#else
SkinnedCharVSOut SkinnedCharVSMain(SkinnedCharVSIn input)
{
    SkinnedCharVSOut o;
    float4x4 skinMat = ComputeSkinnedBoneMatrix(input.joints, input.weights);

    float3 skinnedPos = mul(float4(input.pos, 1.0f), skinMat).xyz;
    float3 skinnedNormal = mul(float4(input.normal, 0.0f), skinMat).xyz;
    float3 skinnedTangent = mul(float4(input.tangent.xyz, 0.0f), skinMat).xyz;

    float4 worldPos4 = mul(float4(skinnedPos, 1.0f), gCharWorld);
    float4 viewPos4 = mul(worldPos4, gCharView);
    o.pos = mul(worldPos4, gCharViewProj);
    o.worldPos = worldPos4.xyz;

    float3 rawWorldN = mul(float4(skinnedNormal, 0.0f), gCharWorldInvTranspose).xyz;
    float wnLenSq = dot(rawWorldN, rawWorldN);
    o.worldNormal = (wnLenSq > 1.0e-12f) ? (rawWorldN * rsqrt(wnLenSq)) : float3(0.0f, 0.0f, 1.0f);

    float3 rawWorldT = mul(float4(skinnedTangent, 0.0f), gCharWorld).xyz;
    float wtLenSq = dot(rawWorldT, rawWorldT);
    o.worldTangent = float4(
        (wtLenSq > 1.0e-12f) ? (rawWorldT * rsqrt(wtLenSq)) : float3(0.0f, 0.0f, 0.0f),
        input.tangent.w
    );

    o.uv = input.uv;
    float fogDist = ((gCharFlags.x & SKINNED_FRAME_FLAG_RANGE_FOG) != 0u)
        ? length(viewPos4.xyz)
        : abs(viewPos4.z);
    o.depthFog = float2(abs(viewPos4.z), fogDist);
    return o;
}
#endif
#else // BW_SKINNED_CHAR_PS
#ifdef BW_SKINNED_CHAR_SHADOW
void SkinnedCharShadowPSMain(float4 svPos : SV_Position)
{
    float fadeAlpha = saturate(gCharTintFade.a);
    if (fadeAlpha < 0.995f && fadeAlpha < Bayer4x4Threshold(svPos.xy))
    {
        discard;
    }
}
#else
float4 SkinnedCharPSMain(SkinnedCharVSOut i) : SV_Target
{
    float fadeAlpha = saturate(gCharTintFade.a);
    if (fadeAlpha < 0.995f && fadeAlpha < Bayer4x4Threshold(i.pos.xy))
    {
        discard;
    }

    const uint matFlags = gCharMatFlags.x;
    const bool csmActive = (gCharFlags.x & SKINNED_FRAME_FLAG_CSM_ACTIVE) != 0u;
    const bool dynLightsActive = (gCharFlags.x & SKINNED_FRAME_FLAG_DYNAMIC_LIGHTS) != 0u;

    // gTex0 is bound as *_SRGB so hardware decodes Albedo RGB directly to linear space.
    float4 albedoSample = ((matFlags & SKINNED_MAT_FLAG_HAS_ALBEDO) != 0u)
        ? gTex0.Sample(gSamp0, i.uv)
        : float4(0.55f, 0.55f, 0.55f, 1.0f);

    float3 albedoLin = albedoSample.rgb * PbrSrgbToLinear(saturate(gCharTintFade.rgb));

    float nLenSq = dot(i.worldNormal, i.worldNormal);
    float3 geomN = (nLenSq > 1.0e-6f)
        ? (i.worldNormal * rsqrt(nLenSq))
        : normalize(cross(ddx(i.worldPos), ddy(i.worldPos)) + float3(0.0f, 0.0f, 1.0e-6f));
    float3 N = geomN;

    if ((matFlags & SKINNED_MAT_FLAG_HAS_NORMAL) != 0u && gCharMatParams.x > 1.0e-4f)
    {
        float3 mapN;
        if ((matFlags & SKINNED_MAT_FLAG_BC5_NORMAL) != 0u)
        {
            float2 nxy = gPbrNormal.Sample(gSamp0, i.uv).rg * 2.0f - 1.0f;
            float nz = sqrt(saturate(1.0f - dot(nxy, nxy)));
            mapN = float3(nxy, nz);
        }
        else
        {
            mapN = gPbrNormal.Sample(gSamp0, i.uv).rgb * 2.0f - 1.0f;
        }
        mapN.xy *= gCharMatParams.x;
        mapN = normalize(mapN);

        float3x3 tbn;
        float3 rawT = i.worldTangent.xyz - geomN * dot(i.worldTangent.xyz, geomN);
        float tLenSq = dot(rawT, rawT);
        if (abs(i.worldTangent.w) > 0.5f && tLenSq > 1.0e-6f)
        {
            float3 T = rawT * rsqrt(tLenSq);
            float worldDetSign = (gCharFowParams.w < 0.0f) ? -1.0f : 1.0f;
            float handedness = ((i.worldTangent.w < 0.0f) ? -1.0f : 1.0f) * worldDetSign;
            float3 B = cross(geomN, T) * handedness;
            tbn = float3x3(T, B, geomN);
        }
        else
        {
            tbn = PbrCotangentFrameD3D11(geomN, i.worldPos, i.uv);
        }
        N = normalize(mul(mapN, tbn));
    }

    float ao = 1.0f;
    float rough = clamp(gCharMatExtra.y * gCharMatParams.y, 0.04f, 1.0f);
    float metal = saturate(gCharMatExtra.z);
    if ((matFlags & SKINNED_MAT_FLAG_HAS_ORM) != 0u)
    {
        float4 ormSample = gPbrOrm.Sample(gSamp0, i.uv);
        ao = lerp(1.0f, ormSample.r, gCharMatParams.w);
        rough = clamp(ormSample.g * gCharMatParams.y, 0.04f, 1.0f);
        metal = (gCharMatParams.z > 0.0f)
            ? saturate(ormSample.b * gCharMatParams.z)
            : saturate(ormSample.b);
    }

    float dielectricF0 = lerp(0.04f, 0.015f, rough * rough);
    float3 F0 = lerp(float3(dielectricF0, dielectricF0, dielectricF0), albedoLin, metal);
    float3 toCam = gCharCameraPos.xyz - i.worldPos;
    float camLenSq = dot(toCam, toCam);
    float3 V = (camLenSq > 1.0e-8f) ? (toCam * rsqrt(camLenSq)) : float3(0.0f, 0.0f, 1.0f);
    float NdotV = max(dot(N, V), 1.0e-4f);

    float csmVis = 1.0f;
    if (csmActive)
    {
        csmVis = ComputeCsmVisibility(i.worldPos, geomN, i.depthFog.x);
    }
    float shadowStrength = csmActive ? saturate(gShadowParams.x) : 0.0f;
    float sunVis = lerp(1.0f - shadowStrength, 1.0f, csmVis);
    float skyOcc = lerp(1.0f - shadowStrength * 0.35f, 1.0f, csmVis);

    const bool hasDirSun = (gCharSunDiffuse.w > 0.5f);
    float3 ambientSrgb = max(gCharSunAmbient.rgb, 0.0f);
    float3 sunAmbientLin = PbrSrgbToLinear(min(ambientSrgb, 1.08f));

    float3 directLit = float3(0.0f, 0.0f, 0.0f);
    if (hasDirSun)
    {
        float3 sunDiffSrgb = max(gCharSunDiffuse.rgb, 0.0f);
        float3 peakLitLin = PbrSrgbToLinear(min(ambientSrgb + sunDiffSrgb, 1.12f));
        float3 sunDiffOnlyLin = PbrSrgbToLinear(min(sunDiffSrgb, 1.12f));
        float3 sunRadiance = PBR_PI * max(peakLitLin - sunAmbientLin, sunDiffOnlyLin);

        float3 Lsun = float3(0.45f, -0.55f, 0.70f);
        float sunLenSq = dot(gCharSunDir.xyz, gCharSunDir.xyz);
        if (sunLenSq > 1.0e-6f)
        {
            Lsun = -gCharSunDir.xyz * rsqrt(sunLenSq);
        }

        directLit = PbrEvalCookTorrance(N, V, Lsun, albedoLin, rough, metal, F0) *
                    sunRadiance * sunVis;
    }

    float3 dynLit = float3(0.0f, 0.0f, 0.0f);
    if (dynLightsActive && gDynLightInfo.x > 0u && (gDynLightInfo.y & DYN_LIGHT_FLAG_ENABLED) != 0u)
    {
        uint count = min(gDynLightInfo.x, 32u);
        [loop]
        for (uint li = 0u; li < count; ++li)
        {
            float4 pr = gDynLightPosRadius[li];
            float3 toLight = pr.xyz - i.worldPos;
            float distSq = dot(toLight, toLight);
            float radius = max(pr.w, 1.0e-4f);
            if (distSq >= radius * radius)
            {
                continue;
            }
            float dist = sqrt(max(distSq, 1.0e-8f));
            float falloff = 1.0f - saturate(dist / radius);
            float atten = falloff * falloff;
            float3 L = toLight / dist;

            float4 dc = gDynLightDirConeCos[li];
            if (dc.w > -1.5f)
            {
                float cosAngle = dot(-L, dc.xyz);
                float innerCos = lerp(dc.w, 1.0f, 0.35f);
                atten *= smoothstep(dc.w, max(dc.w + 0.02f, innerCos), cosAngle);
            }

            float4 ci = gDynLightColorIntensity[li];
            float3 lightRad = PbrSrgbToLinear(ci.rgb) * (ci.w * atten * gDynLightParams.x * PBR_PI);
            dynLit += PbrEvalCookTorrance(N, V, L, albedoLin, rough, metal, F0) * lightRad;
        }
    }

    float3 fogLin = PbrSrgbToLinear(gCharFogColorParams.rgb);
    float3 skyCol = sunAmbientLin * 1.25f + fogLin * 0.08f;
    float3 groundCol = sunAmbientLin * 0.75f;
    float3 hemiDiff = lerp(groundCol, skyCol, N.z * 0.5f + 0.5f);

    float3 R = reflect(-V, N);
    float3 hemiSpec = lerp(groundCol, skyCol * 1.15f, saturate(R.z * 0.5f + 0.5f));
    float3 F90 = max(float3(1.0f - rough, 1.0f - rough, 1.0f - rough), F0);
    float3 F_env = lerp(F0, F90, pow(saturate(1.0f - NdotV), 5.0f));
    float3 kD_env = (1.0f - F_env) * (1.0f - metal);
    float specAtten = lerp(0.85f, 0.04f, rough * rough);
    float3 ambientLit = (kD_env * albedoLin * hemiDiff + hemiSpec * F_env * specAtten) *
                        (ao * skyOcc * gCharSunAmbient.w);

    float3 emissiveLin = (gCharMatExtra.x > 0.0f) ? (albedoLin * gCharMatExtra.x) : float3(0.0f, 0.0f, 0.0f);

    float3 fowLin = PbrSrgbToLinear(saturate(gCharFowParams.rgb));
    float3 linearCol = (directLit + dynLit + ambientLit + emissiveLin) * fowLin;
    linearCol = linearCol / (1.0f + max(linearCol - 0.85f, 0.0f) * 0.50f);

    float3 outRgb = PbrLinearToSrgb(linearCol);

    if ((gCharFlags.x & SKINNED_FRAME_FLAG_FOG_ENABLE) != 0u && gCharFlags.y != 0u)
    {
        float fogFactor = ComputeFogEquation(
            gCharFlags.y,
            i.depthFog.y,
            gCharFogRange.x,
            gCharFogRange.y,
            gCharFogColorParams.w
        );
        outRgb = lerp(gCharFogColorParams.rgb, outRgb, fogFactor);
    }

    return float4(outRgb, 1.0f);
}
#endif
#endif // !BW_SKINNED_CHAR_PS
#endif // !BW_GRASS_SHADER && !BW_INST_MESH_SHADER && !BW_SKINNED_CHAR_SHADER
)HLSL";

// ---------------------------------------------------------------------------
// Stage 4 Post-Processing Constant Buffers & Shaders (SSAO + Bilateral Blur + FXAA)
// ---------------------------------------------------------------------------

struct alignas(16) SsaoConstants {
    D3DMATRIX proj;      //  64 bytes: captured 3D world projection matrix (row-vector)
    D3DMATRIX invProj;   //  64 bytes: inverse of proj
    float vpUvRect[4];   //  16 bytes: xy = vpOffset / rtSize, zw = vpSize / rtSize
    float texelSize[4];  //  16 bytes: xy = 1 / depthSize, zw = 1 / aoSize
    float params[4];     //  16 bytes: x = radius (world units), y = bias, z = strength, w = forwardZSign (+1/-1)
    float blurParams[4]; //  16 bytes: xy = blurDir ((1,0) or (0,1)), z = isOrtho (1/0), w = minAo
};
static_assert(sizeof(SsaoConstants) == 192, "SsaoConstants exact size check");
static_assert(sizeof(SsaoConstants) % 16 == 0, "SsaoConstants must be 16-byte aligned");

struct alignas(16) FxaaConstants {
    float texelSize[4];  // 16 bytes: xy = 1 / rtSize, zw = rtSize
    float vpUvRect[4];   // 16 bytes: xy = vpOffset / rtSize, zw = vpSize / rtSize
    float vpUvBounds[4]; // 16 bytes: xy = min clamped UV inside viewport, zw = max clamped UV inside viewport
    float params[4];     // 16 bytes: x = contrastThreshold (0.0625), y = relativeThreshold (0.125), z = subpixelBlend (0.75), w = unused
};
static_assert(sizeof(FxaaConstants) == 64, "FxaaConstants exact size check");
static_assert(sizeof(FxaaConstants) % 16 == 0, "FxaaConstants must be 16-byte aligned");

inline constexpr const char kPostProcessHlslSource[] = R"HLSL(
// Soldiers of Anarchy: Basov Works - Clean-Room Stage 4 SSAO & 3D-Only FXAA Shaders (SM 4.0)

cbuffer SsaoCB : register(b0)
{
    row_major float4x4 gSsaoProj;
    row_major float4x4 gSsaoInvProj;
    float4 gSsaoVpUvRect;    // xy = offset, zw = scale
    float4 gSsaoTexelSize;   // xy = invDepthSize, zw = invAoSize
    float4 gSsaoParams;      // x = radius, y = bias, z = strength, w = forwardZSign (+1/-1)
    float4 gSsaoBlurParams;  // xy = blurDir, z = isOrtho (1/0), w = minAo
};

cbuffer FxaaCB : register(b1)
{
    float4 gFxaaTexelSize;   // xy = invRtSize, zw = rtSize
    float4 gFxaaVpUvRect;    // xy = offset, zw = scale
    float4 gFxaaVpUvBounds;  // xy = minUv, zw = maxUv
    float4 gFxaaParams;      // x = contrastThreshold, y = relativeThreshold, z = subpixelBlend
};

Texture2D    gPostTex0       : register(t0); // Depth (R32_FLOAT) for SSAO passes; Color scratch for FXAA
Texture2D    gPostTex1       : register(t1); // AO input for Blur / Composite passes
SamplerState gPostPointSamp  : register(s0);
SamplerState gPostLinearSamp : register(s1);

struct PostVSOut
{
    float4 pos : SV_Position;
    float2 uv  : TEXCOORD0;
};

PostVSOut PostProcessVSMain(uint vid : SV_VertexID)
{
    float2 uv = float2((vid << 1) & 2, vid & 2);
    PostVSOut o;
    o.pos = float4(uv.x * 2.0f - 1.0f, 1.0f - uv.y * 2.0f, 0.0f, 1.0f);
    o.uv = uv;
    return o;
}

float3 ReconstructViewPos(float2 vpUv, float depth)
{
    float4 ndc = float4(vpUv.x * 2.0f - 1.0f, 1.0f - vpUv.y * 2.0f, depth, 1.0f);
    float4 viewH = mul(ndc, gSsaoInvProj);
    float invW = (abs(viewH.w) > 1.0e-7f) ? (1.0f / viewH.w) : 1.0f;
    return viewH.xyz * invW;
}

void GetDepthViewportBounds(out float2 depthSize, out int2 vpMinPx, out int2 vpMaxPx)
{
    uint dw = 1u;
    uint dh = 1u;
    gPostTex0.GetDimensions(dw, dh);
    depthSize = float2((float)dw, (float)dh);
    int2 maxTex = int2((int)dw - 1, (int)dh - 1);
    vpMinPx = clamp((int2)floor(gSsaoVpUvRect.xy * depthSize + 0.5f), int2(0, 0), maxTex);
    int2 vpEndPx = (int2)floor((gSsaoVpUvRect.xy + gSsaoVpUvRect.zw) * depthSize + 0.5f);
    vpMaxPx = clamp(vpEndPx - int2(1, 1), vpMinPx, maxTex);
}

// Maps viewport-local UV [0..1] to an exact integer full-res depth texel without landing on
// integer texel boundaries when SSAO runs at half resolution (where (y_half+0.5)/(H/2)*H == 2*y_half+1.0).
// Subtracting 0.25 texels keeps both 2:1 half-res (2*y+0.75) and 1:1 full-res (y+0.25) safely
// away from integer boundaries so point-sampling rounding flips can never duplicate a neighbor texel.
int2 DepthTexelFromVpUv(float2 vpUv, float2 depthSize, int2 vpMinPx, int2 vpMaxPx)
{
    float2 depthPx = (gSsaoVpUvRect.xy + vpUv * gSsaoVpUvRect.zw) * depthSize;
    return clamp((int2)floor(depthPx - 0.25f), vpMinPx, vpMaxPx);
}

// 16-tap stratified Poisson hemisphere kernel (z strictly above tangent plane to prevent flat-plane self-occlusion).
static const float3 kSsaoKernel[16] =
{
    float3( 0.145f,  0.048f,  0.140f),
    float3(-0.122f,  0.172f,  0.150f),
    float3( 0.036f, -0.232f,  0.165f),
    float3( 0.264f,  0.102f,  0.175f),
    float3(-0.282f, -0.148f,  0.195f),
    float3( 0.092f,  0.348f,  0.210f),
    float3( 0.362f, -0.198f,  0.230f),
    float3(-0.405f,  0.188f,  0.250f),
    float3(-0.148f, -0.458f,  0.270f),
    float3( 0.490f,  0.228f,  0.295f),
    float3(-0.252f,  0.520f,  0.320f),
    float3(-0.570f, -0.242f,  0.350f),
    float3( 0.318f, -0.585f,  0.380f),
    float3( 0.665f, -0.188f,  0.415f),
    float3(-0.502f,  0.555f,  0.455f),
    float3(-0.128f, -0.790f,  0.495f)
};

float4 SsaoPSMain(PostVSOut i) : SV_Target
{
    float2 depthSize;
    int2 vpMinPx;
    int2 vpMaxPx;
    GetDepthViewportBounds(depthSize, vpMinPx, vpMaxPx);

    int2 tc = DepthTexelFromVpUv(i.uv, depthSize, vpMinPx, vpMaxPx);
    float centerDepth = gPostTex0.Load(int3(tc, 0)).r;

    // Skip sky / far plane and invalid depth.
    if (centerDepth >= 0.9999f || centerDepth <= 0.0f)
    {
        return float4(1.0f, 1.0f, 1.0f, 1.0f);
    }

    float2 safeVpScale = max(gSsaoVpUvRect.zw, float2(1.0e-5f, 1.0e-5f));
    float2 vpStep = gSsaoTexelSize.xy / safeVpScale;
    float2 vpUvC = (((float2)tc + 0.5f) * gSsaoTexelSize.xy - gSsaoVpUvRect.xy) / safeVpScale;
    float3 P = ReconstructViewPos(vpUvC, centerDepth);

    // 4-tap integer-texel depth-neighbor face normal reconstruction (guarantees strictly distinct
    // +/-1 full-res depth texels and exact texel-center UV alignment, preventing half-res banding).
    int2 tcR = int2(min(tc.x + 1, vpMaxPx.x), tc.y);
    int2 tcL = int2(max(tc.x - 1, vpMinPx.x), tc.y);
    int2 tcD = int2(tc.x, min(tc.y + 1, vpMaxPx.y));
    int2 tcU = int2(tc.x, max(tc.y - 1, vpMinPx.y));

    float dR = gPostTex0.Load(int3(tcR, 0)).r;
    float dL = gPostTex0.Load(int3(tcL, 0)).r;
    float dD = gPostTex0.Load(int3(tcD, 0)).r;
    float dU = gPostTex0.Load(int3(tcU, 0)).r;

    bool validR = (tc.x < vpMaxPx.x) && (dR < 0.9999f) && (dR > 0.0f);
    bool validL = (tc.x > vpMinPx.x) && (dL < 0.9999f) && (dL > 0.0f);
    bool validD = (tc.y < vpMaxPx.y) && (dD < 0.9999f) && (dD > 0.0f);
    bool validU = (tc.y > vpMinPx.y) && (dU < 0.9999f) && (dU > 0.0f);

    if ((!validR && !validL) || (!validD && !validU))
    {
        return float4(1.0f, 1.0f, 1.0f, 1.0f);
    }

    float3 pR = ReconstructViewPos(vpUvC + float2(vpStep.x, 0.0f), dR);
    float3 pL = ReconstructViewPos(vpUvC - float2(vpStep.x, 0.0f), dL);
    float3 pD = ReconstructViewPos(vpUvC + float2(0.0f, vpStep.y), dD);
    float3 pU = ReconstructViewPos(vpUvC - float2(0.0f, vpStep.y), dU);

    float3 dxR = pR - P;
    float3 dxL = P - pL;
    float3 dPdx = (validR && (!validL || abs(dxR.z) < abs(dxL.z))) ? dxR : dxL;

    float3 dyD = pD - P;
    float3 dyU = P - pU;
    float3 dPdy = (validD && (!validU || abs(dyD.z) < abs(dyU.z))) ? dyD : dyU;

    float3 rawN = cross(dPdx, dPdy);
    float nLenSq = dot(rawN, rawN);
    if (nLenSq <= 1.0e-12f)
    {
        return float4(1.0f, 1.0f, 1.0f, 1.0f);
    }
    float3 N = rawN * rsqrt(nLenSq);

    float forwardZSign = gSsaoParams.w;
    float3 toCam = (gSsaoBlurParams.z > 0.5f) ? float3(0.0f, 0.0f, -forwardZSign) : (-P);
    if (dot(N, toCam) < 0.0f)
    {
        N = -N;
    }

    // Per-pixel Interleaved Gradient Noise rotation for smooth high-frequency hemisphere distribution.
    float ign = frac(52.9829189f * frac(dot(floor(i.pos.xy), float2(0.06711056f, 0.00583715f))));
    float angle = ign * 6.2831853f;
    float ca = cos(angle);
    float sa = sin(angle);

    float3 upRef = (abs(N.z) < 0.99f) ? float3(0.0f, 0.0f, 1.0f) : float3(1.0f, 0.0f, 0.0f);
    float3 baseT = normalize(cross(upRef, N));
    float3 baseB = cross(N, baseT);
    float3 T = baseT * ca + baseB * sa;
    float3 B = -baseT * sa + baseB * ca;

    float radius = max(gSsaoParams.x, 0.05f);
    float viewDist = max(abs(P.z), 1.0f);
    float bias = max(gSsaoParams.y, viewDist * 0.0025f);
    float occlusion = 0.0f;

    [unroll]
    for (uint k = 0u; k < 16u; ++k)
    {
        float3 off = kSsaoKernel[k];
        float3 sampleView = P + (T * off.x + B * off.y + N * off.z) * radius;
        float4 sampleClip = mul(float4(sampleView, 1.0f), gSsaoProj);
        if (abs(sampleClip.w) <= 1.0e-5f)
        {
            continue;
        }
        float3 sampleNdc = sampleClip.xyz / sampleClip.w;
        float2 sampleVpUv = float2(sampleNdc.x * 0.5f + 0.5f, 0.5f - sampleNdc.y * 0.5f);
        if (sampleVpUv.x < 0.0f || sampleVpUv.x > 1.0f || sampleVpUv.y < 0.0f || sampleVpUv.y > 1.0f)
        {
            continue;
        }

        float2 sampleDepthPx = (gSsaoVpUvRect.xy + sampleVpUv * gSsaoVpUvRect.zw) * depthSize;
        int2 occTc = clamp((int2)floor(sampleDepthPx), vpMinPx, vpMaxPx);
        float occDepth = gPostTex0.Load(int3(occTc, 0)).r;
        if (occDepth >= 0.9999f || occDepth <= 0.0f)
        {
            continue;
        }

        float2 occVpUv = (((float2)occTc + 0.5f) * gSsaoTexelSize.xy - gSsaoVpUvRect.xy) / safeVpScale;
        float3 occView = ReconstructViewPos(occVpUv, occDepth);
        float dz = (sampleView.z - occView.z) * forwardZSign;
        if (dz > bias)
        {
            float depthDiff = abs(P.z - occView.z);
            float rangeCheck = 1.0f - smoothstep(radius * 0.75f, radius * 2.2f, depthDiff);
            occlusion += rangeCheck;
        }
    }

    float rawAo = saturate(1.0f - (occlusion * (1.0f / 16.0f)));
    return float4(rawAo, rawAo, rawAo, 1.0f);
}

static const float kBilateralWeights[4] = { 0.24f, 0.20f, 0.12f, 0.06f };

float4 SsaoBlurPSMain(PostVSOut i) : SV_Target
{
    float2 depthSize;
    int2 vpMinPx;
    int2 vpMaxPx;
    GetDepthViewportBounds(depthSize, vpMinPx, vpMaxPx);

    int2 tc = DepthTexelFromVpUv(i.uv, depthSize, vpMinPx, vpMaxPx);
    float centerDepth = gPostTex0.Load(int3(tc, 0)).r;
    if (centerDepth >= 0.9999f || centerDepth <= 0.0f)
    {
        return float4(1.0f, 1.0f, 1.0f, 1.0f);
    }

    float centerZ = ReconstructViewPos(i.uv, centerDepth).z;
    float centerAo = gPostTex1.SampleLevel(gPostPointSamp, i.uv, 0.0f).r;

    float radius = max(gSsaoParams.x, 0.05f);
    float depthSigma = max(radius * 0.45f, abs(centerZ) * 0.015f);
    float invTwoSigmaSq = 1.0f / max(2.0f * depthSigma * depthSigma, 1.0e-5f);

    float2 stepUv = gSsaoBlurParams.xy * gSsaoTexelSize.zw;
    float aoSum = centerAo * kBilateralWeights[0];
    float weightSum = kBilateralWeights[0];

    [unroll]
    for (int k = 1; k <= 3; ++k)
    {
        float spatialW = kBilateralWeights[k];
        float2 delta = stepUv * (float)k;

        float2 uvPos = saturate(i.uv + delta);
        int2 tcPos = DepthTexelFromVpUv(uvPos, depthSize, vpMinPx, vpMaxPx);
        float dPos = gPostTex0.Load(int3(tcPos, 0)).r;
        if (dPos < 0.9999f && dPos > 0.0f)
        {
            float zPos = ReconstructViewPos(uvPos, dPos).z;
            float dz = zPos - centerZ;
            float w = spatialW * exp(-(dz * dz) * invTwoSigmaSq);
            aoSum += gPostTex1.SampleLevel(gPostPointSamp, uvPos, 0.0f).r * w;
            weightSum += w;
        }

        float2 uvNeg = saturate(i.uv - delta);
        int2 tcNeg = DepthTexelFromVpUv(uvNeg, depthSize, vpMinPx, vpMaxPx);
        float dNeg = gPostTex0.Load(int3(tcNeg, 0)).r;
        if (dNeg < 0.9999f && dNeg > 0.0f)
        {
            float zNeg = ReconstructViewPos(uvNeg, dNeg).z;
            float dz = zNeg - centerZ;
            float w = spatialW * exp(-(dz * dz) * invTwoSigmaSq);
            aoSum += gPostTex1.SampleLevel(gPostPointSamp, uvNeg, 0.0f).r * w;
            weightSum += w;
        }
    }

    float blurredAo = saturate(aoSum / max(weightSum, 1.0e-5f));
    return float4(blurredAo, blurredAo, blurredAo, 1.0f);
}

float4 SsaoCompositePSMain(PostVSOut i) : SV_Target
{
    float2 depthSize;
    int2 vpMinPx;
    int2 vpMaxPx;
    GetDepthViewportBounds(depthSize, vpMinPx, vpMaxPx);

    int2 tc = DepthTexelFromVpUv(i.uv, depthSize, vpMinPx, vpMaxPx);
    float centerDepth = gPostTex0.Load(int3(tc, 0)).r;
    if (centerDepth >= 0.9999f || centerDepth <= 0.0f)
    {
        return float4(1.0f, 1.0f, 1.0f, 1.0f);
    }

    float ao = gPostTex1.SampleLevel(gPostLinearSamp, i.uv, 0.0f).r;
    float strength = clamp(gSsaoParams.z, 0.0f, 1.5f);
    float minAo = clamp(gSsaoBlurParams.w, 0.1f, 1.0f);
    float occ = saturate(1.0f - ao);
    float factor = max(minAo, saturate(1.0f - occ * strength));
    return float4(factor, factor, factor, 1.0f);
}

float FxaaLuma(float3 rgb)
{
    return dot(rgb, float3(0.299f, 0.587f, 0.114f));
}

float2 ClampFxaaUv(float2 uv)
{
    return clamp(uv, gFxaaVpUvBounds.xy, gFxaaVpUvBounds.zw);
}

static const float kFxaaStepScale[8] = { 1.0f, 1.0f, 1.0f, 1.0f, 1.5f, 2.0f, 2.0f, 4.0f };

float4 FxaaPSMain(PostVSOut i) : SV_Target
{
    float2 texel = gFxaaTexelSize.xy;
    float2 uv = ClampFxaaUv(gFxaaVpUvRect.xy + i.uv * gFxaaVpUvRect.zw);

    float4 rgbaM = gPostTex0.SampleLevel(gPostLinearSamp, uv, 0.0f);
    float lumaM = FxaaLuma(rgbaM.rgb);
    float lumaN = FxaaLuma(gPostTex0.SampleLevel(gPostLinearSamp, ClampFxaaUv(uv + float2(0.0f, -texel.y)), 0.0f).rgb);
    float lumaS = FxaaLuma(gPostTex0.SampleLevel(gPostLinearSamp, ClampFxaaUv(uv + float2(0.0f,  texel.y)), 0.0f).rgb);
    float lumaW = FxaaLuma(gPostTex0.SampleLevel(gPostLinearSamp, ClampFxaaUv(uv + float2(-texel.x, 0.0f)), 0.0f).rgb);
    float lumaE = FxaaLuma(gPostTex0.SampleLevel(gPostLinearSamp, ClampFxaaUv(uv + float2( texel.x, 0.0f)), 0.0f).rgb);

    float lumaMin = min(lumaM, min(min(lumaN, lumaS), min(lumaW, lumaE)));
    float lumaMax = max(lumaM, max(max(lumaN, lumaS), max(lumaW, lumaE)));
    float lumaRange = lumaMax - lumaMin;

    float threshold = max(gFxaaParams.x, lumaMax * gFxaaParams.y);
    if (lumaRange < threshold)
    {
        return rgbaM;
    }

    float lumaNW = FxaaLuma(gPostTex0.SampleLevel(gPostLinearSamp, ClampFxaaUv(uv + float2(-texel.x, -texel.y)), 0.0f).rgb);
    float lumaNE = FxaaLuma(gPostTex0.SampleLevel(gPostLinearSamp, ClampFxaaUv(uv + float2( texel.x, -texel.y)), 0.0f).rgb);
    float lumaSW = FxaaLuma(gPostTex0.SampleLevel(gPostLinearSamp, ClampFxaaUv(uv + float2(-texel.x,  texel.y)), 0.0f).rgb);
    float lumaSE = FxaaLuma(gPostTex0.SampleLevel(gPostLinearSamp, ClampFxaaUv(uv + float2( texel.x,  texel.y)), 0.0f).rgb);

    float lumaNS = lumaN + lumaS;
    float lumaWE = lumaW + lumaE;
    float lumaCorners = lumaNW + lumaNE + lumaSW + lumaSE;

    // Subpixel aliasing blend factor.
    float lumaAvg = (2.0f * (lumaNS + lumaWE) + lumaCorners) * (1.0f / 12.0f);
    float subpix = saturate(abs(lumaAvg - lumaM) / max(lumaRange, 1.0e-5f));
    float subpixSmooth = smoothstep(0.0f, 1.0f, subpix);
    float subpixBlend = subpixSmooth * subpixSmooth * gFxaaParams.z;

    // Dominant edge orientation (horizontal vs vertical).
    float edgeH = abs(-2.0f * lumaW + (lumaNW + lumaSW))
                + abs(-2.0f * lumaM + lumaNS) * 2.0f
                + abs(-2.0f * lumaE + (lumaNE + lumaSE));
    float edgeV = abs(-2.0f * lumaN + (lumaNW + lumaNE))
                + abs(-2.0f * lumaM + lumaWE) * 2.0f
                + abs(-2.0f * lumaS + (lumaSW + lumaSE));
    bool isHorizontal = (edgeH >= edgeV);

    float luma1 = isHorizontal ? lumaN : lumaW;
    float luma2 = isHorizontal ? lumaS : lumaE;
    float grad1 = abs(luma1 - lumaM);
    float grad2 = abs(luma2 - lumaM);
    bool is1Steeper = (grad1 >= grad2);

    float stepLength = isHorizontal ? texel.y : texel.x;
    float gradScaled = 0.25f * max(grad1, grad2);
    float lumaLocalAvg = 0.0f;
    if (is1Steeper)
    {
        stepLength = -stepLength;
        lumaLocalAvg = 0.5f * (luma1 + lumaM);
    }
    else
    {
        lumaLocalAvg = 0.5f * (luma2 + lumaM);
    }

    float2 edgeUv = uv;
    if (isHorizontal)
    {
        edgeUv.y += stepLength * 0.5f;
    }
    else
    {
        edgeUv.x += stepLength * 0.5f;
    }

    float2 tangentStep = isHorizontal ? float2(texel.x, 0.0f) : float2(0.0f, texel.y);
    float2 uvNeg = edgeUv - tangentStep;
    float2 uvPos = edgeUv + tangentStep;

    float lumaEndNeg = FxaaLuma(gPostTex0.SampleLevel(gPostLinearSamp, ClampFxaaUv(uvNeg), 0.0f).rgb) - lumaLocalAvg;
    float lumaEndPos = FxaaLuma(gPostTex0.SampleLevel(gPostLinearSamp, ClampFxaaUv(uvPos), 0.0f).rgb) - lumaLocalAvg;
    bool reachedNeg = (abs(lumaEndNeg) >= gradScaled);
    bool reachedPos = (abs(lumaEndPos) >= gradScaled);

    [unroll]
    for (int s = 1; s < 8; ++s)
    {
        if (reachedNeg && reachedPos)
        {
            break;
        }
        float2 stride = tangentStep * kFxaaStepScale[s];
        if (!reachedNeg)
        {
            uvNeg -= stride;
            lumaEndNeg = FxaaLuma(gPostTex0.SampleLevel(gPostLinearSamp, ClampFxaaUv(uvNeg), 0.0f).rgb) - lumaLocalAvg;
            reachedNeg = (abs(lumaEndNeg) >= gradScaled);
        }
        if (!reachedPos)
        {
            uvPos += stride;
            lumaEndPos = FxaaLuma(gPostTex0.SampleLevel(gPostLinearSamp, ClampFxaaUv(uvPos), 0.0f).rgb) - lumaLocalAvg;
            reachedPos = (abs(lumaEndPos) >= gradScaled);
        }
    }

    float distNeg = isHorizontal ? (uv.x - uvNeg.x) : (uv.y - uvNeg.y);
    float distPos = isHorizontal ? (uvPos.x - uv.x) : (uvPos.y - uv.y);
    bool negCloser = (distNeg < distPos);
    float distMin = min(distNeg, distPos);
    float spanLength = max(distNeg + distPos, 1.0e-5f);

    bool centerBelowAvg = (lumaM < lumaLocalAvg);
    float chosenEndDelta = negCloser ? lumaEndNeg : lumaEndPos;
    bool correctVariation = ((chosenEndDelta < 0.0f) != centerBelowAvg);

    float edgeBlend = correctVariation ? max(0.0f, 0.5f - (distMin / spanLength)) : 0.0f;
    float finalBlend = max(edgeBlend, subpixBlend);

    float2 finalUv = uv;
    if (isHorizontal)
    {
        finalUv.y += finalBlend * stepLength;
    }
    else
    {
        finalUv.x += finalBlend * stepLength;
    }

    float3 filteredRgb = gPostTex0.SampleLevel(gPostLinearSamp, ClampFxaaUv(finalUv), 0.0f).rgb;
    return float4(filteredRgb, rgbaM.a);
}
)HLSL";

// ---------------------------------------------------------------------------
// Stage 4 Screen-Space Loot Highlight Overlay (Post-FXAA, Pre-HUD at WorldEnd)
// ---------------------------------------------------------------------------

struct LootOverlayVertex {
    float pos[2];   // Clip-space NDC x, y (-1..+1)
    float color[4]; // RGBA float4 (0..1)
};
static_assert(sizeof(LootOverlayVertex) == 24, "LootOverlayVertex must be tightly packed 24 bytes");
static_assert(std::is_trivially_copyable_v<LootOverlayVertex>, "LootOverlayVertex must be POD");

inline constexpr D3D11_INPUT_ELEMENT_DESC kLootOverlayInputElements[] = {
    {"POSITION", 0, DXGI_FORMAT_R32G32_FLOAT,       0, static_cast<UINT>(offsetof(LootOverlayVertex, pos)),   D3D11_INPUT_PER_VERTEX_DATA, 0},
    {"COLOR",    0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, static_cast<UINT>(offsetof(LootOverlayVertex, color)), D3D11_INPUT_PER_VERTEX_DATA, 0},
};
inline constexpr UINT kLootOverlayInputElementCount =
    static_cast<UINT>(sizeof(kLootOverlayInputElements) / sizeof(kLootOverlayInputElements[0]));

struct ProjectedLootMarker {
    float screenX = 0.0f;
    float screenY = 0.0f;
    uint32_t kind = dx7_bridge::kLootMarkerKindItem;
};

struct ProjectedPauseSegment {
    float x0 = 0.0f;
    float y0 = 0.0f;
    float x1 = 0.0f;
    float y1 = 0.0f;
    uint32_t flags = 0u;
};

struct ProjectedPauseMarker {
    float screenX = 0.0f;
    float screenY = 0.0f;
    uint32_t kind = dx7_bridge::kPauseMarkerKindAllyDest;
    float alpha = 1.0f;
};

// Pure slow-breathing fade curve for the TopCenter PAUSE / ПАУЗА banner.
// Starts at peak alpha (0.94) at elapsedSeconds == 0 and smoothly breathes down to 0.38
// and back over a 2.8-second period.
inline float ComputePauseBannerPulseAlpha(double elapsedSeconds) noexcept {
    constexpr double kPeriodSeconds = 2.8;
    constexpr double kTwoPi = 6.28318530717958647692;
    constexpr float kMinAlpha = 0.38f;
    constexpr float kMaxAlpha = 0.94f;
    if (!std::isfinite(elapsedSeconds) || elapsedSeconds < 0.0) {
        return kMaxAlpha;
    }
    const double wrapped = std::fmod(elapsedSeconds, kPeriodSeconds);
    const double wave = 0.5 + 0.5 * std::cos((wrapped / kPeriodSeconds) * kTwoPi);
    return kMinAlpha + (kMaxAlpha - kMinAlpha) * static_cast<float>(wave);
}

inline constexpr const char kLootOverlayHlslSource[] = R"HLSL(
// Soldiers of Anarchy: Basov Works - Clean-Room Stage 4 Loot Overlay Shader (SM 4.0)

struct LootVSIn
{
    float2 pos   : POSITION;
    float4 color : COLOR0;
};

struct LootVSOut
{
    float4 pos   : SV_Position;
    float4 color : COLOR0;
};

LootVSOut LootOverlayVSMain(LootVSIn i)
{
    LootVSOut o;
    o.pos = float4(i.pos, 0.0f, 1.0f);
    o.color = i.color;
    return o;
}

float4 LootOverlayPSMain(LootVSOut i) : SV_Target
{
    return i.color;
}
)HLSL";

#ifdef BW_ENABLE_CAPTURE_AB
// ---------------------------------------------------------------------------
// Capture Downsample Pass (Fullscreen Box/Bilinear Filter -> R8G8B8A8_UNORM)
// ---------------------------------------------------------------------------

struct alignas(16) CaptureDownsampleConstants {
    float sampleOffset[4]; // xy = UV box-filter offset (0.25 / dstSize when scaling, 0 at 1:1), zw = unused
};
static_assert(sizeof(CaptureDownsampleConstants) == 16, "CaptureDownsampleConstants must be 16-byte aligned");

inline constexpr const char kCaptureDownsampleHlslSource[] = R"HLSL(
// Soldiers of Anarchy: Basov Works - Clean-Room Capture Downsample Shader (SM 4.0)

cbuffer CaptureDownsampleCB : register(b0)
{
    float4 gDownsampleOffset; // xy = UV half-pixel box offset (0 when 1:1)
};

Texture2D    gDownSrcTex  : register(t0);
SamplerState gDownLinSamp : register(s0);

struct DownVSOut
{
    float4 pos : SV_Position;
    float2 uv  : TEXCOORD0;
};

DownVSOut CaptureDownsampleVSMain(uint vid : SV_VertexID)
{
    float2 uv = float2((vid << 1) & 2, vid & 2);
    DownVSOut o;
    o.pos = float4(uv.x * 2.0f - 1.0f, 1.0f - uv.y * 2.0f, 0.0f, 1.0f);
    o.uv = uv;
    return o;
}

float4 CaptureDownsamplePSMain(DownVSOut i) : SV_Target
{
    float2 off = gDownsampleOffset.xy;
    float3 rgb;
    if (off.x > 0.0f || off.y > 0.0f)
    {
        float3 c0 = gDownSrcTex.SampleLevel(gDownLinSamp, saturate(i.uv + float2(-off.x, -off.y)), 0.0f).rgb;
        float3 c1 = gDownSrcTex.SampleLevel(gDownLinSamp, saturate(i.uv + float2( off.x, -off.y)), 0.0f).rgb;
        float3 c2 = gDownSrcTex.SampleLevel(gDownLinSamp, saturate(i.uv + float2(-off.x,  off.y)), 0.0f).rgb;
        float3 c3 = gDownSrcTex.SampleLevel(gDownLinSamp, saturate(i.uv + float2( off.x,  off.y)), 0.0f).rgb;
        rgb = 0.25f * (c0 + c1 + c2 + c3);
    }
    else
    {
        rgb = gDownSrcTex.SampleLevel(gDownLinSamp, i.uv, 0.0f).rgb;
    }
    return float4(rgb, 1.0f);
}
)HLSL";
#endif // BW_ENABLE_CAPTURE_AB

} // namespace bw::dx7
