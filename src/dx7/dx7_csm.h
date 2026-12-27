#pragma once

#include "dx7/dx7_abi.h"
#include "dx7/dx7_config.h"

#include <cstdint>

namespace bw::dx7 {

inline constexpr uint32_t kCsmCascadeCount = 3u;
inline constexpr float kDefaultCsmCasterPullback = 120.0f;

// Single orthographic light-space cascade with texel-snapped bounds.
struct CsmCascade {
    D3DMATRIX lightView{};
    D3DMATRIX lightProj{};
    D3DMATRIX lightViewProj{}; // row-vector: worldPos * lightViewProj -> light clip space
    float splitNear = 0.0f;
    float splitFar = 0.0f;
    float worldUnitsPerTexel = 0.0f;
    float orthoWidth = 0.0f;
    float orthoHeight = 0.0f;
    float lightNearZ = 0.0f;
    float lightFarZ = 0.0f;
};

// Complete per-frame 3-cascade CSM frame parameters computed from the active camera and sun light.
struct CsmFrameData {
    bool valid = false;
    uint32_t resolution = 4096u;
    float sunDirection[3]{0.0f, -1.0f, 0.0f}; // Normalized light travel direction (from sun toward scene)
    float cameraWorldPos[3]{0.0f, 0.0f, 0.0f};
    float splitDistances[kCsmCascadeCount]{18.0f, 55.0f, 135.0f};
    float softness = 0.65f;
    float strength = 0.85f;
    CsmCascade cascades[kCsmCascadeCount]{};
};

// Snaps shadow map resolution to the supported set {1024, 2048, 4096}.
uint32_t SanitizeCsmResolution(uint32_t resolution) noexcept;

// General double-precision 4x4 matrix inversion (row-vector D3DMATRIX).
// Returns false if the matrix is singular or contains non-finite values.
bool InvertD3DMatrix(const D3DMATRIX& m, D3DMATRIX& outInv) noexcept;

// Computes 3 texel-snapped orthographic light-space cascades from the captured main-scene
// camera VIEW/PROJECTION matrices, directional sun travel direction (D3DLIGHT7::dvDirection),
// and ShadowsConfig. Pulls each cascade's light-space near plane backward by casterPullback
// world units to capture tall off-frustum shadow casters.
CsmFrameData ComputeCsmCascades(
    const D3DMATRIX& cameraView,
    const D3DMATRIX& cameraProj,
    const D3DVECTOR& sunDirection,
    const ShadowsConfig& config,
    float casterPullback = kDefaultCsmCasterPullback
) noexcept;

} // namespace bw::dx7
