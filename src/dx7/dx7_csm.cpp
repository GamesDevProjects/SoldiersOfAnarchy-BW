#include "dx7/dx7_csm.h"

#include "dx7/dx7_state.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace bw::dx7 {

namespace {

struct Vec3 {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
};

Vec3 operator+(const Vec3& a, const Vec3& b) noexcept {
    return {a.x + b.x, a.y + b.y, a.z + b.z};
}

Vec3 operator-(const Vec3& a, const Vec3& b) noexcept {
    return {a.x - b.x, a.y - b.y, a.z - b.z};
}

Vec3 operator*(const Vec3& a, float s) noexcept {
    return {a.x * s, a.y * s, a.z * s};
}

float Dot(const Vec3& a, const Vec3& b) noexcept {
    return a.x * b.x + a.y * b.y + a.z * b.z;
}

Vec3 Cross(const Vec3& a, const Vec3& b) noexcept {
    return {
        a.y * b.z - a.z * b.y,
        a.z * b.x - a.x * b.z,
        a.x * b.y - a.y * b.x
    };
}

float LengthSq(const Vec3& v) noexcept {
    return Dot(v, v);
}

float Length(const Vec3& v) noexcept {
    return std::sqrt(LengthSq(v));
}

bool TryNormalize(const Vec3& v, Vec3& out) noexcept {
    const float lenSq = LengthSq(v);
    if (!std::isfinite(lenSq) || lenSq <= 1.0e-12f) {
        return false;
    }
    const float invLen = 1.0f / std::sqrt(lenSq);
    out = {v.x * invLen, v.y * invLen, v.z * invLen};
    return true;
}

bool IsMatrixFinite(const D3DMATRIX& m) noexcept {
    for (int r = 0; r < 4; ++r) {
        for (int c = 0; c < 4; ++c) {
            if (!std::isfinite(m.m[r][c])) {
                return false;
            }
        }
    }
    return true;
}

bool TransformPointProjective(const Vec3& p, const D3DMATRIX& m, Vec3& out) noexcept {
    const float x = p.x * m.m[0][0] + p.y * m.m[1][0] + p.z * m.m[2][0] + m.m[3][0];
    const float y = p.x * m.m[0][1] + p.y * m.m[1][1] + p.z * m.m[2][1] + m.m[3][1];
    const float z = p.x * m.m[0][2] + p.y * m.m[1][2] + p.z * m.m[2][2] + m.m[3][2];
    const float w = p.x * m.m[0][3] + p.y * m.m[1][3] + p.z * m.m[2][3] + m.m[3][3];
    if (!std::isfinite(w) || std::fabs(w) <= 1.0e-7f) {
        return false;
    }
    const float invW = 1.0f / w;
    out = {x * invW, y * invW, z * invW};
    return std::isfinite(out.x) && std::isfinite(out.y) && std::isfinite(out.z);
}

Vec3 TransformPointAffine(const Vec3& p, const D3DMATRIX& m) noexcept {
    return {
        p.x * m.m[0][0] + p.y * m.m[1][0] + p.z * m.m[2][0] + m.m[3][0],
        p.x * m.m[0][1] + p.y * m.m[1][1] + p.z * m.m[2][1] + m.m[3][1],
        p.x * m.m[0][2] + p.y * m.m[1][2] + p.z * m.m[2][2] + m.m[3][2]
    };
}

// Left-handed D3D off-center orthographic projection mapping:
//   x in [minX, maxX] -> [-1, +1]
//   y in [minY, maxY] -> [-1, +1]
//   z in [minZ, maxZ] -> [ 0, +1]
D3DMATRIX MakeOrthoOffCenterLH(
    float minX,
    float maxX,
    float minY,
    float maxY,
    float minZ,
    float maxZ
) noexcept {
    D3DMATRIX m{};
    const float invW = 1.0f / (maxX - minX);
    const float invH = 1.0f / (maxY - minY);
    const float invD = 1.0f / (maxZ - minZ);

    m.m[0][0] = 2.0f * invW;
    m.m[1][1] = 2.0f * invH;
    m.m[2][2] = invD;
    m.m[3][0] = -(maxX + minX) * invW;
    m.m[3][1] = -(maxY + minY) * invH;
    m.m[3][2] = -minZ * invD;
    m.m[3][3] = 1.0f;
    return m;
}

} // namespace

uint32_t SanitizeCsmResolution(uint32_t resolution) noexcept {
    if (resolution <= 1024u) {
        return 1024u;
    }
    if (resolution <= 2048u) {
        return 2048u;
    }
    return 4096u;
}

bool InvertD3DMatrix(const D3DMATRIX& m, D3DMATRIX& outInv) noexcept {
    if (!IsMatrixFinite(m)) {
        return false;
    }

    double aug[4][8]{};
    for (int r = 0; r < 4; ++r) {
        for (int c = 0; c < 4; ++c) {
            aug[r][c] = static_cast<double>(m.m[r][c]);
            aug[r][c + 4] = (r == c) ? 1.0 : 0.0;
        }
    }

    for (int col = 0; col < 4; ++col) {
        int pivotRow = col;
        double maxAbs = std::fabs(aug[col][col]);
        for (int r = col + 1; r < 4; ++r) {
            const double val = std::fabs(aug[r][col]);
            if (val > maxAbs) {
                maxAbs = val;
                pivotRow = r;
            }
        }
        if (maxAbs <= 1.0e-12) {
            return false;
        }
        if (pivotRow != col) {
            for (int j = 0; j < 8; ++j) {
                std::swap(aug[col][j], aug[pivotRow][j]);
            }
        }

        const double invPivot = 1.0 / aug[col][col];
        for (int j = 0; j < 8; ++j) {
            aug[col][j] *= invPivot;
        }

        for (int r = 0; r < 4; ++r) {
            if (r == col) {
                continue;
            }
            const double factor = aug[r][col];
            if (factor != 0.0) {
                for (int j = 0; j < 8; ++j) {
                    aug[r][j] -= factor * aug[col][j];
                }
            }
        }
    }

    for (int r = 0; r < 4; ++r) {
        for (int c = 0; c < 4; ++c) {
            const float val = static_cast<float>(aug[r][c + 4]);
            if (!std::isfinite(val)) {
                return false;
            }
            outInv.m[r][c] = val;
        }
    }
    return true;
}

CsmFrameData ComputeCsmCascades(
    const D3DMATRIX& cameraView,
    const D3DMATRIX& cameraProj,
    const D3DVECTOR& sunDirection,
    const ShadowsConfig& config,
    float casterPullback
) noexcept {
    CsmFrameData out{};

    Vec3 lightForward{};
    if (!TryNormalize(Vec3{sunDirection.x, sunDirection.y, sunDirection.z}, lightForward)) {
        return out;
    }

    D3DMATRIX invView{};
    D3DMATRIX invProj{};
    if (!InvertD3DMatrix(cameraView, invView) || !InvertD3DMatrix(cameraProj, invProj)) {
        return out;
    }

    // Unproject the 8 NDC frustum corners into camera view space via invProj.
    static constexpr float kNdcXY[4][2] = {
        {-1.0f, -1.0f},
        { 1.0f, -1.0f},
        { 1.0f,  1.0f},
        {-1.0f,  1.0f},
    };

    Vec3 viewNear[4]{};
    Vec3 viewFar[4]{};
    float zNearAvg = 0.0f;
    float zFarAvg = 0.0f;
    for (int i = 0; i < 4; ++i) {
        if (!TransformPointProjective(Vec3{kNdcXY[i][0], kNdcXY[i][1], 0.0f}, invProj, viewNear[i]) ||
            !TransformPointProjective(Vec3{kNdcXY[i][0], kNdcXY[i][1], 1.0f}, invProj, viewFar[i])) {
            return out;
        }
        zNearAvg += viewNear[i].z;
        zFarAvg += viewFar[i].z;
    }
    zNearAvg *= 0.25f;
    zFarAvg *= 0.25f;

    const float zSpan = zFarAvg - zNearAvg;
    if (!std::isfinite(zSpan) || std::fabs(zSpan) <= 1.0e-4f) {
        return out;
    }

    const float camNearAbs = std::min(std::fabs(zNearAvg), std::fabs(zFarAvg));
    const float camFarAbs = std::max(std::fabs(zNearAvg), std::fabs(zFarAvg));
    if (camFarAbs <= camNearAbs + 1.0e-4f) {
        return out;
    }

    const uint32_t res = SanitizeCsmResolution(config.resolution);
    const float resF = static_cast<float>(res);

    float cfgC0 = std::isfinite(config.cascade0Distance) ? config.cascade0Distance : 18.0f;
    float cfgC1 = std::isfinite(config.cascade1Distance) ? config.cascade1Distance : 55.0f;
    float cfgC2 = std::isfinite(config.cascade2Distance) ? config.cascade2Distance : 135.0f;
    cfgC0 = std::clamp(cfgC0, 1.0f, 500.0f);
    cfgC1 = std::clamp(cfgC1, 2.0f, 1000.0f);
    if (cfgC1 < cfgC0 + 1.0f) {
        cfgC1 = cfgC0 + 1.0f;
    }
    cfgC2 = std::clamp(cfgC2, 3.0f, 1500.0f);
    if (cfgC2 < cfgC1 + 1.0f) {
        cfgC2 = cfgC1 + 1.0f;
    }

    // Clamp split distances cleanly against the camera frustum depth span so all 3 cascades
    // remain non-degenerate even with tight near/far planes in unit tests.
    float c2Far = std::min(cfgC2, camFarAbs);
    const float depthSpan = c2Far - camNearAbs;
    if (depthSpan <= 1.0e-3f) {
        return out;
    }
    float c1Far = std::min(cfgC1, c2Far);
    if (c1Far <= camNearAbs + 1.0e-3f || c1Far >= c2Far - 1.0e-3f) {
        c1Far = camNearAbs + depthSpan * 0.40f;
    }
    float c0Far = std::min(cfgC0, c1Far);
    if (c0Far <= camNearAbs + 1.0e-3f || c0Far >= c1Far - 1.0e-3f) {
        c0Far = camNearAbs + (c1Far - camNearAbs) * 0.35f;
    }

    // Give Cascade 1 and Cascade 2 ~18-20% overlap behind the previous split so the PS 15%
    // blend bands ([0.85*c0Far, c0Far] and [0.85*c1Far, c1Far]) are 100% covered by both cascades.
    const float c0Near = camNearAbs;
    const float c1Near = std::max(camNearAbs, c0Far * 0.80f);
    const float c2Near = std::max(camNearAbs, c1Far * 0.82f);

    const float sliceRanges[kCsmCascadeCount][2] = {
        {c0Near, c0Far},
        {c1Near, c1Far},
        {c2Near, c2Far},
    };

    // Build an orthonormal left-handed light view basis centered at world origin.
    // Using a rotation-only lightView guarantees that camera panning never alters the
    // light-space axes, making texel snapping exact under both camera pan and rotation.
    Vec3 upCandidate{0.0f, 0.0f, 1.0f};
    if (std::fabs(Dot(lightForward, upCandidate)) > 0.98f) {
        upCandidate = Vec3{0.0f, 1.0f, 0.0f};
    }

    Vec3 lightRight{};
    if (!TryNormalize(Cross(upCandidate, lightForward), lightRight)) {
        return out;
    }
    const Vec3 lightUp = Cross(lightForward, lightRight);

    D3DMATRIX lightView = MakeIdentityD3DMatrix();
    lightView.m[0][0] = lightRight.x; lightView.m[0][1] = lightUp.x; lightView.m[0][2] = lightForward.x;
    lightView.m[1][0] = lightRight.y; lightView.m[1][1] = lightUp.y; lightView.m[1][2] = lightForward.y;
    lightView.m[2][0] = lightRight.z; lightView.m[2][1] = lightUp.z; lightView.m[2][2] = lightForward.z;

    const float pullback = (std::isfinite(casterPullback) && casterPullback >= 0.0f)
        ? casterPullback
        : kDefaultCsmCasterPullback;

    const float zSign = (zSpan >= 0.0f) ? 1.0f : -1.0f;

    for (uint32_t c = 0u; c < kCsmCascadeCount; ++c) {
        const float dNear = sliceRanges[c][0];
        const float dFar = sliceRanges[c][1];

        const float tNear = ((zSign * dNear) - zNearAvg) / zSpan;
        const float tFar = ((zSign * dFar) - zNearAvg) / zSpan;

        Vec3 worldCorners[8]{};
        Vec3 centerWorld{0.0f, 0.0f, 0.0f};
        for (int i = 0; i < 4; ++i) {
            const Vec3 ray = viewFar[i] - viewNear[i];
            const Vec3 vn = viewNear[i] + ray * tNear;
            const Vec3 vf = viewNear[i] + ray * tFar;
            worldCorners[i] = TransformPointAffine(vn, invView);
            worldCorners[i + 4] = TransformPointAffine(vf, invView);
            centerWorld = centerWorld + worldCorners[i] + worldCorners[i + 4];
        }
        centerWorld = centerWorld * (1.0f / 8.0f);

        // Bounding sphere radius around frustum slice center makes ortho width/height
        // invariant to camera rotation and panning, eliminating sub-texel shadow shimmer.
        float radius = 0.0f;
        for (int i = 0; i < 8; ++i) {
            radius = std::max(radius, Length(worldCorners[i] - centerWorld));
        }
        if (!std::isfinite(radius) || radius <= 1.0e-4f) {
            return CsmFrameData{};
        }
        // Quantize radius upward slightly to avoid floating-point jitter under rotation.
        radius = std::ceil(radius * 16.0f) / 16.0f;

        const float orthoExtent = 2.0f * radius;
        const float worldUnitsPerTexel = orthoExtent / resF;

        // Transform center into light space and snap XY to exact texel grid increments.
        Vec3 centerLight = TransformPointAffine(centerWorld, lightView);
        centerLight.x = std::floor(centerLight.x / worldUnitsPerTexel) * worldUnitsPerTexel;
        centerLight.y = std::floor(centerLight.y / worldUnitsPerTexel) * worldUnitsPerTexel;

        const float minX = centerLight.x - radius;
        const float maxX = centerLight.x + radius;
        const float minY = centerLight.y - radius;
        const float maxY = centerLight.y + radius;

        // Compute tight light-space Z bounds from the 8 slice corners, then pull minZ backward
        // toward the sun so tall off-frustum casters behind the camera cast full shadows.
        float minZ = TransformPointAffine(worldCorners[0], lightView).z;
        float maxZ = minZ;
        for (int i = 1; i < 8; ++i) {
            const float lz = TransformPointAffine(worldCorners[i], lightView).z;
            minZ = std::min(minZ, lz);
            maxZ = std::max(maxZ, lz);
        }

        minZ -= pullback;
        maxZ += 10.0f;
        if (maxZ <= minZ + 1.0e-3f) {
            maxZ = minZ + 1.0f;
        }

        CsmCascade& cas = out.cascades[c];
        cas.lightView = lightView;
        cas.lightProj = MakeOrthoOffCenterLH(minX, maxX, minY, maxY, minZ, maxZ);
        cas.lightViewProj = MultiplyD3DMatrix(cas.lightView, cas.lightProj);
        cas.splitNear = dNear;
        cas.splitFar = dFar;
        cas.worldUnitsPerTexel = worldUnitsPerTexel;
        cas.orthoWidth = orthoExtent;
        cas.orthoHeight = orthoExtent;
        cas.lightNearZ = minZ;
        cas.lightFarZ = maxZ;
    }

    out.valid = true;
    out.resolution = res;
    out.sunDirection[0] = lightForward.x;
    out.sunDirection[1] = lightForward.y;
    out.sunDirection[2] = lightForward.z;
    out.cameraWorldPos[0] = invView.m[3][0];
    out.cameraWorldPos[1] = invView.m[3][1];
    out.cameraWorldPos[2] = invView.m[3][2];
    out.splitDistances[0] = c0Far;
    out.splitDistances[1] = c1Far;
    out.splitDistances[2] = c2Far;
    out.softness = std::isfinite(config.softness) ? std::clamp(config.softness, 0.25f, 4.0f) : 0.65f;
    out.strength = std::isfinite(config.strength) ? std::clamp(config.strength, 0.0f, 1.0f) : 0.85f;
    return out;
}

} // namespace bw::dx7
