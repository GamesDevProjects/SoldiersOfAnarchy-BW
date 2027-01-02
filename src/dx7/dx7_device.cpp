#include "dx7/dx7_device.h"

#include "common/bw_logger.h"
#include "dx7/dx7_bridge.h"
#include "dx7/dx7_csm.h"
#include "dx7/dx7_d3d.h"
#include "dx7/dx7_d3d11.h"
#include "dx7/dx7_ddraw.h"
#include "dx7/dx7_formats.h"
#include "dx7/dx7_guids.h"
#include "dx7/dx7_surface.h"
#include "dx7/dx7_vb.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <exception>

namespace bw::dx7 {

namespace {

std::atomic<int64_t> g_liveDeviceCount{0};

struct SurfaceReleaseGuard {
    Dx7Surface* ptr = nullptr;
    ~SurfaceReleaseGuard() {
        if (ptr) {
            ptr->Release();
        }
    }
    SurfaceReleaseGuard(const SurfaceReleaseGuard&) = delete;
    SurfaceReleaseGuard& operator=(const SurfaceReleaseGuard&) = delete;
    explicit SurfaceReleaseGuard(Dx7Surface* p) noexcept : ptr(p) {}
};

struct ZBufferMismatchInfo {
    uint32_t zWidth = 0u;
    uint32_t zHeight = 0u;
    PixelFormat zFormat = PixelFormat::Unknown;
    bool zIsDepth = false;
};

bool ValidateAttachedZBuffer(
    Dx7Surface* target,
    Dx7Surface*& outZBuffer,
    ZBufferMismatchInfo* outMismatch = nullptr,
    DeferredComReleaseList* deferredReleases = nullptr
) noexcept {
    outZBuffer = nullptr;
    if (outMismatch) {
        *outMismatch = ZBufferMismatchInfo{};
    }
    if (!target) {
        return false;
    }
    Dx7Surface* zbuf = target->AcquireAttachedZBuffer();
    if (!zbuf) {
        return true;
    }
    const PixelFormat zFmt = zbuf->GetPixelFormatEnum();
    const bool zIsDepth = IsDepthFormat(zFmt);
    const uint32_t zW = zbuf->GetWidth();
    const uint32_t zH = zbuf->GetHeight();
    const bool valid =
        zIsDepth &&
        (zW == target->GetWidth()) &&
        (zH == target->GetHeight());
    if (!valid) {
        if (outMismatch) {
            outMismatch->zWidth = zW;
            outMismatch->zHeight = zH;
            outMismatch->zFormat = zFmt;
            outMismatch->zIsDepth = zIsDepth;
        }
        if (deferredReleases != nullptr) {
            deferredReleases->Push(zbuf);
        } else {
            zbuf->Release();
        }
        return false;
    }
    outZBuffer = zbuf;
    return true;
}

bool MapPrimitiveTopology(
    DWORD dptPrimitiveType,
    D3D11_PRIMITIVE_TOPOLOGY& outTopology,
    uint32_t& outMinCount,
    bool& outIsTriangleFan
) noexcept {
    outIsTriangleFan = false;
    switch (dptPrimitiveType) {
        case kD3DPT_POINTLIST:
            outTopology = D3D11_PRIMITIVE_TOPOLOGY_POINTLIST;
            outMinCount = 1u;
            return true;
        case kD3DPT_LINELIST:
            outTopology = D3D11_PRIMITIVE_TOPOLOGY_LINELIST;
            outMinCount = 2u;
            return true;
        case kD3DPT_LINESTRIP:
            outTopology = D3D11_PRIMITIVE_TOPOLOGY_LINESTRIP;
            outMinCount = 2u;
            return true;
        case kD3DPT_TRIANGLELIST:
            outTopology = D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST;
            outMinCount = 3u;
            return true;
        case kD3DPT_TRIANGLESTRIP:
            outTopology = D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP;
            outMinCount = 3u;
            return true;
        case kD3DPT_TRIANGLEFAN:
            outTopology = D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST;
            outMinCount = 3u;
            outIsTriangleFan = true;
            return true;
        default:
            return false;
    }
}

uint32_t TruncatePrimitiveCount(DWORD dptPrimitiveType, uint32_t count) noexcept {
    if (dptPrimitiveType == kD3DPT_LINELIST) {
        return count & ~1u;
    }
    if (dptPrimitiveType == kD3DPT_TRIANGLELIST) {
        return (count / 3u) * 3u;
    }
    return count;
}

inline constexpr DWORD kTerrainFvf0x252 = 0x252u;
inline constexpr DWORD kTerrainDestFvf0x2C4 = 0x2C4u;

// Classifies 3D terrain draws consistently on both Recorded (Mission CSM) and Immediate
// (Bunker, Shadows=0, standalone) paths while strictly excluding RTT targets and non-terrain
// 3D props drawn during CLandscape::Render traversal.
bool ClassifyTerrainDraw(
    const Dx7Surface* renderTarget,
    const Dx7Surface* mainBackbuffer,
    const FvfLayout& layout,
    DWORD fvf,
    bool fromProcessVerticesLink
) noexcept {
    if (renderTarget != mainBackbuffer || layout.isTransformed) {
        return false;
    }
    if (GetBridgePassTag() != dx7_bridge::PassTag::LandscapeTerrain) {
        return false;
    }
    return (fvf == kTerrainFvf0x252) || fromProcessVerticesLink;
}

// Extracts world-space camera position from drawState.view and directional sun direction
// from light 0 (falling back to capturedSunDir_ if available) for non-CSM paths.
void ExtractCameraAndSunFromState(
    const FfpState& drawState,
    bool hasCapturedSun,
    const D3DVECTOR& capturedSunDir,
    float outCamPos[3],
    bool& outHasCamPos,
    float outSunDir[3],
    bool& outHasSunDir
) noexcept {
    outHasCamPos = false;
    outHasSunDir = false;
    outCamPos[0] = outCamPos[1] = outCamPos[2] = 0.0f;
    outSunDir[0] = outSunDir[1] = outSunDir[2] = 0.0f;

    D3DMATRIX invView{};
    if (InvertD3DMatrix(drawState.view, invView)) {
        const float cx = invView.m[3][0];
        const float cy = invView.m[3][1];
        const float cz = invView.m[3][2];
        if (std::isfinite(cx) && std::isfinite(cy) && std::isfinite(cz)) {
            outCamPos[0] = cx;
            outCamPos[1] = cy;
            outCamPos[2] = cz;
            outHasCamPos = true;
        }
    }

    if ((drawState.lightSetMask & 1u) != 0u &&
        (drawState.lightEnabledMask & 1u) != 0u &&
        drawState.lights[0].dltType == kD3DLIGHT_DIRECTIONAL) {
        const D3DVECTOR& d = drawState.lights[0].dvDirection;
        const float lenSq = d.x * d.x + d.y * d.y + d.z * d.z;
        if (std::isfinite(lenSq) && lenSq > 1.0e-8f) {
            const float invLen = 1.0f / std::sqrt(lenSq);
            outSunDir[0] = d.x * invLen;
            outSunDir[1] = d.y * invLen;
            outSunDir[2] = d.z * invLen;
            outHasSunDir = true;
        }
    }

    if (!outHasSunDir && hasCapturedSun) {
        const float lenSq = capturedSunDir.x * capturedSunDir.x +
                            capturedSunDir.y * capturedSunDir.y +
                            capturedSunDir.z * capturedSunDir.z;
        if (std::isfinite(lenSq) && lenSq > 1.0e-8f) {
            const float invLen = 1.0f / std::sqrt(lenSq);
            outSunDir[0] = capturedSunDir.x * invLen;
            outSunDir[1] = capturedSunDir.y * invLen;
            outSunDir[2] = capturedSunDir.z * invLen;
            outHasSunDir = true;
        }
    }
}

float ComputeDrawAdaptiveFogDensityOverride(
    const FfpState& drawState,
    bool hasCapturedSun,
    const D3DVECTOR& capturedSunDir,
    bool isMissionScene,
    bool isMainBackbuffer,
    bool isTransformed2D,
    bool adaptiveFogEnabled
) noexcept {
    if (!adaptiveFogEnabled || !isMissionScene || !isMainBackbuffer || isTransformed2D) {
        return -1.0f;
    }
    if (drawState.renderStates[kD3DRENDERSTATE_FOGENABLE] == 0u) {
        return -1.0f;
    }
    const bool isExp2Fog =
        (drawState.renderStates[kD3DRENDERSTATE_FOGVERTEXMODE] == kD3DFOG_EXP2) ||
        (drawState.renderStates[kD3DRENDERSTATE_FOGTABLEMODE] == kD3DFOG_EXP2);
    if (!isExp2Fog) {
        return -1.0f;
    }

    const float rawDensity = DwordBitsToFloat(drawState.renderStates[kD3DRENDERSTATE_FOGDENSITY]);
    if (!std::isfinite(rawDensity) || rawDensity <= 0.0f) {
        return -1.0f;
    }

    float camPos[3]{};
    float sunDir[3]{};
    bool hasCamPos = false;
    bool hasSunDir = false;
    ExtractCameraAndSunFromState(
        drawState,
        hasCapturedSun,
        capturedSunDir,
        camPos,
        hasCamPos,
        sunDir,
        hasSunDir
    );
    if (!hasCamPos) {
        return -1.0f;
    }

    return ComputeAdaptiveFogDensity(rawDensity, camPos[2], true);
}

void PopulateInstancedMeshLightingAndFog(
    const FfpState* sunState,
    const FfpState* fogState,
    bool hasCapturedSun,
    const D3DVECTOR& capturedSunDir,
    bool isMissionScene,
    bool isMainBackbuffer,
    bool adaptiveFogEnabled,
    InstancedMeshMainFrameParams& outParams
) noexcept {
    float globalAmb[4]{0.0f, 0.0f, 0.0f, 1.0f};
    if (sunState != nullptr) {
        UnpackD3DColorRgba(sunState->renderStates[kD3DRENDERSTATE_AMBIENT], globalAmb);
    }

    bool hasDirSun = false;
    if (sunState != nullptr) {
        for (uint32_t li = 0u; li < kMaxLights; ++li) {
            const uint8_t bit = static_cast<uint8_t>(1u << li);
            if ((sunState->lightSetMask & bit) != 0u &&
                (sunState->lightEnabledMask & bit) != 0u &&
                sunState->lights[li].dltType == kD3DLIGHT_DIRECTIONAL) {
                const D3DLIGHT7& sun = sunState->lights[li];
                const float lenSq =
                    sun.dvDirection.x * sun.dvDirection.x +
                    sun.dvDirection.y * sun.dvDirection.y +
                    sun.dvDirection.z * sun.dvDirection.z;
                if (std::isfinite(lenSq) && lenSq > 1.0e-8f) {
                    const float invLen = 1.0f / std::sqrt(lenSq);
                    outParams.sunDir[0] = sun.dvDirection.x * invLen;
                    outParams.sunDir[1] = sun.dvDirection.y * invLen;
                    outParams.sunDir[2] = sun.dvDirection.z * invLen;
                }
                outParams.sunDiffuse[0] = std::isfinite(sun.dcvDiffuse.r) ? std::max(0.0f, sun.dcvDiffuse.r) : 0.0f;
                outParams.sunDiffuse[1] = std::isfinite(sun.dcvDiffuse.g) ? std::max(0.0f, sun.dcvDiffuse.g) : 0.0f;
                outParams.sunDiffuse[2] = std::isfinite(sun.dcvDiffuse.b) ? std::max(0.0f, sun.dcvDiffuse.b) : 0.0f;
                outParams.sunAmbient[0] = std::max(0.0f, globalAmb[0] + (std::isfinite(sun.dcvAmbient.r) ? sun.dcvAmbient.r : 0.0f));
                outParams.sunAmbient[1] = std::max(0.0f, globalAmb[1] + (std::isfinite(sun.dcvAmbient.g) ? sun.dcvAmbient.g : 0.0f));
                outParams.sunAmbient[2] = std::max(0.0f, globalAmb[2] + (std::isfinite(sun.dcvAmbient.b) ? sun.dcvAmbient.b : 0.0f));
                outParams.hasDirSun = true;
                hasDirSun = true;
                break;
            }
        }
    }

    if (!hasDirSun) {
        if (hasCapturedSun) {
            const float lenSq =
                capturedSunDir.x * capturedSunDir.x +
                capturedSunDir.y * capturedSunDir.y +
                capturedSunDir.z * capturedSunDir.z;
            if (std::isfinite(lenSq) && lenSq > 1.0e-8f) {
                const float invLen = 1.0f / std::sqrt(lenSq);
                outParams.sunDir[0] = capturedSunDir.x * invLen;
                outParams.sunDir[1] = capturedSunDir.y * invLen;
                outParams.sunDir[2] = capturedSunDir.z * invLen;
            }
        }
        outParams.sunDiffuse[0] = 0.72f;
        outParams.sunDiffuse[1] = 0.70f;
        outParams.sunDiffuse[2] = 0.66f;
        outParams.sunAmbient[0] = std::max(0.25f, globalAmb[0]);
        outParams.sunAmbient[1] = std::max(0.25f, globalAmb[1]);
        outParams.sunAmbient[2] = std::max(0.25f, globalAmb[2]);
        outParams.hasDirSun = false;
    }

    if (fogState != nullptr && fogState->renderStates[kD3DRENDERSTATE_FOGENABLE] != 0u) {
        const uint32_t tableMode = fogState->renderStates[kD3DRENDERSTATE_FOGTABLEMODE];
        const uint32_t vtxMode = fogState->renderStates[kD3DRENDERSTATE_FOGVERTEXMODE];
        const uint32_t fogMode = (tableMode != 0u) ? tableMode : vtxMode;
        if (fogMode != 0u) {
            float fogRgba[4]{};
            UnpackD3DColorRgba(fogState->renderStates[kD3DRENDERSTATE_FOGCOLOR], fogRgba);
            outParams.fogEnable = true;
            outParams.rangeFog = (fogState->renderStates[kD3DRENDERSTATE_RANGEFOGENABLE] != 0u);
            outParams.fogMode = fogMode;
            outParams.fogColor[0] = fogRgba[0];
            outParams.fogColor[1] = fogRgba[1];
            outParams.fogColor[2] = fogRgba[2];
            outParams.fogStart = DwordBitsToFloat(fogState->renderStates[kD3DRENDERSTATE_FOGSTART]);
            outParams.fogEnd = DwordBitsToFloat(fogState->renderStates[kD3DRENDERSTATE_FOGEND]);
            float density = DwordBitsToFloat(fogState->renderStates[kD3DRENDERSTATE_FOGDENSITY]);
            const float adaptiveOverride = ComputeDrawAdaptiveFogDensityOverride(
                *fogState,
                hasCapturedSun,
                capturedSunDir,
                isMissionScene,
                isMainBackbuffer,
                /*isTransformed2D=*/false,
                adaptiveFogEnabled
            );
            if (adaptiveOverride >= 0.0f && std::isfinite(adaptiveOverride)) {
                density = adaptiveOverride;
            }
            outParams.fogDensity = density;
        }
    }
}

} // namespace

float ComputeAdaptiveFogDensity(float rawDensity, float cameraZ, bool enabled) noexcept {
    if (!enabled || !std::isfinite(rawDensity) || rawDensity <= 0.0f || !std::isfinite(cameraZ)) {
        return rawDensity;
    }
    constexpr float kFogHeightStart = 45.0f;
    constexpr float kFogHeightEnd = 145.0f;
    constexpr float kFogHighAltitudeScale = 0.60f;
    const float u = std::clamp((cameraZ - kFogHeightStart) / (kFogHeightEnd - kFogHeightStart), 0.0f, 1.0f);
    const float t = u * u * (3.0f - 2.0f * u);
    const float scale = 1.0f + (kFogHighAltitudeScale - 1.0f) * t;
    return rawDensity * scale;
}

bool ProjectLootMarkerToScreen(
    const float worldPos[3],
    const D3DMATRIX& view,
    const D3DMATRIX& proj,
    const D3DVIEWPORT7& vp,
    float& outX,
    float& outY
) noexcept {
    outX = 0.0f;
    outY = 0.0f;
    if (!worldPos || vp.dwWidth == 0u || vp.dwHeight == 0u) {
        return false;
    }
    if (!std::isfinite(worldPos[0]) || !std::isfinite(worldPos[1]) || !std::isfinite(worldPos[2])) {
        return false;
    }

    auto mulRowVec4 = [](const float v[4], const D3DMATRIX& m, float out[4]) noexcept {
        for (int c = 0; c < 4; ++c) {
            out[c] = v[0] * m.m[0][c] +
                     v[1] * m.m[1][c] +
                     v[2] * m.m[2][c] +
                     v[3] * m.m[3][c];
        }
    };

    const float wp[4] = {worldPos[0], worldPos[1], worldPos[2], 1.0f};
    float viewPos[4]{};
    float clip[4]{};
    mulRowVec4(wp, view, viewPos);
    mulRowVec4(viewPos, proj, clip);

    if (!std::isfinite(clip[0]) || !std::isfinite(clip[1]) ||
        !std::isfinite(clip[2]) || !std::isfinite(clip[3])) {
        return false;
    }
    if (clip[3] <= 1.0e-4f) {
        return false;
    }
    if (clip[2] < 0.0f || clip[2] > clip[3]) {
        return false;
    }

    const float invW = 1.0f / clip[3];
    const float ndcX = clip[0] * invW;
    const float ndcY = clip[1] * invW;
    if (!std::isfinite(ndcX) || !std::isfinite(ndcY)) {
        return false;
    }

    const float vpX = static_cast<float>(vp.dwX);
    const float vpY = static_cast<float>(vp.dwY);
    const float vpW = static_cast<float>(vp.dwWidth);
    const float vpH = static_cast<float>(vp.dwHeight);

    const float sx = vpX + (ndcX + 1.0f) * 0.5f * vpW;
    const float sy = vpY + (1.0f - ndcY) * 0.5f * vpH;
    if (!std::isfinite(sx) || !std::isfinite(sy)) {
        return false;
    }

    // Small viewport-scaled margin so partially visible edge markers don't pop out prematurely
    // while far off-screen coordinates are rejected without wrapping.
    const float marginX = std::clamp(vpW * 0.025f, 2.0f, 48.0f);
    const float marginY = std::clamp(vpH * 0.025f, 2.0f, 48.0f);
    if (sx < (vpX - marginX) || sx > (vpX + vpW + marginX) ||
        sy < (vpY - marginY) || sy > (vpY + vpH + marginY)) {
        return false;
    }

    outX = sx;
    outY = sy;
    return true;
}

bool ProjectPauseSegmentToScreen(
    const float p0[3],
    const float p1[3],
    const D3DMATRIX& view,
    const D3DMATRIX& proj,
    const D3DVIEWPORT7& vp,
    float& outX0,
    float& outY0,
    float& outX1,
    float& outY1
) noexcept {
    outX0 = outY0 = outX1 = outY1 = 0.0f;
    if (!p0 || !p1 || vp.dwWidth == 0u || vp.dwHeight == 0u) {
        return false;
    }
    for (int i = 0; i < 3; ++i) {
        if (!std::isfinite(p0[i]) || !std::isfinite(p1[i])) {
            return false;
        }
    }

    auto mulRowVec4 = [](const float v[4], const D3DMATRIX& m, float out[4]) noexcept {
        for (int c = 0; c < 4; ++c) {
            out[c] = v[0] * m.m[0][c] +
                     v[1] * m.m[1][c] +
                     v[2] * m.m[2][c] +
                     v[3] * m.m[3][c];
        }
    };

    const float wp0[4] = {p0[0], p0[1], p0[2], 1.0f};
    const float wp1[4] = {p1[0], p1[1], p1[2], 1.0f};
    float v0[4]{}, v1[4]{}, c0[4]{}, c1[4]{};
    mulRowVec4(wp0, view, v0);
    mulRowVec4(v0, proj, c0);
    mulRowVec4(wp1, view, v1);
    mulRowVec4(v1, proj, c1);

    for (int i = 0; i < 4; ++i) {
        if (!std::isfinite(c0[i]) || !std::isfinite(c1[i])) {
            return false;
        }
    }

    // Clip cleanly against D3D near/far planes and positive w in homogeneous clip space.
    constexpr float kMinW = 1.0e-4f;
    auto clipHalfSpace = [](float a[4], float b[4], float d0, float d1) noexcept -> bool {
        if (d0 < 0.0f && d1 < 0.0f) {
            return false;
        }
        if (d0 < 0.0f) {
            const float denom = d0 - d1;
            if (std::fabs(denom) <= 1.0e-7f) return false;
            const float t = std::clamp(d0 / denom, 0.0f, 1.0f);
            for (int k = 0; k < 4; ++k) a[k] = a[k] + (b[k] - a[k]) * t;
        } else if (d1 < 0.0f) {
            const float denom = d0 - d1;
            if (std::fabs(denom) <= 1.0e-7f) return false;
            const float t = std::clamp(d0 / denom, 0.0f, 1.0f);
            for (int k = 0; k < 4; ++k) b[k] = a[k] + (b[k] - a[k]) * t;
        }
        return true;
    };

    if (!clipHalfSpace(c0, c1, c0[3] - kMinW, c1[3] - kMinW)) {
        return false;
    }
    if (!clipHalfSpace(c0, c1, c0[2], c1[2])) {
        return false;
    }
    if (!clipHalfSpace(c0, c1, c0[3] - c0[2], c1[3] - c1[2])) {
        return false;
    }
    if (c0[3] <= 1.0e-5f || c1[3] <= 1.0e-5f) {
        return false;
    }

    const float invW0 = 1.0f / c0[3];
    const float invW1 = 1.0f / c1[3];
    const float ndcX0 = c0[0] * invW0;
    const float ndcY0 = c0[1] * invW0;
    const float ndcX1 = c1[0] * invW1;
    const float ndcY1 = c1[1] * invW1;

    // Trivial reject when both endpoints lie completely outside the same frustum side.
    if ((ndcX0 < -1.5f && ndcX1 < -1.5f) || (ndcX0 > 1.5f && ndcX1 > 1.5f) ||
        (ndcY0 < -1.5f && ndcY1 < -1.5f) || (ndcY0 > 1.5f && ndcY1 > 1.5f)) {
        return false;
    }

    const float vpX = static_cast<float>(vp.dwX);
    const float vpY = static_cast<float>(vp.dwY);
    const float vpW = static_cast<float>(vp.dwWidth);
    const float vpH = static_cast<float>(vp.dwHeight);

    outX0 = vpX + (ndcX0 + 1.0f) * 0.5f * vpW;
    outY0 = vpY + (1.0f - ndcY0) * 0.5f * vpH;
    outX1 = vpX + (ndcX1 + 1.0f) * 0.5f * vpW;
    outY1 = vpY + (1.0f - ndcY1) * 0.5f * vpH;
    return std::isfinite(outX0) && std::isfinite(outY0) &&
           std::isfinite(outX1) && std::isfinite(outY1);
}

// ---------------------------------------------------------------------------
// Lifecycle & Static Helpers
// ---------------------------------------------------------------------------

int64_t Dx7Direct3DDevice::GetLiveDeviceCount() noexcept {
    return g_liveDeviceCount.load(std::memory_order_acquire);
}

Dx7Direct3DDevice* Dx7Direct3DDevice::FromInterface(IDirect3DDevice7* iface) noexcept {
    if (!iface) {
        return nullptr;
    }
    return dynamic_cast<Dx7Direct3DDevice*>(iface);
}

HRESULT Dx7Direct3DDevice::Create(
    Dx7DirectDraw* ddraw,
    REFCLSID rclsid,
    Dx7Surface* renderTarget,
    IDirect3DDevice7** outDevice
) {
    if (!outDevice) {
        return kDDERR_INVALIDPARAMS;
    }
    *outDevice = nullptr;

    if (!ddraw || !renderTarget) {
        return kDDERR_INVALIDPARAMS;
    }
    if (IsDepthFormat(renderTarget->GetPixelFormatEnum())) {
        return kDDERR_INVALIDPIXELFORMAT;
    }

    Dx7Surface* zbufRaw = nullptr;
    ZBufferMismatchInfo zMismatch{};
    if (!ValidateAttachedZBuffer(renderTarget, zbufRaw, &zMismatch)) {
        BW_LOG_WARN(
            "IDirect3D7::CreateDevice rejected %ux%u target with incompatible attached Z-buffer "
            "(z=%ux%u, fmt=%u, depth=%d)",
            static_cast<unsigned>(renderTarget->GetWidth()),
            static_cast<unsigned>(renderTarget->GetHeight()),
            static_cast<unsigned>(zMismatch.zWidth),
            static_cast<unsigned>(zMismatch.zHeight),
            static_cast<unsigned>(zMismatch.zFormat),
            zMismatch.zIsDepth ? 1 : 0
        );
        return kDDERR_INVALIDPARAMS;
    }
    SurfaceReleaseGuard zGuard(zbufRaw);

    {
        D3D11Backend::ScopedOperation backendOp =
            D3D11Backend::TryEnterOperation(ddraw->AcquireD3D11Backend());
        if (!backendOp || backendOp->IsDeviceLost()) {
            BW_LOG_ERROR("IDirect3D7::CreateDevice failed: D3D11 backend unavailable");
            return kD3DERR_INITFAILED;
        }

        if (!backendOp->AcquireSurfaceRtv(renderTarget)) {
            BW_LOG_ERROR("IDirect3D7::CreateDevice failed: could not allocate render target RTV");
            return kD3DERR_INITFAILED;
        }
        if (zGuard.ptr != nullptr && !backendOp->AcquireSurfaceDsv(zGuard.ptr, /*shaderReadable=*/true)) {
            BW_LOG_ERROR("IDirect3D7::CreateDevice failed: could not allocate Z-buffer DSV");
            return kD3DERR_INITFAILED;
        }
    }

    auto* dev = new Dx7Direct3DDevice(ddraw, rclsid, renderTarget, zGuard.ptr != nullptr);
    *outDevice = dev;
    BW_LOG_INFO(
        "IDirect3DDevice7 created: target=%ux%u, hasZ=%d",
        static_cast<unsigned>(renderTarget->GetWidth()),
        static_cast<unsigned>(renderTarget->GetHeight()),
        (zGuard.ptr != nullptr) ? 1 : 0
    );
    return kD3D_OK;
}

Dx7Direct3DDevice::Dx7Direct3DDevice(
    Dx7DirectDraw* ddraw,
    REFCLSID rclsid,
    Dx7Surface* renderTarget,
    bool hasZBuffer
)
    : ddraw_(ddraw),
      renderTarget_(renderTarget),
      mainBackbuffer_(renderTarget),
      deviceGuid_(rclsid),
      sceneGeometryProj_(MakeIdentityD3DMatrix()),
      liveState_(MakeDefaultFfpState(renderTarget->GetWidth(), renderTarget->GetHeight(), hasZBuffer)),
      capturedCameraView_(MakeIdentityD3DMatrix()),
      capturedCameraProj_(MakeIdentityD3DMatrix()),
      sceneCameraView_(MakeIdentityD3DMatrix()),
      sceneCameraProj_(MakeIdentityD3DMatrix()),
      recordedDrawsRecyclePool_(std::make_shared<RecordedDrawsRecyclePool>()) {
    sceneGeometryViewport_ = liveState_.viewport;
    capturedCameraViewport_ = liveState_.viewport;
    sceneCameraViewport_ = liveState_.viewport;
    ddraw_->AddRef();
    renderTarget_->AddRef();
    mainBackbuffer_->AddRef();
    SetBridgeBoundaryCallback(
        &Dx7Direct3DDevice::OnBridgeBoundaryEvent,
        this,
        &Dx7Direct3DDevice::RetainBoundaryDevice,
        &Dx7Direct3DDevice::ReleaseBoundaryDevice
    );
    g_liveDeviceCount.fetch_add(1, std::memory_order_relaxed);
}

Dx7Direct3DDevice::~Dx7Direct3DDevice() {
    ClearBridgeBoundaryCallback(this);
#ifdef BW_ENABLE_CAPTURE_AB
    std::shared_ptr<D3D11Backend> backendForShutdown = ddraw_ ? ddraw_->TryAcquireD3D11Backend() : nullptr;
    for (size_t i = 0u; i < pendingVideoJoinCount_; ++i) {
        std::shared_ptr<D3D11Backend> slotBackend = std::move(pendingVideoJoins_[i].backend);
        std::thread& slotThread = pendingVideoJoins_[i].thread;
        D3D11Backend* ownerBackend = slotBackend ? slotBackend.get() : backendForShutdown.get();
        if (slotThread.joinable()) {
            if (ownerBackend != nullptr) {
                ownerBackend->GetCaptureController().FinishStopVideoRecording(
                    slotThread,
                    /*waitForFinalizers=*/false
                );
            } else {
                try {
                    slotThread.join();
                } catch (...) {
                }
            }
        }
        // Explicitly drop slotBackend strictly AFTER slotThread is joined.
        slotBackend.reset();
    }
    pendingVideoJoinCount_ = 0u;
    if (backendForShutdown) {
        std::thread stopWriter;
        {
            D3D11Backend::ScopedOperation stopOp = D3D11Backend::TryEnterOperation(backendForShutdown);
            if (stopOp) {
                stopWriter = stopOp->GetCaptureController().BeginStopVideoRecording(
                    stopOp->IsDeviceLost() ? nullptr : stopOp.Get()
                );
            }
        }
        if (stopWriter.joinable()) {
            backendForShutdown->GetCaptureController().FinishStopVideoRecording(
                stopWriter,
                /*waitForFinalizers=*/true
            );
        }
    }
#endif
    {
        std::lock_guard<std::mutex> devLock(deviceMutex_);
        inScene_ = false;
        sceneOwnerThreadId_ = 0u;
        rttOwnerThreadId_ = 0u;
        stateBlockOwnerThreadId_ = 0u;
    }
    deviceTurnCv_.notify_all();
    ClearRecordedFrame();
    ResetScenePostProcessState();
    missionPassLatched_ = false;
    worldPassLatched_ = false;
    worldEndFlushedInScene_ = false;
    hasFlushedThisScene_ = false;
    hasWorldMutatingFlushThisScene_ = false;
    csmRenderedThisScene_ = false;
    SetBridgeCsmReady(false);
    SetBridgeDualPassRecording(false);
    SetBridgeCharVanillaTag(0u);
    stateBlocks_.Reset();
    ReleaseLiveTextures(liveState_);

    if (renderTarget_) {
        renderTarget_->Release();
        renderTarget_ = nullptr;
    }
    if (mainBackbuffer_) {
        mainBackbuffer_->Release();
        mainBackbuffer_ = nullptr;
    }
    if (ddraw_) {
        ddraw_->Release();
        ddraw_ = nullptr;
    }
    g_liveDeviceCount.fetch_sub(1, std::memory_order_release);
}

// ---------------------------------------------------------------------------
// IUnknown
// ---------------------------------------------------------------------------

HRESULT STDMETHODCALLTYPE Dx7Direct3DDevice::QueryInterface(REFIID riid, void** ppvObject) {
    if (!ppvObject) {
        return E_POINTER;
    }
    *ppvObject = nullptr;
    if (GuidEquals(riid, kIID_IUnknown) || GuidEquals(riid, kIID_IDirect3DDevice7)) {
        *ppvObject = static_cast<IDirect3DDevice7*>(this);
        AddRef();
        return kD3D_OK;
    }
    return kDDERR_NOINTERFACE;
}

ULONG STDMETHODCALLTYPE Dx7Direct3DDevice::AddRef() {
    return static_cast<ULONG>(refCount_.fetch_add(1, std::memory_order_relaxed) + 1);
}

bool Dx7Direct3DDevice::TryAddRef() noexcept {
    LONG cur = refCount_.load(std::memory_order_relaxed);
    while (cur > 0) {
        if (refCount_.compare_exchange_weak(
                cur,
                cur + 1,
                std::memory_order_acq_rel,
                std::memory_order_relaxed)) {
            return true;
        }
    }
    return false;
}

bool Dx7Direct3DDevice::RetainBoundaryDevice(void* userData) noexcept {
    auto* self = static_cast<Dx7Direct3DDevice*>(userData);
    return (self != nullptr) && self->TryAddRef();
}

void Dx7Direct3DDevice::ReleaseBoundaryDevice(void* userData) noexcept {
    auto* self = static_cast<Dx7Direct3DDevice*>(userData);
    if (self != nullptr) {
        self->Release();
    }
}

ULONG STDMETHODCALLTYPE Dx7Direct3DDevice::Release() {
    const LONG remaining = refCount_.fetch_sub(1, std::memory_order_acq_rel) - 1;
    if (remaining == 0) {
        delete this;
    }
    return static_cast<ULONG>(remaining);
}

// ---------------------------------------------------------------------------
// Capabilities, Texture Format Enumeration, Scene & Render Target Management
// ---------------------------------------------------------------------------

HRESULT STDMETHODCALLTYPE Dx7Direct3DDevice::GetCaps(D3DDEVICEDESC7* lpD3DDevDesc) {
    if (!lpD3DDevDesc) {
        return kDDERR_INVALIDPARAMS;
    }
    FillTnLHalDeviceDesc(*lpD3DDevDesc);
    lpD3DDevDesc->deviceGUID = deviceGuid_;
    return kD3D_OK;
}

HRESULT STDMETHODCALLTYPE Dx7Direct3DDevice::EnumTextureFormats(
    LPD3DENUMPIXELFORMATSCALLBACK lpd3dEnumPixelProc,
    LPVOID lpArg
) {
    if (!lpd3dEnumPixelProc) {
        return kDDERR_INVALIDPARAMS;
    }

    static constexpr PixelFormat kTextureFormats[] = {
        PixelFormat::R5G6B5,
        PixelFormat::X1R5G5B5,
        PixelFormat::A1R5G5B5,
        PixelFormat::A4R4G4B4,
        PixelFormat::X8R8G8B8,
        PixelFormat::A8R8G8B8,
    };

    for (PixelFormat fmt : kTextureFormats) {
        DDPIXELFORMAT pf = MakePixelFormat(fmt);
        if (lpd3dEnumPixelProc(&pf, lpArg) == kD3DENUMRET_CANCEL) {
            break;
        }
    }
    return kD3D_OK;
}

bool Dx7Direct3DDevice::CanProceedOnDeviceLocked(DWORD curTid) const noexcept {
    if (inScene_ && sceneOwnerThreadId_ != 0u && sceneOwnerThreadId_ != curTid) {
        return false;
    }
    if (rttOwnerThreadId_ != 0u && rttOwnerThreadId_ != curTid) {
        return false;
    }
    if (stateBlocks_.IsRecording() && stateBlockOwnerThreadId_ != 0u && stateBlockOwnerThreadId_ != curTid) {
        return false;
    }
    return true;
}

void Dx7Direct3DDevice::WaitForDeviceTurnLocked(std::unique_lock<std::mutex>& lock, DWORD curTid) {
    if (CanProceedOnDeviceLocked(curTid)) {
        return;
    }
    const bool ready = deviceTurnCv_.wait_for(
        lock,
        std::chrono::milliseconds(deviceTurnTimeoutMs_),
        [this, curTid]() { return CanProceedOnDeviceLocked(curTid); }
    );
    if (!ready) {
        BW_LOG_WARN(
            "Dx7Direct3DDevice: timed out waiting for cross-thread turn (curTid=%lu, sceneOwner=%lu, rttOwner=%lu, sbOwner=%lu)",
            static_cast<unsigned long>(curTid),
            static_cast<unsigned long>(sceneOwnerThreadId_),
            static_cast<unsigned long>(rttOwnerThreadId_),
            static_cast<unsigned long>(stateBlockOwnerThreadId_)
        );
    }
}

HRESULT STDMETHODCALLTYPE Dx7Direct3DDevice::BeginScene() {
    const DWORD curTid = GetCurrentThreadId();
    DeferredComReleaseList deferredReleases;
    D3D11Backend::ScopedOperation backendOp;
    std::unique_lock<std::mutex> devLock(deviceMutex_);
    WaitForDeviceTurnLocked(devLock, curTid);

    if (inScene_) {
        return kD3DERR_INBEGIN;
    }
    ClearRecordedFrame(&deferredReleases);
    ResetScenePostProcessState();
    csmRenderedThisScene_ = false;
    missionPassLatched_ = false;
    worldPassLatched_ = false;
    worldEndFlushedInScene_ = false;
    hasFlushedThisScene_ = false;
    hasWorldMutatingFlushThisScene_ = false;
    capturedCameraPriority_ = 0u;
    inScene_ = true;
    sceneOwnerThreadId_ = curTid;

    if (renderTarget_ == mainBackbuffer_) {
        worldGeometryEndCmdIndex_ = kInvalidRecordedCmdIndex;
        worldEndCmdIndex_ = kInvalidRecordedCmdIndex;
        worldGeometryEndSeenInScene_ = false;
        worldEndSeenInScene_ = false;
        BeginBridgeFrame();
        RefreshCapturedSunFromLiveState(/*clearIfDisabled=*/false);
        backendOp = D3D11Backend::TryEnterOperation(ddraw_ ? ddraw_->TryAcquireD3D11Backend() : nullptr);
        D3D11Backend* backend = backendOp.Get();
#ifdef BW_ENABLE_CAPTURE_AB
        if (backend != nullptr) {
            backend->GetCaptureController().PollHotkeys(backend->GetEffectiveCaptureConfig());
        }
#endif
        if (ConsumePendingBridgeAssetCacheClear() && backend != nullptr) {
            backend->ClearAssetCaches();
        }
        if (backend != nullptr) {
            backend->BeginSkinnedCharFrame();
        }
        bool dualPassRecording = false;
#ifdef BW_ENABLE_CAPTURE_AB
        if (backend != nullptr && !backend->IsDeviceLost()) {
            const Dx7CaptureConfig capCfg = backend->GetEffectiveCaptureConfig();
            if (capCfg.enabled && !backend->GetCaptureController().IsLiveVanillaPreview(capCfg)) {
                dualPassRecording = true;
            }
        }
#endif
        SetBridgeDualPassRecording(dualPassRecording);
        bool shadowsUnavailable =
            (backend == nullptr) ||
            backend->IsDeviceLost() ||
            !backend->AreShadowShadersReady() ||
            !backend->GetEffectiveShadowsConfig().enabled;
#ifdef BW_ENABLE_CAPTURE_AB
        if (IsLiveVanillaPreviewActive(backend)) {
            shadowsUnavailable = true;
        }
#endif
        const dx7_bridge::SceneMode mode = GetBridgeSceneMode();
        if (backend != nullptr &&
            (mode == dx7_bridge::SceneMode::Mission || mode == dx7_bridge::SceneMode::Unknown)) {
            backend->MaybeReloadGrassConfig();
        }
        const bool explicitNonMission =
            (mode != dx7_bridge::SceneMode::Mission && mode != dx7_bridge::SceneMode::Unknown);
        if (explicitNonMission && backend != nullptr) {
            backend->ResetVfxSimulation();
        }
        // Note: in live soa.exe RenderFrame (0x624B80), BeginScene() runs BEFORE
        // HookedMissionRender pushes SceneMode::Mission, so SceneMode::Unknown here must NOT
        // clear csmReady (preserving StockShadowRttGen skip on frames 2..N). Non-Mission frames
        // clear csmReady deterministically in EndScene() when !csmRenderedThisScene_.
        if (shadowsUnavailable || explicitNonMission) {
            SetBridgeCsmReady(false);
        }
    }
    return kD3D_OK;
}

HRESULT STDMETHODCALLTYPE Dx7Direct3DDevice::EndScene() try {
    DeferredComReleaseList deferredReleases;
#ifdef BW_ENABLE_CAPTURE_AB
    // Declared BEFORE devLock so extracted video writer threads are ALWAYS joined strictly
    // after deviceMutex_ is unlocked and inScene_ is cleared (preventing cross-thread
    // WaitForDeviceTurnLocked timeouts and std::terminate on unwind), and each slot pins
    // its own owning std::shared_ptr<D3D11Backend> across concurrent RestoreAllSurfaces.
    struct ScopedPendingVideoJoins {
        std::array<PendingVideoJoin, 8> entries{};
        size_t count = 0u;
        std::shared_ptr<D3D11Backend> reapBackend;

        void Add(std::shared_ptr<D3D11Backend> b, std::thread&& t) noexcept {
            if (!t.joinable()) {
                return;
            }
            if (count < entries.size()) {
                entries[count++] = PendingVideoJoin{std::move(b), std::move(t)};
            } else {
                if (b != nullptr) {
                    b->GetCaptureController().FinishStopVideoRecording(
                        t,
                        /*waitForFinalizers=*/false
                    );
                } else {
                    try {
                        t.join();
                    } catch (...) {
                    }
                }
                b.reset();
            }
        }

        void DrainFromDeviceLocked(
            std::array<PendingVideoJoin, 4>& devEntries,
            size_t& devCount,
            const std::shared_ptr<D3D11Backend>& currentBackend
        ) noexcept {
            if (currentBackend != nullptr) {
                reapBackend = currentBackend;
            }
            for (size_t i = 0u; i < devCount; ++i) {
                Add(std::move(devEntries[i].backend), std::move(devEntries[i].thread));
                devEntries[i].backend.reset();
            }
            devCount = 0u;
        }

        ~ScopedPendingVideoJoins() noexcept {
            for (size_t i = 0u; i < count; ++i) {
                if (entries[i].thread.joinable()) {
                    if (entries[i].backend != nullptr) {
                        entries[i].backend->GetCaptureController().FinishStopVideoRecording(
                            entries[i].thread,
                            /*waitForFinalizers=*/false
                        );
                    } else {
                        try {
                            entries[i].thread.join();
                        } catch (...) {
                        }
                    }
                }
                if (entries[i].backend != nullptr) {
                    entries[i].backend->GetCaptureController().ReapCompletedVideoFinalizers();
                }
                // Release each slot's owning backend strictly AFTER joining its thread.
                entries[i].backend.reset();
            }
            count = 0u;
            if (reapBackend != nullptr) {
                reapBackend->GetCaptureController().ReapCompletedVideoFinalizers();
                reapBackend.reset();
            }
        }
    } pendingVideoJoins;
#endif

    const DWORD curTid = GetCurrentThreadId();
    D3D11Backend::ScopedOperation backendOp;
    std::unique_lock<std::mutex> devLock(deviceMutex_);
    WaitForDeviceTurnLocked(devLock, curTid);

    if (!inScene_) {
        return kD3DERR_NOTINBEGIN;
    }

    HRESULT result = kD3D_OK;

    try {
        std::shared_ptr<D3D11Backend> acquired = ddraw_ ? ddraw_->AcquireD3D11Backend() : nullptr;
        const bool acquiredWasNonNull = (acquired != nullptr);
        backendOp = D3D11Backend::TryEnterOperation(std::move(acquired));
        D3D11Backend* backend = backendOp.Get();

#ifdef BW_ENABLE_CAPTURE_AB
    auto finalizeMainSceneCaptureGuards = [&]() noexcept {
        if (renderTarget_ != mainBackbuffer_ || !backend) {
            return;
        }
        const Dx7CaptureConfig capCfg = backend->GetEffectiveCaptureConfig();
        Dx7CaptureController& capCtrl = backend->GetCaptureController();
        const dx7_bridge::SceneMode endMode = GetBridgeSceneMode();
        const bool wasMissionScene =
            (endMode == dx7_bridge::SceneMode::Mission) ||
            (missionPassLatched_ && endMode == dx7_bridge::SceneMode::Unknown);

        // CAP-01 f1: clear unconsumed F10 screenshot requests when no Mission WorldEnd ran
        // so menu/non-world keypresses never trigger a delayed screenshot on Mission load.
        // Also enforce CAP-02 Mission-only F11 gating and auto-stop when leaving Mission.
        // Never join video writer threads while holding deviceMutex_; extract them into
        // pendingVideoJoins so they are joined strictly after devLock.unlock().
        if (!worldEndSeenInScene_ || !wasMissionScene) {
            capCtrl.ClearPendingScreenshot();
            if (capCtrl.ConsumePendingVideoToggle()) {
                BW_LOG_INFO("Capture: F11 video recording ignored outside active Mission");
            }
            if (capCtrl.IsVideoRecording(capCfg)) {
                BW_LOG_INFO("Capture: left active Mission; stopping dual video recording");
                pendingVideoJoins.Add(
                    backendOp.Shared(),
                    capCtrl.BeginStopVideoRecording(backend->IsDeviceLost() ? nullptr : backend)
                );
            }
        } else if (capCtrl.IsVideoRecording(capCfg) && capCtrl.ConsumePendingVideoToggle()) {
            pendingVideoJoins.Add(
                backendOp.Shared(),
                capCtrl.BeginStopVideoRecording(backend->IsDeviceLost() ? nullptr : backend)
            );
        }
    };
#endif

    if (!recordedCommands_.empty()) {
        if (!backend) {
#ifdef BW_ENABLE_CAPTURE_AB
            pendingVideoJoins.DrainFromDeviceLocked(pendingVideoJoins_, pendingVideoJoinCount_, nullptr);
#endif
            ClearRecordedFrame(&deferredReleases);
            ResetScenePostProcessState();
            SetBridgeCsmReady(false);
            inScene_ = false;
            sceneOwnerThreadId_ = 0u;
            if (renderTarget_ == mainBackbuffer_) {
                rttOwnerThreadId_ = 0u;
            }
            csmRenderedThisScene_ = false;
            missionPassLatched_ = false;
            worldPassLatched_ = false;
            worldEndFlushedInScene_ = false;
            hasFlushedThisScene_ = false;
            hasWorldMutatingFlushThisScene_ = false;
            devLock.unlock();
            backendOp.Reset();
            deviceTurnCv_.notify_all();
            return acquiredWasNonNull ? kDDERR_SURFACELOST : kDDERR_GENERIC;
        }
        if (backend->IsDeviceLost()) {
#ifdef BW_ENABLE_CAPTURE_AB
            finalizeMainSceneCaptureGuards();
            pendingVideoJoins.DrainFromDeviceLocked(pendingVideoJoins_, pendingVideoJoinCount_, backendOp.Shared());
#endif
            ClearRecordedFrame(&deferredReleases);
            ResetScenePostProcessState();
            SetBridgeCsmReady(false);
            inScene_ = false;
            sceneOwnerThreadId_ = 0u;
            if (renderTarget_ == mainBackbuffer_) {
                rttOwnerThreadId_ = 0u;
            }
            csmRenderedThisScene_ = false;
            missionPassLatched_ = false;
            worldPassLatched_ = false;
            worldEndFlushedInScene_ = false;
            hasFlushedThisScene_ = false;
            hasWorldMutatingFlushThisScene_ = false;
            devLock.unlock();
            backendOp.Reset();
            deviceTurnCv_.notify_all();
            return kDDERR_SURFACELOST;
        }
#ifdef BW_ENABLE_CAPTURE_AB
        result = FlushRecordedFrame(
            backend,
            /*isEndOfScene=*/true,
            IsLiveVanillaPreviewActive(backend),
            /*isPreWorldRttFlush=*/false,
            &deferredReleases
        );
#else
        result = FlushRecordedFrame(
            backend,
            /*isEndOfScene=*/true,
            /*vanillaOverride=*/false,
            /*isPreWorldRttFlush=*/false,
            &deferredReleases
        );
#endif
    } else if (renderTarget_ == mainBackbuffer_) {
        if (!csmRenderedThisScene_) {
            SetBridgeCsmReady(false);
        }
        // Fallback when a world scene submitted Stage 8 skinned characters with zero vanilla FFP draws.
        if (backend != nullptr && !backend->IsDeviceLost() && backend->HasQueuedSkinnedChars()) {
#ifdef BW_ENABLE_CAPTURE_AB
            const bool vanillaPreview = IsLiveVanillaPreviewActive(backend);
#else
            const bool vanillaPreview = false;
#endif
            const GraphicsConfig gfxCfg = backend->GetEffectiveGraphicsConfig();
            const TerrainConfig terrainCfg = backend->GetEffectiveTerrainConfig();
            if (!vanillaPreview &&
                gfxCfg.hdContent &&
                GetBridgeSceneMode() != dx7_bridge::SceneMode::Start &&
                backend->AreSkinnedCharShadersReady()) {
                ComRef<ID3D11RenderTargetView> rtv = backend->AcquireSurfaceRtv(renderTarget_);
                Dx7Surface* zbufRaw = nullptr;
                ComRef<ID3D11DepthStencilView> dsv;
                if (ValidateAttachedZBuffer(renderTarget_, zbufRaw, nullptr, &deferredReleases) && zbufRaw != nullptr) {
                    deferredReleases.Push(zbufRaw);
                    dsv = backend->AcquireSurfaceDsv(zbufRaw, /*shaderReadable=*/true);
                }
                if (rtv != nullptr) {
                    InstancedMeshMainFrameParams lightFog{};
                    PopulateInstancedMeshLightingAndFog(
                        &liveState_,
                        (liveState_.renderStates[kD3DRENDERSTATE_FOGENABLE] != 0u) ? &liveState_ : nullptr,
                        hasCapturedSun_,
                        capturedSunDir_,
                        GetBridgeSceneMode() == dx7_bridge::SceneMode::Mission,
                        /*isMainBackbuffer=*/true,
                        gfxCfg.adaptiveFog,
                        lightFog
                    );

                    SkinnedCharMainFrameParams scParams{};
                    scParams.targetRtv = rtv.Get();
                    scParams.targetDsv = dsv.Get();
                    scParams.view = (sceneCameraPriority_ > 0u) ? sceneCameraView_ : liveState_.view;
                    scParams.proj = (sceneCameraPriority_ > 0u) ? sceneCameraProj_ : liveState_.projection;
                    scParams.viewport = (sceneCameraPriority_ > 0u) ? sceneCameraViewport_ : liveState_.viewport;
                    D3DMATRIX invView{};
                    if (InvertD3DMatrix(scParams.view, invView) &&
                        std::isfinite(invView.m[3][0]) &&
                        std::isfinite(invView.m[3][1]) &&
                        std::isfinite(invView.m[3][2])) {
                        scParams.cameraWorldPos[0] = invView.m[3][0];
                        scParams.cameraWorldPos[1] = invView.m[3][1];
                        scParams.cameraWorldPos[2] = invView.m[3][2];
                    }
                    std::memcpy(scParams.sunDir, lightFog.sunDir, sizeof(scParams.sunDir));
                    std::memcpy(scParams.sunDiffuse, lightFog.sunDiffuse, sizeof(scParams.sunDiffuse));
                    scParams.hasDirSun = lightFog.hasDirSun;
                    std::memcpy(scParams.sunAmbient, lightFog.sunAmbient, sizeof(scParams.sunAmbient));
                    scParams.fogEnable = lightFog.fogEnable;
                    scParams.rangeFog = lightFog.rangeFog;
                    scParams.fogMode = lightFog.fogMode;
                    std::memcpy(scParams.fogColor, lightFog.fogColor, sizeof(scParams.fogColor));
                    scParams.fogStart = lightFog.fogStart;
                    scParams.fogEnd = lightFog.fogEnd;
                    scParams.fogDensity = lightFog.fogDensity;
                    scParams.csmActive = false;
                    scParams.dynamicLightsActive = false;
                    if (backend->ExecuteSkinnedCharMainPass(scParams, nullptr, &terrainCfg)) {
                        renderTarget_->MarkGpuAuthoritative();
                    }
                }
            }
            backend->ClearQueuedSkinnedChars();
        }
    }

#ifdef BW_ENABLE_CAPTURE_AB
    finalizeMainSceneCaptureGuards();
#endif
    } catch (const std::exception& ex) {
        BW_LOG_ERROR("Dx7Direct3DDevice::EndScene caught C++ exception: %s", ex.what());
        ClearRecordedFrame(&deferredReleases);
        SetBridgeCsmReady(false);
        result = kDDERR_GENERIC;
    } catch (...) {
        BW_LOG_ERROR("Dx7Direct3DDevice::EndScene caught unknown C++ exception");
        ClearRecordedFrame(&deferredReleases);
        SetBridgeCsmReady(false);
        result = kDDERR_GENERIC;
    }

    if (renderTarget_ == mainBackbuffer_) {
        SetBridgeDualPassRecording(false);
        SetBridgeCharVanillaTag(0u);
        SetBridgeVfxVanillaTag(0u);
        if (backendOp) {
            backendOp->ClearQueuedSkinnedChars();
        }
    }

#ifdef BW_ENABLE_CAPTURE_AB
    pendingVideoJoins.DrainFromDeviceLocked(pendingVideoJoins_, pendingVideoJoinCount_, backendOp.Shared());
#endif
    inScene_ = false;
    sceneOwnerThreadId_ = 0u;
    if (renderTarget_ == mainBackbuffer_) {
        rttOwnerThreadId_ = 0u;
    }
    ResetScenePostProcessState();
    csmRenderedThisScene_ = false;
    missionPassLatched_ = false;
    worldPassLatched_ = false;
    worldEndFlushedInScene_ = false;
    hasFlushedThisScene_ = false;
    hasWorldMutatingFlushThisScene_ = false;
    devLock.unlock();
    backendOp.Reset();
    deviceTurnCv_.notify_all();
    return result;
} catch (const std::exception& ex) {
    BW_LOG_ERROR("Dx7Direct3DDevice::EndScene outer barrier caught C++ exception: %s", ex.what());
    return kDDERR_GENERIC;
} catch (...) {
    BW_LOG_ERROR("Dx7Direct3DDevice::EndScene outer barrier caught unknown C++ exception");
    return kDDERR_GENERIC;
}

HRESULT STDMETHODCALLTYPE Dx7Direct3DDevice::GetDirect3D(IDirect3D7** lplpD3D) {
    if (!lplpD3D) {
        return kDDERR_INVALIDPARAMS;
    }
    *lplpD3D = nullptr;
    if (!ddraw_) {
        return kDDERR_GENERIC;
    }
    IDirect3D7* d3d = ddraw_->GetDirect3D7();
    if (!d3d) {
        return kDDERR_GENERIC;
    }
    d3d->AddRef();
    *lplpD3D = d3d;
    return kD3D_OK;
}

HRESULT STDMETHODCALLTYPE Dx7Direct3DDevice::SetRenderTarget(
    IDirectDrawSurface7* lpNewRenderTarget,
    DWORD /*dwFlags*/
) {
    if (!lpNewRenderTarget) {
        return kDDERR_INVALIDPARAMS;
    }

    Dx7Surface* newRt = Dx7Surface::FromInterface(lpNewRenderTarget);
    if (!newRt) {
        return kDDERR_INVALIDPARAMS;
    }
    if (IsDepthFormat(newRt->GetPixelFormatEnum())) {
        return kDDERR_INVALIDPIXELFORMAT;
    }

    const DWORD curTid = GetCurrentThreadId();
    DeferredComReleaseList deferredReleases;
    D3D11Backend::ScopedOperation backendOp;
    std::unique_lock<std::mutex> devLock(deviceMutex_);
    WaitForDeviceTurnLocked(devLock, curTid);

    // Guarantee rttOwnerThreadId_ can never remain stuck on any early return (or exception)
    // when restoring mainBackbuffer_, both for the owning thread (rttOwnerThreadId_ == curTid)
    // and after a cross-thread WaitForDeviceTurnLocked timeout on an abandoned RTT owner.
    struct RttRestoreCleanupGuard {
        Dx7Direct3DDevice* self = nullptr;
        std::unique_lock<std::mutex>* lock = nullptr;
        DWORD expectedRttOwner = 0u;
        bool active = false;

        void Dismiss() noexcept { active = false; }

        ~RttRestoreCleanupGuard() noexcept {
            if (!active || !self || !lock || expectedRttOwner == 0u) {
                return;
            }
            bool released = false;
            if (!lock->owns_lock()) {
                lock->lock();
            }
            if (self->rttOwnerThreadId_ == expectedRttOwner) {
                self->rttOwnerThreadId_ = 0u;
                released = true;
            }
            lock->unlock();
            if (released) {
                self->deviceTurnCv_.notify_all();
            }
        }
    } rttRestoreCleanup{
        this,
        &devLock,
        rttOwnerThreadId_,
        (newRt == mainBackbuffer_) && (rttOwnerThreadId_ != 0u)
    };

    Dx7Surface* zbufRaw = nullptr;
    ZBufferMismatchInfo zMismatch{};
    if (!ValidateAttachedZBuffer(newRt, zbufRaw, &zMismatch, &deferredReleases)) {
        BW_LOG_WARN(
            "IDirect3DDevice7::SetRenderTarget rejected %ux%u target due to incompatible attached Z-buffer "
            "(z=%ux%u, fmt=%u, depth=%d)",
            static_cast<unsigned>(newRt->GetWidth()),
            static_cast<unsigned>(newRt->GetHeight()),
            static_cast<unsigned>(zMismatch.zWidth),
            static_cast<unsigned>(zMismatch.zHeight),
            static_cast<unsigned>(zMismatch.zFormat),
            zMismatch.zIsDepth ? 1 : 0
        );
        return kDDERR_INVALIDPARAMS;
    }
    deferredReleases.Push(zbufRaw);

    std::shared_ptr<D3D11Backend> acquired = ddraw_ ? ddraw_->AcquireD3D11Backend() : nullptr;
    if (!acquired) {
        return kDDERR_GENERIC;
    }
    backendOp = D3D11Backend::TryEnterOperation(std::move(acquired));
    if (!backendOp || backendOp->IsDeviceLost()) {
        return kDDERR_SURFACELOST;
    }
    D3D11Backend* backend = backendOp.Get();

    // If switching away from the main backbuffer mid-scene while commands are queued,
    // flush the recorded batch immediately onto mainBackbuffer_ before binding the new RTT.
    if (newRt != renderTarget_ && inScene_ && !recordedCommands_.empty()) {
        ++midSceneFlushes_;
        const bool isPreWorldRttFlush =
            (renderTarget_ == mainBackbuffer_) &&
            (newRt != mainBackbuffer_) &&
            !worldGeometryEndSeenInScene_ &&
            !worldEndSeenInScene_;
#ifdef BW_ENABLE_CAPTURE_AB
        const HRESULT flushHr = FlushRecordedFrame(
            backend,
            /*isEndOfScene=*/false,
            IsLiveVanillaPreviewActive(backend),
            isPreWorldRttFlush,
            &deferredReleases
        );
#else
        const HRESULT flushHr = FlushRecordedFrame(
            backend,
            /*isEndOfScene=*/false,
            /*vanillaOverride=*/false,
            isPreWorldRttFlush,
            &deferredReleases
        );
#endif
        if (FAILED(flushHr)) {
            return flushHr;
        }
    }

    // Ensure GPU views exist and unbind active PS SRVs / OM RTVs to prevent D3D11 hazards.
    // Supports both Strategy 0 RTT (matching attached Z-buffer) and Z-less RTT (no attached Z-buffer).
    if (!backend->AcquireSurfaceRtv(newRt)) {
        return kDDERR_GENERIC;
    }
    if (zbufRaw != nullptr && !backend->AcquireSurfaceDsv(zbufRaw, /*shaderReadable=*/(newRt == mainBackbuffer_))) {
        return kDDERR_GENERIC;
    }
    backend->UnbindPipelineViews();

    rttRestoreCleanup.Dismiss();

    if (newRt != renderTarget_) {
        newRt->AddRef();
        deferredReleases.Push(renderTarget_);
        renderTarget_ = newRt;
    }

    // Per Direct3D 7 spec, SetRenderTarget resets viewport to the full new target dimensions.
    liveState_.viewport.dwX = 0u;
    liveState_.viewport.dwY = 0u;
    liveState_.viewport.dwWidth = newRt->GetWidth();
    liveState_.viewport.dwHeight = newRt->GetHeight();
    liveState_.viewport.dvMinZ = 0.0f;
    liveState_.viewport.dvMaxZ = 1.0f;

    bool restoredMainRt = false;
    if (renderTarget_ != mainBackbuffer_) {
        rttOwnerThreadId_ = curTid;
    } else if (rttOwnerThreadId_ != 0u) {
        rttOwnerThreadId_ = 0u;
        restoredMainRt = true;
    }

    devLock.unlock();
    backendOp.Reset();
    if (restoredMainRt) {
        deviceTurnCv_.notify_all();
    }

    return kD3D_OK;
}

HRESULT STDMETHODCALLTYPE Dx7Direct3DDevice::GetRenderTarget(IDirectDrawSurface7** lplpRenderTarget) {
    if (!lplpRenderTarget) {
        return kDDERR_INVALIDPARAMS;
    }
    const DWORD curTid = GetCurrentThreadId();
    std::unique_lock<std::mutex> devLock(deviceMutex_);
    WaitForDeviceTurnLocked(devLock, curTid);

    *lplpRenderTarget = renderTarget_;
    if (renderTarget_) {
        renderTarget_->AddRef();
    }
    return kD3D_OK;
}

HRESULT STDMETHODCALLTYPE Dx7Direct3DDevice::Clear(
    DWORD dwCount,
    D3DRECT* lpRects,
    DWORD dwFlags,
    DWORD dwColor,
    float dvZ,
    DWORD dwStencil
) {
    if ((dwCount > 0u && !lpRects) || (dwCount == 0u && lpRects != nullptr)) {
        return kDDERR_INVALIDPARAMS;
    }

    constexpr DWORD kValidClearFlags = kD3DCLEAR_TARGET | kD3DCLEAR_ZBUFFER | kD3DCLEAR_STENCIL;
    if ((dwFlags & ~kValidClearFlags) != 0u || (dwFlags & kValidClearFlags) == 0u) {
        return kDDERR_INVALIDPARAMS;
    }

    const DWORD curTid = GetCurrentThreadId();
    DeferredComReleaseList deferredReleases;
    D3D11Backend::ScopedOperation backendOp;
    std::unique_lock<std::mutex> devLock(deviceMutex_);
    WaitForDeviceTurnLocked(devLock, curTid);

    if (!renderTarget_ || !ddraw_) {
        return kDDERR_GENERIC;
    }

    std::shared_ptr<D3D11Backend> acquired = ddraw_->AcquireD3D11Backend();
    if (!acquired) {
        return kDDERR_GENERIC;
    }
    backendOp = D3D11Backend::TryEnterOperation(std::move(acquired));
    if (!backendOp || backendOp->IsDeviceLost()) {
        return kDDERR_SURFACELOST;
    }
    D3D11Backend* backend = backendOp.Get();

    const bool wantTarget = (dwFlags & kD3DCLEAR_TARGET) != 0u;
    const bool wantZ = (dwFlags & kD3DCLEAR_ZBUFFER) != 0u;
    const bool wantStencil = (dwFlags & kD3DCLEAR_STENCIL) != 0u;

    // Ensure RTV first so any dirty CPU pixels are uploaded before partial clear / draw.
    ComRef<ID3D11RenderTargetView> rtv = backend->AcquireSurfaceRtv(renderTarget_);
    if (!rtv) {
        return kDDERR_GENERIC;
    }

    Dx7Surface* zbufRaw = nullptr;
    if (!ValidateAttachedZBuffer(renderTarget_, zbufRaw, nullptr, &deferredReleases)) {
        return kDDERR_INVALIDPARAMS;
    }
    deferredReleases.Push(zbufRaw);

    ComRef<ID3D11DepthStencilView> dsv;
    if (zbufRaw != nullptr) {
        dsv = backend->AcquireSurfaceDsv(zbufRaw, /*shaderReadable=*/(renderTarget_ == mainBackbuffer_));
        if (!dsv && (wantZ || wantStencil)) {
            return kDDERR_GENERIC;
        }
    } else if ((wantZ || wantStencil) && !wantTarget) {
        return kDDERR_INVALIDPARAMS;
    }

    const uint32_t rtW = renderTarget_->GetWidth();
    const uint32_t rtH = renderTarget_->GetHeight();
    if (rtW == 0u || rtH == 0u) {
        return kD3D_OK;
    }

    // Clamp active viewport to render target bounds.
    const LONG vpL = std::clamp<LONG>(static_cast<LONG>(liveState_.viewport.dwX), 0, static_cast<LONG>(rtW));
    const LONG vpT = std::clamp<LONG>(static_cast<LONG>(liveState_.viewport.dwY), 0, static_cast<LONG>(rtH));
    const LONG vpR = std::clamp<LONG>(
        static_cast<LONG>(liveState_.viewport.dwX) + static_cast<LONG>(liveState_.viewport.dwWidth),
        vpL,
        static_cast<LONG>(rtW)
    );
    const LONG vpB = std::clamp<LONG>(
        static_cast<LONG>(liveState_.viewport.dwY) + static_cast<LONG>(liveState_.viewport.dwHeight),
        vpT,
        static_cast<LONG>(rtH)
    );
    if (vpL >= vpR || vpT >= vpB) {
        return kD3D_OK;
    }

    clearRectScratch_.clear();
    if (dwCount == 0u) {
        clearRectScratch_.push_back(RECT{vpL, vpT, vpR, vpB});
    } else {
        clearRectScratch_.reserve(dwCount);
        for (DWORD i = 0u; i < dwCount; ++i) {
            const LONG l = std::max<LONG>(lpRects[i].x1, vpL);
            const LONG t = std::max<LONG>(lpRects[i].y1, vpT);
            const LONG r = std::min<LONG>(lpRects[i].x2, vpR);
            const LONG b = std::min<LONG>(lpRects[i].y2, vpB);
            if (l < r && t < b) {
                clearRectScratch_.push_back(RECT{l, t, r, b});
            }
        }
    }

    if (clearRectScratch_.empty()) {
        return kD3D_OK;
    }

    float colorRgba[4]{};
    UnpackD3DColorRgba(dwColor, colorRgba);

    if (ShouldRecordCurrentPass(backend)) {
        const dx7_bridge::SceneMode recMode = GetBridgeSceneMode();
        if (recMode == dx7_bridge::SceneMode::Mission) {
            missionPassLatched_ = true;
            worldPassLatched_ = true;
        } else if (recMode == dx7_bridge::SceneMode::Bunker) {
            worldPassLatched_ = true;
        }
        const uint32_t rectCount = static_cast<uint32_t>(clearRectScratch_.size());
        const uint32_t rectBytes = rectCount * static_cast<uint32_t>(sizeof(RECT));
        const uint32_t rectOffset = AppendToRecordedArena(
            clearRectScratch_.data(),
            rectBytes,
            static_cast<uint32_t>(alignof(RECT))
        );

        RecordedClearData rec{};
        rec.rectOffset = rectOffset;
        rec.rectCount = rectCount;
        rec.clearColor = wantTarget;
        rec.clearDepth = wantZ && (dsv != nullptr);
        rec.clearStencil = wantStencil && (dsv != nullptr);
        rec.stencilValue = static_cast<uint8_t>(dwStencil & 0xFFu);
        std::memcpy(rec.colorRgba, colorRgba, sizeof(colorRgba));
        rec.depthValue = dvZ;

        const uint32_t payloadIdx = static_cast<uint32_t>(recordedClears_.size());
        recordedClears_.push_back(rec);
        recordedCommands_.push_back(RecordedCommand{RecordedCmdKind::Clear, payloadIdx});
        return kD3D_OK;
    }

    if (renderTarget_ == mainBackbuffer_ && !recordedCommands_.empty()) {
#ifdef BW_ENABLE_CAPTURE_AB
        const HRESULT flushHr = FlushRecordedFrame(
            backend,
            /*isEndOfScene=*/false,
            IsLiveVanillaPreviewActive(backend),
            /*isPreWorldRttFlush=*/false,
            &deferredReleases
        );
#else
        const HRESULT flushHr = FlushRecordedFrame(
            backend,
            /*isEndOfScene=*/false,
            /*vanillaOverride=*/false,
            /*isPreWorldRttFlush=*/false,
            &deferredReleases
        );
#endif
        if (FAILED(flushHr)) {
            return flushHr;
        }
    }

    const bool ok = backend->ClearSurfaceRects(
        rtv.Get(),
        dsv.Get(),
        rtW,
        rtH,
        clearRectScratch_.data(),
        static_cast<uint32_t>(clearRectScratch_.size()),
        wantTarget,
        colorRgba,
        wantZ && (dsv != nullptr),
        dvZ,
        wantStencil && (dsv != nullptr),
        static_cast<uint8_t>(dwStencil & 0xFFu)
    );
    if (!ok) {
        return backend->IsDeviceLost() ? kDDERR_SURFACELOST : kDDERR_GENERIC;
    }

    if (wantTarget) {
        renderTarget_->MarkGpuAuthoritative();
    }
    return kD3D_OK;
}

// ---------------------------------------------------------------------------
// Transforms, Viewport, Material, Lights, Render/Texture States & StateBlocks
// ---------------------------------------------------------------------------

HRESULT STDMETHODCALLTYPE Dx7Direct3DDevice::SetTransform(DWORD dtstTransformStateType, D3DMATRIX* lpD3DMatrix) {
    if (!lpD3DMatrix) {
        return kDDERR_INVALIDPARAMS;
    }
    const DWORD curTid = GetCurrentThreadId();
    std::unique_lock<std::mutex> devLock(deviceMutex_);
    WaitForDeviceTurnLocked(devLock, curTid);
    return DispatchSetTransform(liveState_, stateBlocks_, dtstTransformStateType, *lpD3DMatrix);
}

HRESULT STDMETHODCALLTYPE Dx7Direct3DDevice::GetTransform(DWORD dtstTransformStateType, D3DMATRIX* lpD3DMatrix) {
    const DWORD curTid = GetCurrentThreadId();
    std::unique_lock<std::mutex> devLock(deviceMutex_);
    WaitForDeviceTurnLocked(devLock, curTid);
    return GetLiveTransform(liveState_, dtstTransformStateType, lpD3DMatrix);
}

HRESULT STDMETHODCALLTYPE Dx7Direct3DDevice::MultiplyTransform(DWORD dtstTransformStateType, D3DMATRIX* lpD3DMatrix) {
    if (!lpD3DMatrix) {
        return kDDERR_INVALIDPARAMS;
    }
    const DWORD curTid = GetCurrentThreadId();
    std::unique_lock<std::mutex> devLock(deviceMutex_);
    WaitForDeviceTurnLocked(devLock, curTid);
    return MultiplyLiveTransform(liveState_, dtstTransformStateType, *lpD3DMatrix);
}

HRESULT STDMETHODCALLTYPE Dx7Direct3DDevice::SetViewport(D3DVIEWPORT7* lpViewport) {
    if (!lpViewport) {
        return kDDERR_INVALIDPARAMS;
    }
    const DWORD curTid = GetCurrentThreadId();
    std::unique_lock<std::mutex> devLock(deviceMutex_);
    WaitForDeviceTurnLocked(devLock, curTid);
    return DispatchSetViewport(liveState_, stateBlocks_, *lpViewport);
}

HRESULT STDMETHODCALLTYPE Dx7Direct3DDevice::GetViewport(D3DVIEWPORT7* lpViewport) {
    const DWORD curTid = GetCurrentThreadId();
    std::unique_lock<std::mutex> devLock(deviceMutex_);
    WaitForDeviceTurnLocked(devLock, curTid);
    return GetLiveViewport(liveState_, lpViewport);
}

HRESULT STDMETHODCALLTYPE Dx7Direct3DDevice::SetMaterial(D3DMATERIAL7* lpMaterial) {
    if (!lpMaterial) {
        return kDDERR_INVALIDPARAMS;
    }
    const DWORD curTid = GetCurrentThreadId();
    std::unique_lock<std::mutex> devLock(deviceMutex_);
    WaitForDeviceTurnLocked(devLock, curTid);
    return DispatchSetMaterial(liveState_, stateBlocks_, *lpMaterial);
}

HRESULT STDMETHODCALLTYPE Dx7Direct3DDevice::GetMaterial(D3DMATERIAL7* lpMaterial) {
    const DWORD curTid = GetCurrentThreadId();
    std::unique_lock<std::mutex> devLock(deviceMutex_);
    WaitForDeviceTurnLocked(devLock, curTid);
    return GetLiveMaterial(liveState_, lpMaterial);
}

HRESULT STDMETHODCALLTYPE Dx7Direct3DDevice::SetLight(DWORD dwLightIndex, D3DLIGHT7* lpLight) {
    if (!lpLight) {
        return kDDERR_INVALIDPARAMS;
    }
    const DWORD curTid = GetCurrentThreadId();
    std::unique_lock<std::mutex> devLock(deviceMutex_);
    WaitForDeviceTurnLocked(devLock, curTid);
    const HRESULT hr = DispatchSetLight(liveState_, stateBlocks_, dwLightIndex, *lpLight);
    if (SUCCEEDED(hr) && dwLightIndex == 0u && !stateBlocks_.IsRecording()) {
        RefreshCapturedSunFromLiveState(/*clearIfDisabled=*/false);
    }
    return hr;
}

HRESULT STDMETHODCALLTYPE Dx7Direct3DDevice::GetLight(DWORD dwLightIndex, D3DLIGHT7* lpLight) {
    const DWORD curTid = GetCurrentThreadId();
    std::unique_lock<std::mutex> devLock(deviceMutex_);
    WaitForDeviceTurnLocked(devLock, curTid);
    return GetLiveLight(liveState_, dwLightIndex, lpLight);
}

HRESULT STDMETHODCALLTYPE Dx7Direct3DDevice::LightEnable(DWORD dwLightIndex, BOOL bEnable) {
    const DWORD curTid = GetCurrentThreadId();
    std::unique_lock<std::mutex> devLock(deviceMutex_);
    WaitForDeviceTurnLocked(devLock, curTid);
    const HRESULT hr = DispatchSetLightEnable(liveState_, stateBlocks_, dwLightIndex, bEnable);
    if (SUCCEEDED(hr) && dwLightIndex == 0u && !stateBlocks_.IsRecording()) {
        RefreshCapturedSunFromLiveState(/*clearIfDisabled=*/!inScene_);
    }
    return hr;
}

HRESULT STDMETHODCALLTYPE Dx7Direct3DDevice::GetLightEnable(DWORD dwLightIndex, BOOL* pbEnable) {
    const DWORD curTid = GetCurrentThreadId();
    std::unique_lock<std::mutex> devLock(deviceMutex_);
    WaitForDeviceTurnLocked(devLock, curTid);
    return GetLiveLightEnable(liveState_, dwLightIndex, pbEnable);
}

HRESULT STDMETHODCALLTYPE Dx7Direct3DDevice::SetRenderState(DWORD dwRenderStateType, DWORD dwRenderState) {
    const DWORD curTid = GetCurrentThreadId();
    std::unique_lock<std::mutex> devLock(deviceMutex_);
    WaitForDeviceTurnLocked(devLock, curTid);
    return DispatchSetRenderState(liveState_, stateBlocks_, dwRenderStateType, dwRenderState);
}

HRESULT STDMETHODCALLTYPE Dx7Direct3DDevice::GetRenderState(DWORD dwRenderStateType, LPDWORD lpdwRenderState) {
    const DWORD curTid = GetCurrentThreadId();
    std::unique_lock<std::mutex> devLock(deviceMutex_);
    WaitForDeviceTurnLocked(devLock, curTid);
    return GetLiveRenderState(liveState_, dwRenderStateType, lpdwRenderState);
}

HRESULT STDMETHODCALLTYPE Dx7Direct3DDevice::GetTexture(DWORD dwStage, IDirectDrawSurface7** lplpTexture) {
    const DWORD curTid = GetCurrentThreadId();
    std::unique_lock<std::mutex> devLock(deviceMutex_);
    WaitForDeviceTurnLocked(devLock, curTid);
    return GetLiveTexture(liveState_, dwStage, lplpTexture);
}

HRESULT STDMETHODCALLTYPE Dx7Direct3DDevice::SetTexture(DWORD dwStage, IDirectDrawSurface7* lpTexture) {
    const DWORD curTid = GetCurrentThreadId();
    DeferredComReleaseList deferredReleases;
    std::unique_lock<std::mutex> devLock(deviceMutex_);
    WaitForDeviceTurnLocked(devLock, curTid);
    IDirectDrawSurface7* replacedTex = nullptr;
    const HRESULT hr = DispatchSetTexture(liveState_, stateBlocks_, dwStage, lpTexture, &replacedTex);
    deferredReleases.Push(replacedTex);
    return hr;
}

HRESULT STDMETHODCALLTYPE Dx7Direct3DDevice::GetTextureStageState(DWORD dwStage, DWORD dwState, LPDWORD lpdwValue) {
    const DWORD curTid = GetCurrentThreadId();
    std::unique_lock<std::mutex> devLock(deviceMutex_);
    WaitForDeviceTurnLocked(devLock, curTid);
    return GetLiveTextureStageState(liveState_, dwStage, dwState, lpdwValue);
}

HRESULT STDMETHODCALLTYPE Dx7Direct3DDevice::SetTextureStageState(DWORD dwStage, DWORD dwState, DWORD dwValue) {
    const DWORD curTid = GetCurrentThreadId();
    std::unique_lock<std::mutex> devLock(deviceMutex_);
    WaitForDeviceTurnLocked(devLock, curTid);
    return DispatchSetTextureStageState(liveState_, stateBlocks_, dwStage, dwState, dwValue);
}

HRESULT STDMETHODCALLTYPE Dx7Direct3DDevice::ValidateDevice(LPDWORD lpdwPasses) {
    const DWORD curTid = GetCurrentThreadId();
    std::unique_lock<std::mutex> devLock(deviceMutex_);
    WaitForDeviceTurnLocked(devLock, curTid);
    return ValidateFfpDevice(liveState_, lpdwPasses);
}

HRESULT STDMETHODCALLTYPE Dx7Direct3DDevice::BeginStateBlock() {
    const DWORD curTid = GetCurrentThreadId();
    StateBlockRecord discardedBlock;
    std::unique_lock<std::mutex> devLock(deviceMutex_);
    WaitForDeviceTurnLocked(devLock, curTid);
    const HRESULT hr = stateBlocks_.BeginStateBlock(&discardedBlock);
    if (SUCCEEDED(hr)) {
        stateBlockOwnerThreadId_ = curTid;
    }
    return hr;
}

HRESULT STDMETHODCALLTYPE Dx7Direct3DDevice::EndStateBlock(LPDWORD lpdwBlockHandle) {
    const DWORD curTid = GetCurrentThreadId();
    std::unique_lock<std::mutex> devLock(deviceMutex_);
    WaitForDeviceTurnLocked(devLock, curTid);
    const HRESULT hr = stateBlocks_.EndStateBlock(lpdwBlockHandle);
    bool ended = false;
    if (!stateBlocks_.IsRecording() && stateBlockOwnerThreadId_ != 0u) {
        stateBlockOwnerThreadId_ = 0u;
        ended = true;
    }
    devLock.unlock();
    if (ended) {
        deviceTurnCv_.notify_all();
    }
    return hr;
}

HRESULT STDMETHODCALLTYPE Dx7Direct3DDevice::ApplyStateBlock(DWORD dwBlockHandle) {
    const DWORD curTid = GetCurrentThreadId();
    DeferredComReleaseList deferredReleases;
    std::unique_lock<std::mutex> devLock(deviceMutex_);
    WaitForDeviceTurnLocked(devLock, curTid);
    IDirectDrawSurface7* replaced[kMaxTextureStages]{};
    size_t replacedCount = 0u;
    const HRESULT hr = stateBlocks_.ApplyStateBlock(
        dwBlockHandle,
        liveState_,
        replaced,
        kMaxTextureStages,
        &replacedCount
    );
    for (size_t i = 0u; i < replacedCount; ++i) {
        deferredReleases.Push(replaced[i]);
    }
    if (SUCCEEDED(hr)) {
        RefreshCapturedSunFromLiveState(/*clearIfDisabled=*/false);
    }
    return hr;
}

HRESULT STDMETHODCALLTYPE Dx7Direct3DDevice::CaptureStateBlock(DWORD dwBlockHandle) {
    const DWORD curTid = GetCurrentThreadId();
    DeferredComReleaseList deferredReleases;
    std::unique_lock<std::mutex> devLock(deviceMutex_);
    WaitForDeviceTurnLocked(devLock, curTid);
    IDirectDrawSurface7* replaced[kMaxTextureStages]{};
    size_t replacedCount = 0u;
    const HRESULT hr = stateBlocks_.CaptureStateBlock(
        dwBlockHandle,
        liveState_,
        replaced,
        kMaxTextureStages,
        &replacedCount
    );
    for (size_t i = 0u; i < replacedCount; ++i) {
        deferredReleases.Push(replaced[i]);
    }
    return hr;
}

HRESULT STDMETHODCALLTYPE Dx7Direct3DDevice::DeleteStateBlock(DWORD dwBlockHandle) {
    const DWORD curTid = GetCurrentThreadId();
    StateBlockRecord deletedBlock;
    std::unique_lock<std::mutex> devLock(deviceMutex_);
    WaitForDeviceTurnLocked(devLock, curTid);
    return stateBlocks_.DeleteStateBlock(dwBlockHandle, &deletedBlock);
}

HRESULT STDMETHODCALLTYPE Dx7Direct3DDevice::CreateStateBlock(DWORD d3dsbtype, LPDWORD lpdwBlockHandle) {
    const DWORD curTid = GetCurrentThreadId();
    std::unique_lock<std::mutex> devLock(deviceMutex_);
    WaitForDeviceTurnLocked(devLock, curTid);
    return stateBlocks_.CreateStateBlock(d3dsbtype, liveState_, lpdwBlockHandle);
}

HRESULT STDMETHODCALLTYPE Dx7Direct3DDevice::PreLoad(IDirectDrawSurface7* lpddsTexture) {
    if (!lpddsTexture) {
        return kDDERR_INVALIDPARAMS;
    }
    Dx7Surface* surf = Dx7Surface::FromInterface(lpddsTexture);
    if (!surf) {
        return kDDERR_INVALIDPARAMS;
    }
    const DWORD curTid = GetCurrentThreadId();
    D3D11Backend::ScopedOperation backendOp;
    std::unique_lock<std::mutex> devLock(deviceMutex_);
    WaitForDeviceTurnLocked(devLock, curTid);
    backendOp = D3D11Backend::TryEnterOperation(ddraw_ ? ddraw_->AcquireD3D11Backend() : nullptr);
    if (backendOp && !backendOp->IsDeviceLost() && !IsDepthFormat(surf->GetPixelFormatEnum())) {
        (void)backendOp->AcquireSurfaceTextureSrv(surf, false);
    }
    return kD3D_OK;
}

// ---------------------------------------------------------------------------
// Per-Frame Draw Recorder, CSM Replay & Draw Execution
// ---------------------------------------------------------------------------

#ifdef BW_ENABLE_CAPTURE_AB
bool Dx7Direct3DDevice::IsLiveVanillaPreviewActive(D3D11Backend* backend) const noexcept {
    if (!backend) {
        return false;
    }
    return backend->GetCaptureController().IsLiveVanillaPreview(backend->GetEffectiveCaptureConfig());
}
#endif

bool Dx7Direct3DDevice::ShouldRecordCurrentPass(D3D11Backend* backend) const noexcept {
    if (!inScene_ || !renderTarget_ || renderTarget_ != mainBackbuffer_ || worldEndFlushedInScene_) {
        return false;
    }
    const dx7_bridge::SceneMode mode = GetBridgeSceneMode();
    const bool isMissionMode =
        (mode == dx7_bridge::SceneMode::Mission) ||
        (missionPassLatched_ && mode == dx7_bridge::SceneMode::Unknown);
    const bool isWorldMode =
        isMissionMode ||
        (mode == dx7_bridge::SceneMode::Bunker) ||
        (worldPassLatched_ && mode == dx7_bridge::SceneMode::Unknown);
    if (!isWorldMode) {
        return false;
    }
    if (!backend || backend->IsDeviceLost() || !backend->AreFfpShadersReady()) {
        return false;
    }
    const bool csmWanted =
        isMissionMode &&
        backend->AreShadowShadersReady() &&
        backend->GetEffectiveShadowsConfig().enabled;
    const GraphicsConfig gfxCfg = backend->GetEffectiveGraphicsConfig();
    const TerrainConfig terrainCfg = backend->GetEffectiveTerrainConfig();
    const bool stage4Wanted =
        gfxCfg.dynamicLights ||
        gfxCfg.ssao ||
        gfxCfg.fxaa ||
        (isMissionMode && backend->AreGrassShadersReady() && terrainCfg.grassQuality > 0u);
    const bool skinnedCharsWanted =
        isWorldMode &&
        gfxCfg.hdContent &&
        backend->AreSkinnedCharShadersReady() &&
        backend->IsSkinnedCharActiveOrQueued();
    const bool vfxWanted =
        isMissionMode &&
        gfxCfg.hdContent &&
        gfxCfg.vfxOverhaul &&
        backend->IsVfxAssetsAvailable();
#ifdef BW_ENABLE_CAPTURE_AB
    const bool captureWanted =
        isWorldMode &&
        backend->GetEffectiveCaptureConfig().enabled;
    return csmWanted || stage4Wanted || skinnedCharsWanted || vfxWanted || captureWanted;
#else
    return csmWanted || stage4Wanted || skinnedCharsWanted || vfxWanted;
#endif
}

void Dx7Direct3DDevice::RefreshCapturedSunFromLiveState(bool clearIfDisabled) noexcept {
    if (renderTarget_ != mainBackbuffer_) {
        return;
    }
    const bool light0Set = (liveState_.lightSetMask & 1u) != 0u;
    const bool light0Enabled = (liveState_.lightEnabledMask & 1u) != 0u;
    if (light0Set && light0Enabled && liveState_.lights[0].dltType == kD3DLIGHT_DIRECTIONAL) {
        const D3DVECTOR& d = liveState_.lights[0].dvDirection;
        const float lenSq = d.x * d.x + d.y * d.y + d.z * d.z;
        if (std::isfinite(lenSq) && lenSq > 1.0e-8f) {
            capturedSunDir_ = d;
            hasCapturedSun_ = true;
            return;
        }
    }
    if (clearIfDisabled && (!light0Enabled || !light0Set)) {
        hasCapturedSun_ = false;
    }
}

void Dx7Direct3DDevice::CaptureMainSceneCamera(
    const FfpState& drawState,
    bool isTerrainDraw,
    bool isCasterCandidate
) noexcept {
    if (renderTarget_ != mainBackbuffer_ || worldEndFlushedInScene_) {
        return;
    }
    const uint32_t priority = isTerrainDraw ? 3u : (isCasterCandidate ? 2u : 1u);
    if (priority > capturedCameraPriority_ || (priority == 3u && capturedCameraPriority_ == 3u)) {
        capturedCameraPriority_ = priority;
        capturedCameraView_ = drawState.view;
        capturedCameraProj_ = drawState.projection;
        capturedCameraViewport_ = drawState.viewport;
    }
    if (priority > sceneCameraPriority_ || (priority == 3u && sceneCameraPriority_ == 3u)) {
        sceneCameraPriority_ = priority;
        sceneCameraView_ = drawState.view;
        sceneCameraProj_ = drawState.projection;
        sceneCameraViewport_ = drawState.viewport;
    }
}

uint32_t Dx7Direct3DDevice::AppendToRecordedArena(
    const void* data,
    uint32_t byteSize,
    uint32_t alignment
) {
    const size_t align = std::max<size_t>(alignment, 1u);
    const size_t aligned = (recordedArena_.size() + (align - 1u)) & ~(align - 1u);
    recordedArena_.resize(aligned + byteSize);
    if (byteSize > 0u && data != nullptr) {
        std::memcpy(recordedArena_.data() + aligned, data, byteSize);
    }
    return static_cast<uint32_t>(aligned);
}

void Dx7Direct3DDevice::OnBridgeBoundaryEvent(BridgeBoundaryEvent evt, void* userData) noexcept {
    DeferredComReleaseList deferredReleases;
#ifdef BW_ENABLE_CAPTURE_AB
    // Declared BEFORE deviceMutex_ lock so any overflow join runs strictly outside deviceMutex_
    // while backend stays strongly pinned across concurrent RestoreAllSurfaces.
    struct ScopedBoundaryOverflowJoin {
        std::shared_ptr<D3D11Backend> backend;
        std::thread thread;
        ~ScopedBoundaryOverflowJoin() noexcept {
            if (thread.joinable()) {
                if (backend != nullptr) {
                    backend->GetCaptureController().FinishStopVideoRecording(
                        thread,
                        /*waitForFinalizers=*/false
                    );
                } else {
                    try {
                        thread.join();
                    } catch (...) {
                    }
                }
            }
            backend.reset();
        }
    } overflowVideoJoin;
#endif
    D3D11Backend::ScopedOperation backendOp;
    try {
        auto* self = static_cast<Dx7Direct3DDevice*>(userData);
        if (!self) {
            return;
        }
        std::unique_lock<std::mutex> lock(self->deviceMutex_);
    if (!self->inScene_) {
        return;
    }
    if (evt == BridgeBoundaryEvent::WorldGeometryEnd) {
        if (self->renderTarget_ != self->mainBackbuffer_ ||
            self->worldGeometryEndSeenInScene_ ||
            self->worldEndSeenInScene_) {
            return;
        }
        self->worldGeometryEndSeenInScene_ = true;
        self->worldGeometryEndCmdIndex_ = static_cast<uint32_t>(self->recordedCommands_.size());
        backendOp = D3D11Backend::TryEnterOperation(self->ddraw_ ? self->ddraw_->TryAcquireD3D11Backend() : nullptr);
        if (!self->recordedCommands_.empty() || self->ShouldRecordCurrentPass(backendOp.Get())) {
            self->recordedCommands_.push_back(RecordedCommand{RecordedCmdKind::WorldGeometryEnd, 0u});
        }
    } else if (evt == BridgeBoundaryEvent::WorldEnd) {
        if (self->worldEndSeenInScene_) {
            return;
        }
        self->worldEndSeenInScene_ = true;
        if (self->renderTarget_ == self->mainBackbuffer_) {
            self->worldEndCmdIndex_ = static_cast<uint32_t>(self->recordedCommands_.size());
            backendOp = D3D11Backend::TryEnterOperation(self->ddraw_ ? self->ddraw_->AcquireD3D11Backend() : nullptr);
            D3D11Backend* backend = backendOp.Get();
            if (backend && !backend->IsDeviceLost()) {
#ifdef BW_ENABLE_CAPTURE_AB
                const Dx7CaptureConfig capCfg = backend->GetEffectiveCaptureConfig();
                Dx7CaptureController& capCtrl = backend->GetCaptureController();
                const dx7_bridge::SceneMode curMode = GetBridgeSceneMode();
                const bool isMissionFlush =
                    (curMode == dx7_bridge::SceneMode::Mission) ||
                    (self->missionPassLatched_ && curMode == dx7_bridge::SceneMode::Unknown);
                const bool isWorldFlush =
                    isMissionFlush ||
                    (curMode == dx7_bridge::SceneMode::Bunker) ||
                    (self->worldPassLatched_ && curMode == dx7_bridge::SceneMode::Unknown);

                auto queueStoppedWriter = [&](std::thread&& t) noexcept {
                    if (!t.joinable()) {
                        return;
                    }
                    if (self->pendingVideoJoinCount_ < self->pendingVideoJoins_.size()) {
                        self->pendingVideoJoins_[self->pendingVideoJoinCount_++] =
                            PendingVideoJoin{backendOp.Shared(), std::move(t)};
                    } else {
                        if (overflowVideoJoin.thread.joinable()) {
                            if (overflowVideoJoin.backend != nullptr) {
                                overflowVideoJoin.backend->GetCaptureController().FinishStopVideoRecording(
                                    overflowVideoJoin.thread,
                                    /*waitForFinalizers=*/false
                                );
                            } else {
                                try {
                                    overflowVideoJoin.thread.join();
                                } catch (...) {
                                }
                            }
                        }
                        overflowVideoJoin.backend = backendOp.Shared();
                        overflowVideoJoin.thread = std::move(t);
                    }
                };

                // Gate F11 dual video recording strictly to active Mission scenes:
                // stop cleanly when leaving Mission, and toggle cleanly at Mission WorldEnd.
                // Never join writer threads while holding deviceMutex_ (or while inScene_ is true);
                // defer join to EndScene() strictly after inScene_=false and deviceMutex_ unlock.
                if (!isMissionFlush) {
                    if (capCtrl.IsVideoRecording(capCfg)) {
                        BW_LOG_INFO("Capture: non-Mission WorldEnd; stopping dual video recording");
                        queueStoppedWriter(capCtrl.BeginStopVideoRecording(backend));
                    }
                    if (capCtrl.ConsumePendingVideoToggle()) {
                        BW_LOG_INFO("Capture: F11 video recording ignored outside active Mission");
                    }
                } else if (capCfg.enabled && capCtrl.ConsumePendingVideoToggle()) {
                    if (capCtrl.IsVideoRecording(capCfg)) {
                        queueStoppedWriter(capCtrl.BeginStopVideoRecording(backend));
                    } else {
                        (void)capCtrl.StartVideoRecording(
                            backend,
                            capCfg,
                            self->renderTarget_->GetWidth(),
                            self->renderTarget_->GetHeight()
                        );
                    }
                }

                const bool wantShotDemand = isWorldFlush && capCtrl.HasPendingScreenshot(capCfg);
                const bool wantVideoDemand = isMissionFlush && capCtrl.IsVideoRecording(capCfg);

                const bool canDualPassCapture =
                    capCfg.enabled &&
                    !self->hasWorldMutatingFlushThisScene_ &&
                    !self->recordedCommands_.empty() &&
                    (wantShotDemand || wantVideoDemand);

                if (canDualPassCapture) {
                    bool wantScreenshot = false;
                    bool wantVideoFrame = false;
                    capCtrl.ConsumeDualPassCaptureDemand(
                        capCfg,
                        wantScreenshot,
                        wantVideoFrame,
                        /*allowVideo=*/isMissionFlush
                    );

                    const uint32_t rtW = self->renderTarget_->GetWidth();
                    const uint32_t rtH = self->renderTarget_->GetHeight();
                    bool passAOk = false;

                    // Ensure main backbuffer RTV exists (syncing any initial CPU pixels) before
                    // cloning initial state into capture scratch targets.
                    ComRef<ID3D11RenderTargetView> mainRtv = backend->AcquireSurfaceRtv(self->renderTarget_);
                    Dx7Surface* zbufRaw = nullptr;
                    const bool hasMainDepth =
                        ValidateAttachedZBuffer(self->renderTarget_, zbufRaw, nullptr, &deferredReleases) &&
                        (zbufRaw != nullptr);
                    deferredReleases.Push(zbufRaw);

                    if (mainRtv != nullptr && backend->EnsureCaptureScratchTargets(rtW, rtH)) {
                        bool hasFullColorClear = false;
                        bool hasFullDepthClear = false;
                        for (const RecordedCommand& cmd : self->recordedCommands_) {
                            if (cmd.kind == RecordedCmdKind::Draw) {
                                break;
                            }
                            if (cmd.kind == RecordedCmdKind::Clear) {
                                const RecordedClearData& clr = self->recordedClears_[cmd.payloadIndex];
                                const RECT* rects = (clr.rectCount > 0u)
                                    ? reinterpret_cast<const RECT*>(self->recordedArena_.data() + clr.rectOffset)
                                    : nullptr;
                                const bool isFull =
                                    (clr.rectCount == 1u) &&
                                    (rects != nullptr) &&
                                    (rects[0].left == 0) &&
                                    (rects[0].top == 0) &&
                                    (static_cast<uint32_t>(rects[0].right) == rtW) &&
                                    (static_cast<uint32_t>(rects[0].bottom) == rtH);
                                if (isFull && clr.clearColor) {
                                    hasFullColorClear = true;
                                }
                                if (isFull && clr.clearDepth) {
                                    hasFullDepthClear = true;
                                }
                            }
                        }

                        if (backend->PrepareCaptureScratchFromBackbuffer(
                                self->renderTarget_,
                                hasFullColorClear,
                                hasFullDepthClear)) {
                            // Pass A (Vanilla): authentic retail mip/bilinear filtering (AF=1x),
                            // zero CSM/micro-detail/dynamic lights/SSAO/FXAA/PauseOverlay/LootOverlay, non-destructive.
                            ComRef<ID3D11RenderTargetView> scratchRtv = backend->AcquireCaptureScratchRtv();
                            ComRef<ID3D11DepthStencilView> scratchDsv =
                                hasMainDepth ? backend->AcquireCaptureScratchDsv() : nullptr;
                            if (scratchRtv != nullptr) {
                                const HRESULT passAHr = self->ReplayRecordedRange(
                                    backend,
                                    scratchRtv.Get(),
                                    scratchDsv.Get(),
                                    rtW,
                                    rtH,
                                    /*colorTargetSurface=*/nullptr,
                                    /*depthSurface=*/nullptr,
                                    /*vanillaOverride=*/true,
                                    /*mutateSceneState=*/false,
                                    /*bwReplayCtx=*/nullptr
                                );
                                passAOk = SUCCEEDED(passAHr);
                            }
                        }
                    }

                    // Pass B (Basov Works): full pipeline into main backbuffer + VFX + FXAA, BEFORE Pause/Loot Overlays and HUD.
                    const HRESULT flushHr = self->FlushRecordedFrame(
                        backend,
                        /*isEndOfScene=*/false,
                        /*vanillaOverride=*/false,
                        /*isPreWorldRttFlush=*/false,
                        &deferredReleases
                    );
                    if (SUCCEEDED(flushHr)) {
                        self->ExecuteWorldEndVfx(backend, &deferredReleases);
                        self->ExecuteWorldEndFxaa(backend);
                        if (passAOk) {
                            ComRef<ID3D11Texture2D> scratchColorTex = backend->AcquireCaptureScratchColorTexture();
                            ComRef<ID3D11Texture2D> mainColorTex = self->renderTarget_->AcquireGpuTexture();
                            std::thread resChangedWriter;
                            (void)capCtrl.CaptureDualPassWorldEnd(
                                backend,
                                capCfg,
                                scratchColorTex.Get(),
                                mainColorTex.Get(),
                                wantScreenshot,
                                wantVideoFrame,
                                &resChangedWriter
                            );
                            if (resChangedWriter.joinable()) {
                                queueStoppedWriter(std::move(resChangedWriter));
                            }
                        }
                        self->ExecuteWorldEndLootOverlay(backend);
                    }
                } else if (capCtrl.IsLiveVanillaPreview(capCfg)) {
                    // Live F9 Vanilla Preview: render main backbuffer with authentic vanilla settings
                    // and skip FXAA, tactical pause overlay, and loot overlay while preserving normal 2D HUD.
                    if (!self->recordedCommands_.empty()) {
                        (void)self->FlushRecordedFrame(
                            backend,
                            /*isEndOfScene=*/false,
                            /*vanillaOverride=*/true,
                            /*isPreWorldRttFlush=*/false,
                            &deferredReleases
                        );
                    }
                } else {
                    HRESULT flushHr = kD3D_OK;
                    if (!self->recordedCommands_.empty()) {
                        flushHr = self->FlushRecordedFrame(
                            backend,
                            /*isEndOfScene=*/false,
                            /*vanillaOverride=*/false,
                            /*isPreWorldRttFlush=*/false,
                            &deferredReleases
                        );
                    }
                    if (SUCCEEDED(flushHr)) {
                        self->ExecuteWorldEndPostPasses(backend, &deferredReleases);
                    }
                }
#else
                HRESULT flushHr = kD3D_OK;
                if (!self->recordedCommands_.empty()) {
                    flushHr = self->FlushRecordedFrame(
                        backend,
                        /*isEndOfScene=*/false,
                        /*vanillaOverride=*/false,
                        /*isPreWorldRttFlush=*/false,
                        &deferredReleases
                    );
                }
                if (SUCCEEDED(flushHr)) {
                    self->ExecuteWorldEndPostPasses(backend, &deferredReleases);
                }
#endif
            }
        }
        self->worldEndFlushedInScene_ = true;
    }
    } catch (const std::exception& ex) {
        BW_LOG_ERROR("Dx7Direct3DDevice::OnBridgeBoundaryEvent caught C++ exception: %s", ex.what());
    } catch (...) {
        BW_LOG_ERROR("Dx7Direct3DDevice::OnBridgeBoundaryEvent caught unknown C++ exception");
    }
}

void Dx7Direct3DDevice::ExecuteWorldEndVfx(
    D3D11Backend* backend,
    DeferredComReleaseList* deferredReleases
) noexcept {
    if (!backend || backend->IsDeviceLost() || renderTarget_ != mainBackbuffer_) {
        return;
    }

    const dx7_bridge::SceneMode curMode = GetBridgeSceneMode();
    const bool isMissionMode =
        (curMode == dx7_bridge::SceneMode::Mission) ||
        (missionPassLatched_ && curMode == dx7_bridge::SceneMode::Unknown);
    const GraphicsConfig graphicsCfg = backend->GetEffectiveGraphicsConfig();

    // Stage 9 Tier-3 VFX Pass: strictly Mission-only, strictly AFTER WorldGeometryEnd
    // (SSAO + foliage + 3D grass), and strictly BEFORE ExecuteWorldEndFxaa, Dual-Pass capture,
    // Loot/Pause overlays, and 2D HUD.
    if (!vfxExecutedThisScene_ &&
        isMissionMode &&
        graphicsCfg.hdContent &&
        graphicsCfg.vfxOverhaul &&
        backend->IsVfxAssetsAvailable()) {
        try {
            if (!vfxPreparedThisScene_) {
                vfxPreparedThisScene_ = true;
                const TerrainConfig terrainCfg = backend->GetEffectiveTerrainConfig();
                const std::vector<BwDx7VfxEvent> vfxEvents = CopyBridgeSubmittedVfxEvents();
                const std::vector<BwDx7VfxEmitter> vfxEmitters = CopyBridgeSubmittedVfxEmitters();
                BwDx7WeatherState submittedWeather{};
                const bool hasWeather =
                    graphicsCfg.vfxWeather && CopyBridgeSubmittedWeather(submittedWeather);
                const float windStr = std::clamp(terrainCfg.grassWind * 0.35f, 0.0f, 1.5f);
                vfxDynLightsScratch_.clear();
                backend->PrepareVfxFrame(
                    GetBridgeSimTime(),
                    vfxEvents,
                    vfxEmitters,
                    vfxDynLightsScratch_,
                    windStr,
                    hasWeather ? &submittedWeather : nullptr
                );
                if (graphicsCfg.dynamicLights && graphicsCfg.dynamicLightIntensity > 0.0f &&
                    !vfxDynLightsScratch_.empty()) {
                    std::vector<BwDx7DynamicLight> combined = CopyBridgeSubmittedLights();
                    combined.insert(combined.end(), vfxDynLightsScratch_.begin(), vfxDynLightsScratch_.end());
                    float camFocus[3]{};
                    bool hasCamFocus = false;
                    const D3DMATRIX& refView = (sceneCameraPriority_ > 0u) ? sceneCameraView_ : liveState_.view;
                    D3DMATRIX invRef{};
                    if (InvertD3DMatrix(refView, invRef) &&
                        std::isfinite(invRef.m[3][0]) &&
                        std::isfinite(invRef.m[3][1]) &&
                        std::isfinite(invRef.m[3][2])) {
                        camFocus[0] = invRef.m[3][0];
                        camFocus[1] = invRef.m[3][1];
                        camFocus[2] = invRef.m[3][2];
                        hasCamFocus = true;
                    }
                    if (!lastWorldDynLightsCb_) {
                        lastWorldDynLightsCb_ = std::make_unique<DynamicLightsConstants>();
                    }
                    *lastWorldDynLightsCb_ = DynamicLightsConstants{};
                    (void)SelectAndPopulateDynamicLights(
                        combined,
                        hasCamFocus ? camFocus : nullptr,
                        graphicsCfg.dynamicLightIntensity,
                        true,
                        *lastWorldDynLightsCb_
                    );
                }
            } else if (graphicsCfg.vfxWeather &&
                       backend->GetActiveVfxWeatherType() == dx7_bridge::kWeatherTypeNone) {
                // If an earlier flush prepared VFX before CDXAWeatherFX_Rain::Render ran
                // (post-WorldGeometryEnd), latch the weather state submitted before WorldEnd.
                BwDx7WeatherState lateWeather{};
                if (CopyBridgeSubmittedWeather(lateWeather)) {
                    backend->SetVfxWeatherState(&lateWeather);
                }
            }

            if (backend->HasActiveVfxVisuals()) {
                const D3DMATRIX& view = (sceneCameraPriority_ > 0u)
                    ? sceneCameraView_
                    : ((capturedCameraPriority_ > 0u) ? capturedCameraView_ : liveState_.view);
                const D3DMATRIX& proj = (sceneCameraPriority_ > 0u)
                    ? sceneCameraProj_
                    : ((capturedCameraPriority_ > 0u) ? capturedCameraProj_ : liveState_.projection);
                const D3DVIEWPORT7& vp = (sceneCameraPriority_ > 0u)
                    ? sceneCameraViewport_
                    : (hasSceneGeometryProj_ ? sceneGeometryViewport_ : liveState_.viewport);

                float camPos[3]{0.0f, 0.0f, 0.0f};
                D3DMATRIX invView{};
                if (InvertD3DMatrix(view, invView) &&
                    std::isfinite(invView.m[3][0]) &&
                    std::isfinite(invView.m[3][1]) &&
                    std::isfinite(invView.m[3][2])) {
                    camPos[0] = invView.m[3][0];
                    camPos[1] = invView.m[3][1];
                    camPos[2] = invView.m[3][2];
                }

                Dx7Surface* zbufRaw = nullptr;
                SurfaceReleaseGuard localZGuard(nullptr);
                if (ValidateAttachedZBuffer(renderTarget_, zbufRaw, nullptr, deferredReleases) && zbufRaw != nullptr) {
                    if (deferredReleases != nullptr) {
                        deferredReleases->Push(zbufRaw);
                    } else {
                        localZGuard.ptr = zbufRaw;
                    }
                }

                const DynamicLightsConstants* dynCbPtr = lastWorldDynLightsCb_.get();
                if (backend->ExecuteVfxPass(
                        renderTarget_,
                        zbufRaw,
                        view,
                        proj,
                        vp,
                        camPos,
                        lastWorldSunDir_,
                        lastWorldSunDiffuse_,
                        lastWorldSunAmbient_,
                        dynCbPtr)) {
                    worldPassHas3DDrawsInScene_ = true;
                }

                if (dynCbPtr != nullptr && dynCbPtr->lightInfo[0] > 0u) {
                    DynamicLightsConstants zeroDyn{};
                    (void)backend->UpdateDynamicLightsConstants(zeroDyn);
                }
            }
            vfxExecutedThisScene_ = true;
        } catch (...) {
            // Best-effort VFX pass: never terminate or break frame rendering on allocation failure.
        }
    }
}

void Dx7Direct3DDevice::ExecuteWorldEndFxaa(D3D11Backend* backend) noexcept {
    if (!backend || backend->IsDeviceLost() || renderTarget_ != mainBackbuffer_) {
        return;
    }

    const dx7_bridge::SceneMode curMode = GetBridgeSceneMode();
    const bool isWorldMode =
        (curMode == dx7_bridge::SceneMode::Mission) ||
        (curMode == dx7_bridge::SceneMode::Bunker) ||
        (worldPassLatched_ && curMode == dx7_bridge::SceneMode::Unknown);
    const GraphicsConfig graphicsCfg = backend->GetEffectiveGraphicsConfig();

    // Optional 3D-only FXAA strictly at WorldEnd (before capture, loot overlay, and 2D GUI/HUD).
    if (graphicsCfg.fxaa &&
        !fxaaExecutedThisScene_ &&
        isWorldMode &&
        worldPassHas3DDrawsInScene_ &&
        backend->ArePostProcessShadersReady()) {
        const D3DVIEWPORT7& fxaaVp = hasSceneGeometryProj_
            ? sceneGeometryViewport_
            : ((sceneCameraPriority_ > 0u) ? sceneCameraViewport_ : liveState_.viewport);
        if (backend->ExecuteFxaaPass(renderTarget_, fxaaVp)) {
            fxaaExecutedThisScene_ = true;
        }
    }
}

void Dx7Direct3DDevice::ExecuteWorldEndLootOverlay(D3D11Backend* backend) noexcept {
    if (!backend || backend->IsDeviceLost() || renderTarget_ != mainBackbuffer_) {
        return;
    }

    const dx7_bridge::SceneMode curMode = GetBridgeSceneMode();

    // 1. Crisp Mission-only tactical active-pause route & destination overlay strictly AFTER
    //    optional FXAA/capture and strictly BEFORE loot overlay and 2D GUI/HUD draws.
    if (!pauseOverlayExecutedThisScene_ &&
        curMode == dx7_bridge::SceneMode::Mission &&
        sceneCameraPriority_ > 0u &&
        backend->AreLootOverlayShadersReady()) {
        try {
            CopyBridgeSubmittedPauseOverlay(
                submittedPauseSegmentsScratch_,
                submittedPauseMarkersScratch_
            );
            if (!submittedPauseSegmentsScratch_.empty() || !submittedPauseMarkersScratch_.empty()) {
                projectedPauseSegmentsScratch_.clear();
                projectedPauseSegmentsScratch_.reserve(submittedPauseSegmentsScratch_.size());
                for (const BwDx7PauseSegment& s : submittedPauseSegmentsScratch_) {
                    float x0 = 0.0f, y0 = 0.0f, x1 = 0.0f, y1 = 0.0f;
                    if (ProjectPauseSegmentToScreen(
                            s.p0,
                            s.p1,
                            sceneCameraView_,
                            sceneCameraProj_,
                            sceneCameraViewport_,
                            x0,
                            y0,
                            x1,
                            y1)) {
                        projectedPauseSegmentsScratch_.push_back(
                            ProjectedPauseSegment{x0, y0, x1, y1, s.flags}
                        );
                    }
                }

                projectedPauseMarkersScratch_.clear();
                projectedPauseMarkersScratch_.reserve(submittedPauseMarkersScratch_.size());
                for (const BwDx7PauseMarker& m : submittedPauseMarkersScratch_) {
                    float sx = 0.0f;
                    float sy = 0.0f;
                    if (ProjectLootMarkerToScreen(
                            m.pos,
                            sceneCameraView_,
                            sceneCameraProj_,
                            sceneCameraViewport_,
                            sx,
                            sy)) {
                        projectedPauseMarkersScratch_.push_back(
                            ProjectedPauseMarker{sx, sy, m.kind, m.alpha}
                        );
                    }
                }

                if (!projectedPauseSegmentsScratch_.empty() || !projectedPauseMarkersScratch_.empty()) {
                    if (backend->ExecutePauseOverlayPass(
                            renderTarget_,
                            sceneCameraViewport_,
                            projectedPauseSegmentsScratch_.data(),
                            static_cast<uint32_t>(projectedPauseSegmentsScratch_.size()),
                            projectedPauseMarkersScratch_.data(),
                            static_cast<uint32_t>(projectedPauseMarkersScratch_.size()))) {
                        pauseOverlayExecutedThisScene_ = true;
                    }
                }
            }
        } catch (...) {
            // Best-effort overlay: never terminate or break frame rendering on allocation failure.
        }
    }

    // 2. Crisp Mission-only loot highlight overlay strictly AFTER optional FXAA/capture and
    //    tactical pause overlay, and strictly BEFORE 2D GUI/HUD draws (never in Bunker/Start/menus,
    //    never from plain EndScene).
    if (!lootOverlayExecutedThisScene_ &&
        curMode == dx7_bridge::SceneMode::Mission &&
        sceneCameraPriority_ > 0u &&
        backend->AreLootOverlayShadersReady()) {
        try {
            const std::vector<BwDx7LootMarker> submitted = CopyBridgeSubmittedLootMarkers();
            if (!submitted.empty()) {
                projectedLootScratch_.clear();
                projectedLootScratch_.reserve(submitted.size());
                for (const BwDx7LootMarker& m : submitted) {
                    float sx = 0.0f;
                    float sy = 0.0f;
                    if (ProjectLootMarkerToScreen(
                            m.pos,
                            sceneCameraView_,
                            sceneCameraProj_,
                            sceneCameraViewport_,
                            sx,
                            sy)) {
                        projectedLootScratch_.push_back(ProjectedLootMarker{sx, sy, m.kind});
                    }
                }
                if (!projectedLootScratch_.empty()) {
                    if (backend->ExecuteLootOverlayPass(
                            renderTarget_,
                            sceneCameraViewport_,
                            projectedLootScratch_.data(),
                            static_cast<uint32_t>(projectedLootScratch_.size()))) {
                        lootOverlayExecutedThisScene_ = true;
                    }
                }
            }
        } catch (...) {
            // Best-effort overlay: never terminate or break frame rendering on allocation failure.
        }
    }
}

void Dx7Direct3DDevice::ExecuteWorldEndPostPasses(
    D3D11Backend* backend,
    DeferredComReleaseList* deferredReleases
) noexcept {
    ExecuteWorldEndVfx(backend, deferredReleases);
    ExecuteWorldEndFxaa(backend);
    ExecuteWorldEndLootOverlay(backend);
}

void Dx7Direct3DDevice::ResetScenePostProcessState() noexcept {
    ssaoExecutedThisScene_ = false;
    grassExecutedThisScene_ = false;
    vfxPreparedThisScene_ = false;
    vfxExecutedThisScene_ = false;
    fxaaExecutedThisScene_ = false;
    hasLastWorldLighting_ = false;
    if (lastWorldDynLightsCb_) {
        *lastWorldDynLightsCb_ = DynamicLightsConstants{};
    }
    lootOverlayExecutedThisScene_ = false;
    pauseOverlayExecutedThisScene_ = false;
    worldPassHas3DDrawsInScene_ = false;
    hasSceneGeometryProj_ = false;
    sceneGeometryProjPriority_ = 0u;
    sceneGeometryProj_ = MakeIdentityD3DMatrix();
    sceneGeometryViewport_ = liveState_.viewport;
    sceneCameraPriority_ = 0u;
    sceneCameraView_ = MakeIdentityD3DMatrix();
    sceneCameraProj_ = MakeIdentityD3DMatrix();
    sceneCameraViewport_ = liveState_.viewport;
}

void Dx7Direct3DDevice::ClearRecordedFrame(DeferredComReleaseList* deferredReleases) noexcept {
    if (deferredReleases != nullptr) {
        deferredReleases->TakeRecordedDraws(recordedDraws_, recordedDrawsRecyclePool_);
    } else {
        for (RecordedDrawData& draw : recordedDraws_) {
            for (uint32_t s = 0u; s < kMaxTextureStages; ++s) {
                if (draw.snapTextures[s]) {
                    draw.snapTextures[s]->Release();
                    draw.snapTextures[s] = nullptr;
                }
            }
        }
        recordedDraws_.clear();
    }
    recordedClears_.clear();
    recordedCommands_.clear();
    recordedArena_.clear();
    rotorDiscSkipFlags_.clear();
    extractedRotors_.clear();
}

HRESULT Dx7Direct3DDevice::SubmitNormalizedDrawToBackend(
    D3D11Backend* backend,
    ID3D11RenderTargetView* rtv,
    ID3D11DepthStencilView* dsv,
    const FfpState& drawState,
    IDirectDrawSurface7* const drawTextures[kMaxTextureStages],
    DWORD fvf,
    D3D11_PRIMITIVE_TOPOLOGY topology,
    const NormalizedFfpVertex* vertices,
    uint32_t vertexCount,
    const uint16_t* indices,
    uint32_t indexCount,
    const CsmTerrainConstants* csmCb,
    float fogDensityOverride,
    uint32_t anisotropyOverride,
    bool markGpuAuthoritative,
    bool allowPbr,
    uint32_t modelTagHash,
    bool isTerrainDraw
) {
    // Resolve Stage 0 / Stage 1 SRVs strictly from snapshotted drawTextures (f6),
    // holding AddRef'd ComRef handles across DrawFfpPrimitives against concurrent Restore().
    ComRef<ID3D11ShaderResourceView> srvs[kMaxTextureStages];
    Dx7Surface* texSurf0 = nullptr;
    for (uint32_t s = 0u; s < kMaxTextureStages; ++s) {
        IDirectDrawSurface7* bound = drawTextures[s];
        if (!bound) {
            continue;
        }
        Dx7Surface* texSurf = Dx7Surface::FromInterface(bound);
        if (!texSurf || texSurf == renderTarget_ || IsDepthFormat(texSurf->GetPixelFormatEnum())) {
            continue;
        }
        if (s == 0u) {
            texSurf0 = texSurf;
        }
        srvs[s] = backend->AcquireSurfaceTextureSrv(texSurf, false);
    }

    ResolvedPbrMaterial pbrMat{};
    const ResolvedPbrMaterial* pbrMatPtr = nullptr;
    if (allowPbr &&
        !isTerrainDraw &&
        texSurf0 != nullptr &&
        !DescribeFvf(fvf).isTransformed &&
        drawState.stages[0].colorOp != kD3DTOP_DISABLE) {
        const bool isAdditive =
            (drawState.renderStates[kD3DRENDERSTATE_ALPHABLENDENABLE] != 0u) &&
            (drawState.renderStates[kD3DRENDERSTATE_DESTBLEND] == kD3DBLEND_ONE);
        if (!isAdditive) {
            const bool alphaTestActive = (drawState.renderStates[kD3DRENDERSTATE_ALPHATESTENABLE] != 0u);
            if (backend->ResolvePbrMaterialForSurface(texSurf0, modelTagHash, alphaTestActive, pbrMat)) {
                pbrMatPtr = &pbrMat;
            }
        }
    }

    const bool ok = backend->DrawFfpPrimitives(
        drawState,
        fvf,
        topology,
        vertices,
        vertexCount,
        indices,
        indexCount,
        rtv,
        dsv,
        srvs[0].Get(),
        srvs[1].Get(),
        anisotropyOverride,
        csmCb,
        fogDensityOverride,
        pbrMatPtr
    );
    if (!ok) {
        return backend->IsDeviceLost() ? kDDERR_SURFACELOST : kDDERR_GENERIC;
    }

    if (markGpuAuthoritative && renderTarget_ != nullptr) {
        renderTarget_->MarkGpuAuthoritative();
    }
    return kD3D_OK;
}

void Dx7Direct3DDevice::ExecuteRecordedGrassPass(
    D3D11Backend* backend,
    ID3D11RenderTargetView* targetRtv,
    ID3D11DepthStencilView* targetDsv,
    Dx7Surface* colorTargetSurface,
    const ReplayContext& bwReplayCtx,
    size_t cmdEndIndex
) noexcept {
    if (!backend || !targetRtv || !targetDsv || !colorTargetSurface) {
        return;
    }

    try {
        grassDrawsScratch_.clear();
        std::vector<ComRef<ID3D11ShaderResourceView>> tileSrvRefs;
        const RecordedDrawData* firstTerrainDraw = nullptr;
        const RecordedDrawData* firstFogDraw = nullptr;
        const RecordedDrawData* firstSunDraw = nullptr;

        const size_t limit = std::min(cmdEndIndex, recordedCommands_.size());
        for (size_t idx = 0u; idx < limit; ++idx) {
            const RecordedCommand& c = recordedCommands_[idx];
            if (c.kind != RecordedCmdKind::Draw) {
                continue;
            }
            const RecordedDrawData& draw = recordedDraws_[c.payloadIndex];
            if (!draw.isTerrainDraw || draw.isTransformed2D || draw.vertexCount < 3u || !draw.snapTextures[0]) {
                continue;
            }
            if (draw.topology != D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST &&
                draw.topology != D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP) {
                continue;
            }

            Dx7Surface* texSurf = Dx7Surface::FromInterface(draw.snapTextures[0]);
            if (!texSurf || texSurf == renderTarget_ || IsDepthFormat(texSurf->GetPixelFormatEnum())) {
                continue;
            }
            ComRef<ID3D11ShaderResourceView> tileSrv = backend->AcquireSurfaceTextureSrv(texSurf, false);
            if (!tileSrv) {
                continue;
            }
            ID3D11ShaderResourceView* tileSrvRaw = tileSrv.Get();
            tileSrvRefs.push_back(std::move(tileSrv));

            const auto* verts = reinterpret_cast<const NormalizedFfpVertex*>(
                recordedArena_.data() + draw.vertexOffset
            );
            const uint16_t* idxs = (draw.indexCount > 0u)
                ? reinterpret_cast<const uint16_t*>(recordedArena_.data() + draw.indexOffset)
                : nullptr;

            GrassTerrainDrawInput item{};
            item.vertices = verts;
            item.vertexCount = draw.vertexCount;
            item.indices = idxs;
            item.indexCount = draw.indexCount;
            item.topology = draw.topology;
            item.world = draw.state.world;
            item.texCoordIndex0 = draw.state.stages[0].texCoordIndex & 0x7u;
            item.hasNormal = DescribeFvf(draw.fvf).hasNormal;
            item.tileSrv = tileSrvRaw;
            grassDrawsScratch_.push_back(item);

            if (!firstTerrainDraw) {
                firstTerrainDraw = &draw;
            }
            if (!firstFogDraw && draw.state.renderStates[kD3DRENDERSTATE_FOGENABLE] != 0u) {
                firstFogDraw = &draw;
            }
            if (!firstSunDraw &&
                (draw.state.lightSetMask & 1u) != 0u &&
                (draw.state.lightEnabledMask & 1u) != 0u &&
                draw.state.lights[0].dltType == kD3DLIGHT_DIRECTIONAL) {
                firstSunDraw = &draw;
            }
        }

        if (grassDrawsScratch_.empty() || !firstTerrainDraw) {
            return;
        }

        GrassFrameInput input{};
        input.targetRtv = targetRtv;
        input.targetDsv = targetDsv;

        if (capturedCameraPriority_ > 0u) {
            input.view = capturedCameraView_;
            input.proj = capturedCameraProj_;
            input.viewport = capturedCameraViewport_;
        } else if (sceneCameraPriority_ > 0u) {
            input.view = sceneCameraView_;
            input.proj = sceneCameraProj_;
            input.viewport = sceneCameraViewport_;
        } else {
            input.view = firstTerrainDraw->state.view;
            input.proj = firstTerrainDraw->state.projection;
            input.viewport = firstTerrainDraw->state.viewport;
        }

        D3DMATRIX invView{};
        if (InvertD3DMatrix(input.view, invView) &&
            std::isfinite(invView.m[3][0]) &&
            std::isfinite(invView.m[3][1]) &&
            std::isfinite(invView.m[3][2])) {
            input.cameraWorldPos[0] = invView.m[3][0];
            input.cameraWorldPos[1] = invView.m[3][1];
            input.cameraWorldPos[2] = invView.m[3][2];
        } else if (bwReplayCtx.csmFrame != nullptr && bwReplayCtx.csmFrame->valid) {
            input.cameraWorldPos[0] = bwReplayCtx.csmFrame->cameraWorldPos[0];
            input.cameraWorldPos[1] = bwReplayCtx.csmFrame->cameraWorldPos[1];
            input.cameraWorldPos[2] = bwReplayCtx.csmFrame->cameraWorldPos[2];
        }

        // Extract directional sun & ambient light from terrain draw or live state.
        const FfpState* sunState = firstSunDraw ? &firstSunDraw->state : nullptr;
        if (!sunState &&
            (liveState_.lightSetMask & 1u) != 0u &&
            (liveState_.lightEnabledMask & 1u) != 0u &&
            liveState_.lights[0].dltType == kD3DLIGHT_DIRECTIONAL) {
            sunState = &liveState_;
        }
        if (sunState != nullptr) {
            const D3DLIGHT7& sun = sunState->lights[0];
            const float lenSq =
                sun.dvDirection.x * sun.dvDirection.x +
                sun.dvDirection.y * sun.dvDirection.y +
                sun.dvDirection.z * sun.dvDirection.z;
            if (std::isfinite(lenSq) && lenSq > 1.0e-8f) {
                const float invLen = 1.0f / std::sqrt(lenSq);
                input.sunDir[0] = sun.dvDirection.x * invLen;
                input.sunDir[1] = sun.dvDirection.y * invLen;
                input.sunDir[2] = sun.dvDirection.z * invLen;
            }
            float globalAmb[4]{};
            UnpackD3DColorRgba(sunState->renderStates[kD3DRENDERSTATE_AMBIENT], globalAmb);
            const float dr = std::isfinite(sun.dcvDiffuse.r) ? std::max(0.0f, sun.dcvDiffuse.r) : 0.0f;
            const float dg = std::isfinite(sun.dcvDiffuse.g) ? std::max(0.0f, sun.dcvDiffuse.g) : 0.0f;
            const float db = std::isfinite(sun.dcvDiffuse.b) ? std::max(0.0f, sun.dcvDiffuse.b) : 0.0f;
            const float ar = std::isfinite(sun.dcvAmbient.r) ? std::max(0.0f, globalAmb[0] + sun.dcvAmbient.r) : globalAmb[0];
            const float ag = std::isfinite(sun.dcvAmbient.g) ? std::max(0.0f, globalAmb[1] + sun.dcvAmbient.g) : globalAmb[1];
            const float ab = std::isfinite(sun.dcvAmbient.b) ? std::max(0.0f, globalAmb[2] + sun.dcvAmbient.b) : globalAmb[2];
            if ((dr + dg + db + ar + ag + ab) > 0.05f) {
                input.sunDiffuse[0] = dr;
                input.sunDiffuse[1] = dg;
                input.sunDiffuse[2] = db;
                input.sunAmbient[0] = ar;
                input.sunAmbient[1] = ag;
                input.sunAmbient[2] = ab;
            }
        } else if (hasCapturedSun_) {
            const float lenSq =
                capturedSunDir_.x * capturedSunDir_.x +
                capturedSunDir_.y * capturedSunDir_.y +
                capturedSunDir_.z * capturedSunDir_.z;
            if (std::isfinite(lenSq) && lenSq > 1.0e-8f) {
                const float invLen = 1.0f / std::sqrt(lenSq);
                input.sunDir[0] = capturedSunDir_.x * invLen;
                input.sunDir[1] = capturedSunDir_.y * invLen;
                input.sunDir[2] = capturedSunDir_.z * invLen;
            }
        }

        // Match terrain Adaptive EXP2 (or EXP/LINEAR) fog parameters.
        if (firstFogDraw != nullptr) {
            const FfpState& fs = firstFogDraw->state;
            const uint32_t tableMode = fs.renderStates[kD3DRENDERSTATE_FOGTABLEMODE];
            const uint32_t vtxMode = fs.renderStates[kD3DRENDERSTATE_FOGVERTEXMODE];
            const uint32_t fogMode = (tableMode != 0u) ? tableMode : vtxMode;
            if (fogMode != 0u) {
                float fogRgba[4]{};
                UnpackD3DColorRgba(fs.renderStates[kD3DRENDERSTATE_FOGCOLOR], fogRgba);
                input.fogEnable = true;
                input.rangeFog = (fs.renderStates[kD3DRENDERSTATE_RANGEFOGENABLE] != 0u);
                input.fogMode = fogMode;
                input.fogColor[0] = fogRgba[0];
                input.fogColor[1] = fogRgba[1];
                input.fogColor[2] = fogRgba[2];
                input.fogStart = DwordBitsToFloat(fs.renderStates[kD3DRENDERSTATE_FOGSTART]);
                input.fogEnd = DwordBitsToFloat(fs.renderStates[kD3DRENDERSTATE_FOGEND]);
                float density = DwordBitsToFloat(fs.renderStates[kD3DRENDERSTATE_FOGDENSITY]);
                const float adaptiveOverride = ComputeDrawAdaptiveFogDensityOverride(
                    fs,
                    hasCapturedSun_,
                    capturedSunDir_,
                    bwReplayCtx.isMissionFlush,
                    renderTarget_ == mainBackbuffer_,
                    /*isTransformed2D=*/false,
                    bwReplayCtx.graphicsCfg.adaptiveFog
                );
                if (adaptiveOverride >= 0.0f && std::isfinite(adaptiveOverride)) {
                    density = adaptiveOverride;
                }
                input.fogDensity = density;
            }
        }

        input.simTimeSec = GetBridgeSimTime();
        input.terrainCfg = bwReplayCtx.terrainCfg;
        input.csmActive = bwReplayCtx.csmActiveForReplay;
        input.csmFrame = bwReplayCtx.csmFrame;
        input.dynamicLightsActive = (bwReplayCtx.activeDynamicLightCount > 0u);

        grassBendersScratch_ = CopyBridgeSubmittedGrassBenders();
        input.submittedBenders = &grassBendersScratch_;
        input.terrainDraws = grassDrawsScratch_.data();
        input.terrainDrawCount = static_cast<uint32_t>(grassDrawsScratch_.size());

        if (backend->ExecuteGrassPass(input)) {
            grassExecutedThisScene_ = true;
            colorTargetSurface->MarkGpuAuthoritative();
        }
    } catch (...) {
        // Best-effort visual pass: never break frame rendering on allocation failure.
    }
}

HRESULT Dx7Direct3DDevice::ReplayRecordedRange(
    D3D11Backend* backend,
    ID3D11RenderTargetView* targetRtv,
    ID3D11DepthStencilView* targetDsv,
    uint32_t rtW,
    uint32_t rtH,
    Dx7Surface* colorTargetSurface,
    Dx7Surface* depthSurface,
    bool vanillaOverride,
    bool mutateSceneState,
    const ReplayContext* bwReplayCtx,
    ReplayMutationFlags* outMutations
) {
    if (!backend || !targetRtv) {
        return kDDERR_GENERIC;
    }
    if (vanillaOverride) {
        backend->ClearBlastMaskConstantsIfActive();
        backend->ClearRotorShadowConstantsIfActive();
    }

    HRESULT replayHr = kD3D_OK;
    bool instancedOpaqueFlushed = false;
    bool instancedFoliageFlushed = false;
    bool skinnedCharsFlushed = false;
    const bool skipSkinnedCharVanillaDraws =
        !vanillaOverride &&
        mutateSceneState &&
        bwReplayCtx != nullptr &&
        bwReplayCtx->isWorldFlush &&
        bwReplayCtx->graphicsCfg.hdContent &&
        colorTargetSurface != nullptr &&
        colorTargetSurface == mainBackbuffer_ &&
        backend->AreSkinnedCharShadersReady() &&
        backend->HasQueuedSkinnedChars();
    const bool skipVfxVanillaDraws =
        !vanillaOverride &&
        mutateSceneState &&
        bwReplayCtx != nullptr &&
        bwReplayCtx->isMissionFlush &&
        bwReplayCtx->graphicsCfg.hdContent &&
        bwReplayCtx->graphicsCfg.vfxOverhaul &&
        colorTargetSurface != nullptr &&
        colorTargetSurface == mainBackbuffer_ &&
        backend->IsVfxAssetsAvailable();

    auto flushSkinnedChars = [&]() noexcept {
        if (skinnedCharsFlushed ||
            vanillaOverride ||
            !mutateSceneState ||
            bwReplayCtx == nullptr ||
            !bwReplayCtx->isWorldFlush ||
            !bwReplayCtx->graphicsCfg.hdContent ||
            colorTargetSurface == nullptr ||
            colorTargetSurface != mainBackbuffer_ ||
            !backend->AreSkinnedCharShadersReady() ||
            !backend->HasQueuedSkinnedChars()) {
            return;
        }
        skinnedCharsFlushed = true;

        try {
            SkinnedCharMainFrameParams params{};
            params.targetRtv = targetRtv;
            params.targetDsv = targetDsv;

            if (capturedCameraPriority_ > 0u) {
                params.view = capturedCameraView_;
                params.proj = capturedCameraProj_;
                params.viewport = capturedCameraViewport_;
            } else if (sceneCameraPriority_ > 0u) {
                params.view = sceneCameraView_;
                params.proj = sceneCameraProj_;
                params.viewport = sceneCameraViewport_;
            } else {
                params.view = liveState_.view;
                params.proj = liveState_.projection;
                params.viewport = liveState_.viewport;
            }

            D3DMATRIX invView{};
            if (InvertD3DMatrix(params.view, invView) &&
                std::isfinite(invView.m[3][0]) &&
                std::isfinite(invView.m[3][1]) &&
                std::isfinite(invView.m[3][2])) {
                params.cameraWorldPos[0] = invView.m[3][0];
                params.cameraWorldPos[1] = invView.m[3][1];
                params.cameraWorldPos[2] = invView.m[3][2];
            } else if (bwReplayCtx->csmFrame != nullptr && bwReplayCtx->csmFrame->valid) {
                params.cameraWorldPos[0] = bwReplayCtx->csmFrame->cameraWorldPos[0];
                params.cameraWorldPos[1] = bwReplayCtx->csmFrame->cameraWorldPos[1];
                params.cameraWorldPos[2] = bwReplayCtx->csmFrame->cameraWorldPos[2];
            }

            const FfpState* firstSunState = nullptr;
            const FfpState* firstFogState = nullptr;
            for (const RecordedDrawData& rd : recordedDraws_) {
                if (rd.isTransformed2D) {
                    continue;
                }
                if (!firstSunState) {
                    for (uint32_t li = 0u; li < kMaxLights; ++li) {
                        const uint8_t bit = static_cast<uint8_t>(1u << li);
                        if ((rd.state.lightSetMask & bit) != 0u &&
                            (rd.state.lightEnabledMask & bit) != 0u &&
                            rd.state.lights[li].dltType == kD3DLIGHT_DIRECTIONAL) {
                            firstSunState = &rd.state;
                            break;
                        }
                    }
                }
                if (!firstFogState && rd.state.renderStates[kD3DRENDERSTATE_FOGENABLE] != 0u) {
                    firstFogState = &rd.state;
                }
                if (firstSunState && firstFogState) {
                    break;
                }
            }
            if (!firstSunState) {
                firstSunState = &liveState_;
            }

            InstancedMeshMainFrameParams lightFog{};
            PopulateInstancedMeshLightingAndFog(
                firstSunState,
                firstFogState,
                hasCapturedSun_,
                capturedSunDir_,
                bwReplayCtx->isMissionFlush,
                renderTarget_ == mainBackbuffer_,
                bwReplayCtx->graphicsCfg.adaptiveFog,
                lightFog
            );

            std::memcpy(params.sunDir, lightFog.sunDir, sizeof(params.sunDir));
            std::memcpy(params.sunDiffuse, lightFog.sunDiffuse, sizeof(params.sunDiffuse));
            params.hasDirSun = lightFog.hasDirSun;
            std::memcpy(params.sunAmbient, lightFog.sunAmbient, sizeof(params.sunAmbient));
            params.fogEnable = lightFog.fogEnable;
            params.rangeFog = lightFog.rangeFog;
            params.fogMode = lightFog.fogMode;
            std::memcpy(params.fogColor, lightFog.fogColor, sizeof(params.fogColor));
            params.fogStart = lightFog.fogStart;
            params.fogEnd = lightFog.fogEnd;
            params.fogDensity = lightFog.fogDensity;
            params.csmActive = bwReplayCtx->csmActiveForReplay;
            params.dynamicLightsActive = (bwReplayCtx->activeDynamicLightCount > 0u);

            if (backend->ExecuteSkinnedCharMainPass(
                    params,
                    bwReplayCtx->csmFrame,
                    &bwReplayCtx->terrainCfg)) {
                colorTargetSurface->MarkGpuAuthoritative();
                worldPassHas3DDrawsInScene_ = true;
                if (!hasSceneGeometryProj_) {
                    hasSceneGeometryProj_ = true;
                    sceneGeometryProjPriority_ = 2u;
                    sceneGeometryProj_ = params.proj;
                    sceneGeometryViewport_ = params.viewport;
                }
            }
        } catch (...) {
            // Best-effort visual pass: never break frame rendering on allocation failure.
        }
    };

    auto flushInstancedMeshes = [&](InstancedMeshSubmeshFilter filter) noexcept {
        const bool alreadyFlushed =
            (filter == InstancedMeshSubmeshFilter::OpaqueOnly && instancedOpaqueFlushed) ||
            (filter == InstancedMeshSubmeshFilter::FoliageOnly && instancedFoliageFlushed) ||
            (filter == InstancedMeshSubmeshFilter::All && instancedOpaqueFlushed && instancedFoliageFlushed);
        if (alreadyFlushed ||
            vanillaOverride ||
            !mutateSceneState ||
            bwReplayCtx == nullptr ||
            !bwReplayCtx->isWorldFlush ||
            !bwReplayCtx->graphicsCfg.hdContent ||
            colorTargetSurface == nullptr ||
            colorTargetSurface != mainBackbuffer_ ||
            !backend->AreInstancedMeshShadersReady() ||
            !backend->HasQueuedInstancedMeshes()) {
            return;
        }
        if (filter == InstancedMeshSubmeshFilter::OpaqueOnly) {
            instancedOpaqueFlushed = true;
        } else if (filter == InstancedMeshSubmeshFilter::FoliageOnly) {
            instancedFoliageFlushed = true;
        } else {
            instancedOpaqueFlushed = true;
            instancedFoliageFlushed = true;
        }
        if (!backend->HasQueuedInstancedSubmeshesForFilter(filter)) {
            return;
        }

        try {
            InstancedMeshMainFrameParams params{};
            params.targetRtv = targetRtv;
            params.targetDsv = targetDsv;
            params.submeshFilter = filter;

            if (capturedCameraPriority_ > 0u) {
                params.view = capturedCameraView_;
                params.proj = capturedCameraProj_;
                params.viewport = capturedCameraViewport_;
            } else if (sceneCameraPriority_ > 0u) {
                params.view = sceneCameraView_;
                params.proj = sceneCameraProj_;
                params.viewport = sceneCameraViewport_;
            } else {
                params.view = liveState_.view;
                params.proj = liveState_.projection;
                params.viewport = liveState_.viewport;
            }

            D3DMATRIX invView{};
            if (InvertD3DMatrix(params.view, invView) &&
                std::isfinite(invView.m[3][0]) &&
                std::isfinite(invView.m[3][1]) &&
                std::isfinite(invView.m[3][2])) {
                params.cameraWorldPos[0] = invView.m[3][0];
                params.cameraWorldPos[1] = invView.m[3][1];
                params.cameraWorldPos[2] = invView.m[3][2];
            } else if (bwReplayCtx->csmFrame != nullptr && bwReplayCtx->csmFrame->valid) {
                params.cameraWorldPos[0] = bwReplayCtx->csmFrame->cameraWorldPos[0];
                params.cameraWorldPos[1] = bwReplayCtx->csmFrame->cameraWorldPos[1];
                params.cameraWorldPos[2] = bwReplayCtx->csmFrame->cameraWorldPos[2];
            }

            const FfpState* firstSunState = nullptr;
            const FfpState* firstFogState = nullptr;
            for (const RecordedDrawData& rd : recordedDraws_) {
                if (rd.isTransformed2D) {
                    continue;
                }
                if (!firstSunState) {
                    for (uint32_t li = 0u; li < kMaxLights; ++li) {
                        const uint8_t bit = static_cast<uint8_t>(1u << li);
                        if ((rd.state.lightSetMask & bit) != 0u &&
                            (rd.state.lightEnabledMask & bit) != 0u &&
                            rd.state.lights[li].dltType == kD3DLIGHT_DIRECTIONAL) {
                            firstSunState = &rd.state;
                            break;
                        }
                    }
                }
                if (!firstFogState && rd.state.renderStates[kD3DRENDERSTATE_FOGENABLE] != 0u) {
                    firstFogState = &rd.state;
                }
                if (firstSunState && firstFogState) {
                    break;
                }
            }
            if (!firstSunState) {
                firstSunState = &liveState_;
            }

            PopulateInstancedMeshLightingAndFog(
                firstSunState,
                firstFogState,
                hasCapturedSun_,
                capturedSunDir_,
                bwReplayCtx->isMissionFlush,
                renderTarget_ == mainBackbuffer_,
                bwReplayCtx->graphicsCfg.adaptiveFog,
                params
            );

            params.simTimeSec = GetBridgeSimTime();
            params.windScale = bwReplayCtx->terrainCfg.grassWind;
            params.csmActive = bwReplayCtx->csmActiveForReplay;
            params.dynamicLightsActive = (bwReplayCtx->activeDynamicLightCount > 0u);
            grassBendersScratch_ = CopyBridgeSubmittedGrassBenders();
            params.submittedBenders = &grassBendersScratch_;
            params.interactiveBenders = bwReplayCtx->terrainCfg.grassInteractive;

            if (backend->ExecuteInstancedMeshMainPass(
                    params,
                    bwReplayCtx->csmFrame,
                    &bwReplayCtx->terrainCfg)) {
                colorTargetSurface->MarkGpuAuthoritative();
                worldPassHas3DDrawsInScene_ = true;
                if (!hasSceneGeometryProj_) {
                    hasSceneGeometryProj_ = true;
                    sceneGeometryProjPriority_ = 2u;
                    sceneGeometryProj_ = params.proj;
                    sceneGeometryViewport_ = params.viewport;
                }
            }
        } catch (...) {
            // Best-effort visual pass: never break frame rendering on allocation failure.
        }
    };

    for (size_t cmdIdx = 0u; cmdIdx < recordedCommands_.size(); ++cmdIdx) {
        const RecordedCommand& cmd = recordedCommands_[cmdIdx];
        if (cmd.kind == RecordedCmdKind::WorldGeometryEnd) {
            // Stage 7 GPU-instanced opaque meshes (Foliage=0 trunks/rocks) and Stage 8
            // GPU-skinned PBR combat characters: run strictly BEFORE SSAO so they write to
            // main color/depth buffers and receive contact-shadow SSAO, 32 dynamic lights,
            // CSM shadows, FoW, Adaptive Fog, and FXAA.
            flushInstancedMeshes(InstancedMeshSubmeshFilter::OpaqueOnly);
            flushSkinnedChars();

            // Explicit world-geometry boundary marker: run depth-based contact-shadow SSAO
            // once per scene right after opaque terrain/buildings/units/trunks and BEFORE
            // foliage canopies, 3D grass, particles, and HUD.
            // Skipped when vanillaOverride is true or when replaying non-destructively into scratch.
            if (!vanillaOverride &&
                mutateSceneState &&
                bwReplayCtx != nullptr &&
                bwReplayCtx->graphicsCfg.ssao &&
                bwReplayCtx->graphicsCfg.ssaoStrength > 0.0f &&
                !ssaoExecutedThisScene_ &&
                bwReplayCtx->isWorldFlush &&
                colorTargetSurface != nullptr &&
                colorTargetSurface == mainBackbuffer_ &&
                depthSurface != nullptr &&
                targetDsv != nullptr &&
                hasSceneGeometryProj_ &&
                backend->ArePostProcessShadersReady()) {
                if (backend->ExecuteSsaoPass(
                        colorTargetSurface,
                        depthSurface,
                        sceneGeometryProj_,
                        sceneGeometryViewport_,
                        bwReplayCtx->graphicsCfg.ssaoStrength)) {
                    ssaoExecutedThisScene_ = true;
                    if (outMutations) {
                        outMutations->ranSsao = true;
                    }
                }
            }

            // Stage 7 GPU-instanced foliage canopies (Foliage=1): run immediately AFTER SSAO
            // (outside the ssao guard so canopies render whether SSAO is enabled or disabled)
            // and strictly BEFORE Dx7GrassPass, particles, FXAA, overlays, and 2D HUD.
            // Eliminates depth-reconstructed flat card SSAO creases while writing main depth.
            flushInstancedMeshes(InstancedMeshSubmeshFilter::FoliageOnly);

            // Stage 5 procedural 3D GPU grass pass: runs immediately AFTER SSAO (and outside
            // the ssao guard so grass works with SSAO on or off), strictly BEFORE particles,
            // weather, LightFX, FXAA, overlays, and 2D HUD. Strictly skipped in vanillaOverride
            // (Pass A / F9 Vanilla preview), Bunker, Start, and RTT targets.
            if (!vanillaOverride &&
                mutateSceneState &&
                bwReplayCtx != nullptr &&
                bwReplayCtx->isMissionFlush &&
                bwReplayCtx->terrainCfg.grassQuality > 0u &&
                !grassExecutedThisScene_ &&
                colorTargetSurface != nullptr &&
                colorTargetSurface == mainBackbuffer_ &&
                targetRtv != nullptr &&
                targetDsv != nullptr &&
                backend->AreGrassShadersReady()) {
                ExecuteRecordedGrassPass(
                    backend,
                    targetRtv,
                    targetDsv,
                    colorTargetSurface,
                    *bwReplayCtx,
                    cmdIdx
                );
                if (grassExecutedThisScene_ && outMutations) {
                    outMutations->ranGrass = true;
                }
            }
            continue;
        }
        if (cmd.kind == RecordedCmdKind::Clear) {
            const RecordedClearData& clr = recordedClears_[cmd.payloadIndex];
            const RECT* rects = (clr.rectCount > 0u)
                ? reinterpret_cast<const RECT*>(recordedArena_.data() + clr.rectOffset)
                : nullptr;
            const bool ok = backend->ClearSurfaceRects(
                targetRtv,
                targetDsv,
                rtW,
                rtH,
                rects,
                clr.rectCount,
                clr.clearColor,
                clr.colorRgba,
                clr.clearDepth && (targetDsv != nullptr),
                clr.depthValue,
                clr.clearStencil && (targetDsv != nullptr),
                clr.stencilValue
            );
            if (!ok) {
                replayHr = backend->IsDeviceLost() ? kDDERR_SURFACELOST : kDDERR_GENERIC;
                break;
            }
            if (mutateSceneState && clr.clearColor && colorTargetSurface != nullptr) {
                colorTargetSurface->MarkGpuAuthoritative();
            }
        } else {
            if (!vanillaOverride &&
                bwReplayCtx != nullptr &&
                bwReplayCtx->graphicsCfg.hdContent &&
                backend->IsInstancedMeshDrawSkipped(cmd.payloadIndex)) {
                continue;
            }
            const RecordedDrawData& draw = recordedDraws_[cmd.payloadIndex];
            if (skipSkinnedCharVanillaDraws && draw.isSkinnedCharVanillaDraw) {
                continue;
            }
            if (skipVfxVanillaDraws && draw.isVfxVanillaDraw) {
                continue;
            }
            const auto* verts = reinterpret_cast<const NormalizedFfpVertex*>(
                recordedArena_.data() + draw.vertexOffset
            );
            const uint16_t* idxs = (draw.indexCount > 0u)
                ? reinterpret_cast<const uint16_t*>(recordedArena_.data() + draw.indexOffset)
                : nullptr;

            CsmTerrainConstants csmCb{};
            const CsmTerrainConstants* csmCbPtr = nullptr;
            float fogDensityOverride = -1.0f;
            uint32_t anisotropyOverride = 0u;

            if (vanillaOverride) {
                // Authentic retail vanilla look: zero forced AF (preserves retail mipmap filter
                // and LOD bias), zero CSM / terrain micro-detail / dynamic lights, authentic fog.
                anisotropyOverride = 1u;
                csmCbPtr = nullptr;
                fogDensityOverride = -1.0f;
            } else if (bwReplayCtx != nullptr) {
                const FvfLayout layout = DescribeFvf(draw.fvf);
                const bool receiverEligible =
                    bwReplayCtx->csmActiveForReplay &&
                    !draw.isTransformed2D &&
                    (draw.isTerrainDraw ||
                     (draw.state.renderStates[kD3DRENDERSTATE_ZENABLE] != kD3DZB_FALSE &&
                      draw.state.renderStates[kD3DRENDERSTATE_ZWRITEENABLE] != 0u &&
                      (draw.state.renderStates[kD3DRENDERSTATE_ALPHABLENDENABLE] == 0u ||
                       draw.state.renderStates[kD3DRENDERSTATE_ALPHATESTENABLE] != 0u)));

                // Exclude 2D HUD, additive glow/fire/explosion sprites, skybox, and unlit Z-write-off sprites.
                const bool isAdditiveSprite =
                    (draw.state.renderStates[kD3DRENDERSTATE_ALPHABLENDENABLE] != 0u) &&
                    (draw.state.renderStates[kD3DRENDERSTATE_DESTBLEND] == kD3DBLEND_ONE);
                const bool isUnlitNoZWriteSprite =
                    (draw.state.renderStates[kD3DRENDERSTATE_ZWRITEENABLE] == 0u) &&
                    (draw.state.renderStates[kD3DRENDERSTATE_LIGHTING] == 0u) &&
                    !draw.isTerrainDraw;
                const bool dynamicLightEligible =
                    (bwReplayCtx->activeDynamicLightCount > 0u) &&
                    !draw.isTransformed2D &&
                    !isAdditiveSprite &&
                    !isUnlitNoZWriteSprite;

                float fallbackCamPos[3]{};
                float fallbackSunDir[3]{};
                bool hasFallbackCam = false;
                bool hasFallbackSun = false;
                if (!bwReplayCtx->csmActiveForReplay && !draw.isTransformed2D) {
                    ExtractCameraAndSunFromState(
                        draw.state,
                        hasCapturedSun_,
                        capturedSunDir_,
                        fallbackCamPos,
                        hasFallbackCam,
                        fallbackSunDir,
                        hasFallbackSun
                    );
                }

                PopulateCsmTerrainConstants(
                    bwReplayCtx->csmActiveForReplay ? bwReplayCtx->csmFrame : nullptr,
                    receiverEligible,
                    draw.isTerrainDraw,
                    draw.isTransformed2D,
                    layout.hasNormal,
                    csmCb,
                    &bwReplayCtx->terrainCfg,
                    hasFallbackCam ? fallbackCamPos : nullptr,
                    hasFallbackSun ? fallbackSunDir : nullptr,
                    dynamicLightEligible
                );
                csmCbPtr = &csmCb;

                fogDensityOverride = ComputeDrawAdaptiveFogDensityOverride(
                    draw.state,
                    hasCapturedSun_,
                    capturedSunDir_,
                    bwReplayCtx->isMissionFlush,
                    renderTarget_ == mainBackbuffer_,
                    draw.isTransformed2D,
                    bwReplayCtx->graphicsCfg.adaptiveFog
                );
                if (outMutations) {
                    if (dynamicLightEligible) {
                        outMutations->drewDynamicLit = true;
                    }
                    if (fogDensityOverride >= 0.0f) {
                        outMutations->drewAdaptiveFog = true;
                    }
                }
            }
            if (outMutations && draw.isTerrainDraw) {
                outMutations->drewTerrain = true;
            }

            const bool allowPbrForDraw =
                !vanillaOverride &&
                bwReplayCtx != nullptr &&
                bwReplayCtx->graphicsCfg.hdContent &&
                !draw.isTransformed2D &&
                !draw.isTerrainDraw;

            replayHr = SubmitNormalizedDrawToBackend(
                backend,
                targetRtv,
                targetDsv,
                draw.state,
                draw.snapTextures,
                draw.fvf,
                draw.topology,
                verts,
                draw.vertexCount,
                idxs,
                draw.indexCount,
                csmCbPtr,
                fogDensityOverride,
                anisotropyOverride,
                /*markGpuAuthoritative=*/mutateSceneState,
                allowPbrForDraw,
                draw.modelTagHash,
                draw.isTerrainDraw
            );
            if (FAILED(replayHr)) {
                break;
            }
            if (mutateSceneState && !draw.isTransformed2D) {
                worldPassHas3DDrawsInScene_ = true;
                if (draw.state.renderStates[kD3DRENDERSTATE_ZENABLE] != kD3DZB_FALSE &&
                    draw.state.renderStates[kD3DRENDERSTATE_ZWRITEENABLE] != 0u) {
                    const uint32_t pri = draw.isTerrainDraw ? 3u : (draw.isCasterCandidate ? 2u : 1u);
                    if (!hasSceneGeometryProj_ || pri >= sceneGeometryProjPriority_) {
                        hasSceneGeometryProj_ = true;
                        sceneGeometryProjPriority_ = pri;
                        sceneGeometryProj_ = draw.state.projection;
                        sceneGeometryViewport_ = draw.state.viewport;
                    }
                }
            }
        }
    }

    if (SUCCEEDED(replayHr)) {
        if (!skinnedCharsFlushed) {
            flushSkinnedChars();
        }
        if (!instancedOpaqueFlushed && !instancedFoliageFlushed) {
            flushInstancedMeshes(InstancedMeshSubmeshFilter::All);
        } else {
            if (!instancedOpaqueFlushed) {
                flushInstancedMeshes(InstancedMeshSubmeshFilter::OpaqueOnly);
            }
            if (!instancedFoliageFlushed) {
                flushInstancedMeshes(InstancedMeshSubmeshFilter::FoliageOnly);
            }
        }
    }

    return replayHr;
}

HRESULT Dx7Direct3DDevice::FlushRecordedFrame(
    D3D11Backend* backend,
    bool isEndOfScene,
    bool vanillaOverride,
    bool isPreWorldRttFlush,
    DeferredComReleaseList* deferredReleases
) try {
    if (!backend || !renderTarget_) {
        ClearRecordedFrame(deferredReleases);
        SetBridgeCsmReady(false);
        return kDDERR_GENERIC;
    }
    if (backend->IsDeviceLost()) {
        ClearRecordedFrame(deferredReleases);
        SetBridgeCsmReady(false);
        return kDDERR_SURFACELOST;
    }

    ComRef<ID3D11RenderTargetView> rtv = backend->AcquireSurfaceRtv(renderTarget_);
    if (!rtv) {
        ClearRecordedFrame(deferredReleases);
        SetBridgeCsmReady(false);
        return backend->IsDeviceLost() ? kDDERR_SURFACELOST : kDDERR_GENERIC;
    }

    Dx7Surface* zbufRaw = nullptr;
    SurfaceReleaseGuard localZGuard(nullptr);
    ComRef<ID3D11DepthStencilView> dsv;
    if (ValidateAttachedZBuffer(renderTarget_, zbufRaw, nullptr, deferredReleases) && zbufRaw != nullptr) {
        if (deferredReleases != nullptr) {
            deferredReleases->Push(zbufRaw);
        } else {
            localZGuard.ptr = zbufRaw;
        }
        dsv = backend->AcquireSurfaceDsv(zbufRaw, /*shaderReadable=*/(renderTarget_ == mainBackbuffer_));
    }

    const uint32_t rtW = renderTarget_->GetWidth();
    const uint32_t rtH = renderTarget_->GetHeight();

    bool hasCasterOrTerrain = false;
    for (const RecordedDrawData& draw : recordedDraws_) {
        if (draw.isCasterCandidate || draw.isTerrainDraw) {
            hasCasterOrTerrain = true;
            break;
        }
    }

    // Pass 1: Compute 3-cascade light-space bounds and render shadow maps for recorded casters
    // (skipped completely when vanillaOverride is true).
    CsmFrameData csmFrame{};
    bool csmActiveForReplay = false;
    const ShadowsConfig shadowsCfg = backend->GetEffectiveShadowsConfig();
    const dx7_bridge::SceneMode curMode = GetBridgeSceneMode();
    const bool isMissionFlush =
        (curMode == dx7_bridge::SceneMode::Mission) ||
        (missionPassLatched_ && curMode == dx7_bridge::SceneMode::Unknown);
    const bool isWorldFlush =
        isMissionFlush ||
        (curMode == dx7_bridge::SceneMode::Bunker) ||
        (worldPassLatched_ && curMode == dx7_bridge::SceneMode::Unknown);
    const TerrainConfig terrainCfg = backend->GetEffectiveTerrainConfig();
    const GraphicsConfig graphicsCfg = backend->GetEffectiveGraphicsConfig();

    const bool hasQueuedSkinnedChars =
        !vanillaOverride &&
        graphicsCfg.hdContent &&
        isWorldFlush &&
        (renderTarget_ == mainBackbuffer_) &&
        backend->AreSkinnedCharShadersReady() &&
        backend->HasQueuedSkinnedChars();
    if (hasQueuedSkinnedChars) {
        hasCasterOrTerrain = true;
    }

    const bool canRunCsm =
        !vanillaOverride &&
        shadowsCfg.enabled &&
        backend->AreShadowShadersReady() &&
        isMissionFlush &&
        (renderTarget_ == mainBackbuffer_) &&
        hasCapturedSun_ &&
        (capturedCameraPriority_ > 0u) &&
        hasCasterOrTerrain;

    if (vanillaOverride && renderTarget_ == mainBackbuffer_) {
        SetBridgeCsmReady(false);
    }

    if (isMissionFlush && renderTarget_ == mainBackbuffer_) {
        backend->MaybeReloadGrassConfig();
    }

    // Stage 7 single pre-scan of recordedDraws_ before CSM Pass 1: match .glb mesh overrides
    // and Action=hide rules once per flush. Strictly bypassed on vanillaOverride (Pass A / F9),
    // HdContent=0, non-world scenes (SceneMode::Start), and off-screen RTT targets.
    const bool allowInstancedMeshes =
        !vanillaOverride &&
        graphicsCfg.hdContent &&
        isWorldFlush &&
        (renderTarget_ == mainBackbuffer_) &&
        backend->AreInstancedMeshShadersReady();
    bool instancedPreScanned = false;
    if (allowInstancedMeshes &&
        !recordedDraws_.empty() &&
        backend->HasInstancedMeshOverrides()) {
        backend->BeginInstancedMeshFrameBatches(recordedDraws_.size());
        instancedPreScanned = true;
        for (size_t di = 0u; di < recordedDraws_.size(); ++di) {
            const RecordedDrawData& draw = recordedDraws_[di];
            if (draw.isTransformed2D || draw.isTerrainDraw || draw.isSkinnedCharVanillaDraw || draw.modelTagHash == 0u) {
                continue;
            }
            std::string texKey;
            std::string biome;
            if (draw.snapTextures[0] != nullptr) {
                Dx7Surface* texSurf = Dx7Surface::FromInterface(draw.snapTextures[0]);
                if (texSurf && texSurf->HasTextureTag()) {
                    (void)texSurf->GetTextureTag(texKey, biome);
                }
            }
            const auto* verts = reinterpret_cast<const NormalizedFfpVertex*>(
                recordedArena_.data() + draw.vertexOffset
            );
            const float fowRgb[3] = {
                draw.state.material.diffuse.r,
                draw.state.material.diffuse.g,
                draw.state.material.diffuse.b,
            };
            bool shouldSkip = false;
            (void)backend->TryInterceptInstancedMeshDraw(
                di,
                draw.modelTagHash,
                texKey,
                biome,
                draw.state.world,
                fowRgb,
                draw.state.material.diffuse.a,
                verts,
                draw.vertexCount,
                shouldSkip
            );
        }
    } else {
        backend->ClearInstancedMeshFrameBatches();
    }

    const bool hasQueuedInstancedMeshes =
        instancedPreScanned && backend->HasQueuedInstancedMeshes();
    const float instCsmSimTimeSec = hasQueuedInstancedMeshes ? GetBridgeSimTime() : 0.0f;
    if (hasQueuedInstancedMeshes) {
        grassBendersScratch_ = CopyBridgeSubmittedGrassBenders();
    }

    // S2-ROTOR-SHADOW pre-scan before CSM Pass 1: recognize spinning helicopter main-rotor
    // blur disc quads (mainroto.tga / oh58_rotor.tga) so CSM Pass 1 skips their Effect 2
    // alpha-tested binary shadow cast while Pass 2 evaluates smooth analytic disc shadows.
    rotorDiscSkipFlags_.clear();
    extractedRotors_.clear();
    if (canRunCsm && !recordedDraws_.empty()) {
        rotorDiscSkipFlags_.assign(recordedDraws_.size(), 0u);
        std::string texKey;
        std::string biome;
        for (size_t di = 0u; di < recordedDraws_.size(); ++di) {
            const RecordedDrawData& draw = recordedDraws_[di];
            if (draw.isTransformed2D || draw.isTerrainDraw || draw.snapTextures[0] == nullptr) {
                continue;
            }
            Dx7Surface* texSurf = Dx7Surface::FromInterface(draw.snapTextures[0]);
            if (!texSurf || !texSurf->HasTextureTag()) {
                continue;
            }
            texKey.clear();
            biome.clear();
            if (!texSurf->GetTextureTag(texKey, biome) || !IsMainRotorDiscTextureKey(texKey)) {
                continue;
            }

            rotorDiscSkipFlags_[di] = 1u;

            if (draw.vertexCount >= 3u) {
                const auto* verts = reinterpret_cast<const NormalizedFfpVertex*>(
                    recordedArena_.data() + draw.vertexOffset
                );
                RotorShadowDisc disc{};
                if (ExtractRotorDiscFromDraw(
                        draw.state.world,
                        verts,
                        draw.vertexCount,
                        draw.state.material.diffuse.a,
                        disc)) {
                    extractedRotors_.push_back(disc);
                }
            }
        }
    }

    if (canRunCsm) {
        csmFrame = ComputeCsmCascades(
            capturedCameraView_,
            capturedCameraProj_,
            capturedSunDir_,
            shadowsCfg
        );

        if (csmFrame.valid) {
            bool shadowPassOk = true;
            for (uint32_t c = 0u; c < kCsmCascadeCount && shadowPassOk; ++c) {
                // Keep the entire cascade pass atomic on D3D11Backend::contextMutex_ so
                // concurrent swapchain presents cannot disturb shadow-pass OM/VS/PS bindings.
                auto ctxLock = backend->AcquireContextLock();
                if (!backend->BeginCsmCascadePass(c, csmFrame.resolution)) {
                    shadowPassOk = false;
                    break;
                }

                for (size_t di = 0u; di < recordedDraws_.size(); ++di) {
                    if (instancedPreScanned && backend->IsInstancedMeshDrawSkipped(di)) {
                        continue;
                    }
                    if (di < rotorDiscSkipFlags_.size() && rotorDiscSkipFlags_[di] != 0u) {
                        continue;
                    }
                    const RecordedDrawData& draw = recordedDraws_[di];
                    if (!draw.isCasterCandidate) {
                        continue;
                    }
                    if (hasQueuedSkinnedChars && draw.isSkinnedCharVanillaDraw) {
                        continue;
                    }
                    if (!vanillaOverride && isMissionFlush && graphicsCfg.hdContent &&
                        graphicsCfg.vfxOverhaul && backend->IsVfxAssetsAvailable() &&
                        draw.isVfxVanillaDraw) {
                        continue;
                    }
                    const auto* verts = reinterpret_cast<const NormalizedFfpVertex*>(
                        recordedArena_.data() + draw.vertexOffset
                    );
                    const uint16_t* idxs = (draw.indexCount > 0u)
                        ? reinterpret_cast<const uint16_t*>(recordedArena_.data() + draw.indexOffset)
                        : nullptr;

                    ComRef<ID3D11ShaderResourceView> casterTex0Ref;
                    ID3D11ShaderResourceView* casterTex0 = nullptr;
                    if (draw.state.renderStates[kD3DRENDERSTATE_ALPHATESTENABLE] != 0u &&
                        draw.snapTextures[0] != nullptr) {
                        Dx7Surface* texSurf = Dx7Surface::FromInterface(draw.snapTextures[0]);
                        if (texSurf && texSurf != renderTarget_ && !IsDepthFormat(texSurf->GetPixelFormatEnum())) {
                            ResolvedPbrMaterial casterPbr{};
                            if (!vanillaOverride &&
                                graphicsCfg.hdContent &&
                                backend->ResolvePbrMaterialForSurface(
                                    texSurf, draw.modelTagHash, /*alphaTestActive=*/true, casterPbr)) {
                                casterTex0 = casterPbr.albedoSrv;
                            } else {
                                casterTex0Ref = backend->AcquireSurfaceTextureSrv(texSurf, false);
                                casterTex0 = casterTex0Ref.Get();
                            }
                        }
                    }

                    if (!backend->DrawCsmCaster(
                            draw.state,
                            csmFrame.cascades[c].lightViewProj,
                            draw.topology,
                            verts,
                            draw.vertexCount,
                            idxs,
                            draw.indexCount,
                            casterTex0)) {
                        shadowPassOk = false;
                        break;
                    }
                }

                if (shadowPassOk && hasQueuedInstancedMeshes) {
                    if (!backend->ExecuteInstancedMeshCsmPass(
                            csmFrame.cascades[c].lightViewProj,
                            csmFrame.cameraWorldPos,
                            instCsmSimTimeSec,
                            terrainCfg.grassWind,
                            &grassBendersScratch_,
                            terrainCfg.grassInteractive)) {
                        shadowPassOk = false;
                    }
                }

                if (shadowPassOk && hasQueuedSkinnedChars) {
                    if (!backend->ExecuteSkinnedCharCsmPass(csmFrame.cascades[c].lightViewProj)) {
                        shadowPassOk = false;
                    }
                }

                backend->EndCsmCascadePass();
            }

            if (shadowPassOk) {
                csmActiveForReplay = true;
                csmRenderedThisScene_ = true;
                SetBridgeCsmReady(true);
            } else {
                csmFrame.valid = false;
                SetBridgeCsmReady(false);
            }
        }
    }

    // Pass 2: Prepare Stage 9 VFX simulation (once per Mission scene) and inject active VFX
    // dynamic lights into DynamicLightsCB (up to 32 lights) before replaying recorded commands.
    // Gate on (worldGeometryEndSeenInScene_ || worldEndSeenInScene_ || isEndOfScene) so early
    // mid-scene SetRenderTarget flushes (e.g. StockShadowRttGen after SkyBox2::RenderPass1 when
    // Shadows=0 or SkipStockShadowRtt=0) never prematurely latch vfxPreparedThisScene_ before
    // Y2KRenderList::Render and CDXAWeatherFX_Rain::Render submit VFX/weather.
    const bool allowVfxForFlush =
        !vanillaOverride &&
        isMissionFlush &&
        (worldGeometryEndSeenInScene_ || worldEndSeenInScene_ || isEndOfScene) &&
        graphicsCfg.hdContent &&
        graphicsCfg.vfxOverhaul &&
        (renderTarget_ == mainBackbuffer_) &&
        backend->IsVfxAssetsAvailable();
    vfxDynLightsScratch_.clear();
    if (allowVfxForFlush && !vfxPreparedThisScene_) {
        vfxPreparedThisScene_ = true;
        const std::vector<BwDx7VfxEvent> vfxEvents = CopyBridgeSubmittedVfxEvents();
        const std::vector<BwDx7VfxEmitter> vfxEmitters = CopyBridgeSubmittedVfxEmitters();
        BwDx7WeatherState submittedWeather{};
        const bool hasWeather =
            graphicsCfg.vfxWeather && CopyBridgeSubmittedWeather(submittedWeather);
        const float windStr = std::clamp(terrainCfg.grassWind * 0.35f, 0.0f, 1.5f);
        backend->PrepareVfxFrame(
            GetBridgeSimTime(),
            vfxEvents,
            vfxEmitters,
            vfxDynLightsScratch_,
            windStr,
            hasWeather ? &submittedWeather : nullptr
        );
    }

    DynamicLightsConstants dynLightsCb{};
    uint32_t activeDynamicLightCount = 0u;
    const bool allowDynamicLights =
        !vanillaOverride &&
        graphicsCfg.dynamicLights &&
        (graphicsCfg.dynamicLightIntensity > 0.0f) &&
        isWorldFlush &&
        (renderTarget_ == mainBackbuffer_);
    if (allowDynamicLights) {
        std::vector<BwDx7DynamicLight> submittedLights = CopyBridgeSubmittedLights();
        if (!vfxDynLightsScratch_.empty()) {
            submittedLights.insert(
                submittedLights.end(),
                vfxDynLightsScratch_.begin(),
                vfxDynLightsScratch_.end()
            );
        }
        if (!submittedLights.empty()) {
            float camFocus[3]{};
            bool hasCamFocus = false;
            D3DMATRIX invCamView{};
            const D3DMATRIX& refView = (capturedCameraPriority_ > 0u) ? capturedCameraView_ : liveState_.view;
            if (InvertD3DMatrix(refView, invCamView)) {
                if (std::isfinite(invCamView.m[3][0]) &&
                    std::isfinite(invCamView.m[3][1]) &&
                    std::isfinite(invCamView.m[3][2])) {
                    camFocus[0] = invCamView.m[3][0];
                    camFocus[1] = invCamView.m[3][1];
                    camFocus[2] = invCamView.m[3][2];
                    hasCamFocus = true;
                }
            }
            activeDynamicLightCount = SelectAndPopulateDynamicLights(
                submittedLights,
                hasCamFocus ? camFocus : nullptr,
                graphicsCfg.dynamicLightIntensity,
                true,
                dynLightsCb
            );
        }
    }
    (void)backend->UpdateDynamicLightsConstants(dynLightsCb);
    if (!vanillaOverride && isWorldFlush && renderTarget_ == mainBackbuffer_) {
        if (!lastWorldDynLightsCb_) {
            lastWorldDynLightsCb_ = std::make_unique<DynamicLightsConstants>();
        }
        *lastWorldDynLightsCb_ = dynLightsCb;
        const FfpState* firstSunState = nullptr;
        for (const RecordedDrawData& rd : recordedDraws_) {
            if (rd.isTransformed2D) continue;
            for (uint32_t li = 0u; li < kMaxLights; ++li) {
                const uint8_t bit = static_cast<uint8_t>(1u << li);
                if ((rd.state.lightSetMask & bit) != 0u &&
                    (rd.state.lightEnabledMask & bit) != 0u &&
                    rd.state.lights[li].dltType == kD3DLIGHT_DIRECTIONAL) {
                    firstSunState = &rd.state;
                    break;
                }
            }
            if (firstSunState) break;
        }
        if (!firstSunState) {
            firstSunState = &liveState_;
        }
        InstancedMeshMainFrameParams lightSample{};
        PopulateInstancedMeshLightingAndFog(
            firstSunState,
            nullptr,
            hasCapturedSun_,
            capturedSunDir_,
            isMissionFlush,
            true,
            graphicsCfg.adaptiveFog,
            lightSample
        );
        std::memcpy(lastWorldSunDir_, lightSample.sunDir, sizeof(lastWorldSunDir_));
        std::memcpy(lastWorldSunDiffuse_, lightSample.sunDiffuse, sizeof(lastWorldSunDiffuse_));
        std::memcpy(lastWorldSunAmbient_, lightSample.sunAmbient, sizeof(lastWorldSunAmbient_));
        hasLastWorldLighting_ = true;
    }

    // Stage 5.6: drain pending blast/fire ops and sync dirty sub-rect to GPU, then upload
    // BlastMaskCB strictly gated to Mission main-backbuffer non-vanilla renders.
    (void)backend->DrainAndSyncBlastMask();
    const bool allowBlast =
        isMissionFlush &&
        !vanillaOverride &&
        (renderTarget_ == mainBackbuffer_);
    BlastMaskConstants blastCb = MakeBlastMaskConstants(0.0f, 0.0f, 0.0f, 0u);
    if (allowBlast) {
        float mapW = 0.0f;
        float mapH = 0.0f;
        bool hasAnyBurn = false;
        const bool hasValidBounds = backend->QueryBlastMaskState(mapW, mapH, hasAnyBurn);
        uint32_t blastFlags = 0u;
        if (hasValidBounds && hasAnyBurn) {
            blastFlags |= kBlastFlagActive;
        }
        if (terrainCfg.grassBlastCutout) {
            blastFlags |= kBlastFlagGrassCutout;
        }
        if (terrainCfg.terrainScorchStrength > 0.001f) {
            blastFlags |= kBlastFlagTerrainScorch;
        }
        blastCb = MakeBlastMaskConstants(
            mapW,
            mapH,
            terrainCfg.terrainScorchStrength,
            blastFlags
        );
    }
    (void)backend->UpdateBlastMaskConstants(blastCb);

    if (csmActiveForReplay && !extractedRotors_.empty()) {
        RotorShadowConstants rotorCb{};
        (void)PopulateRotorShadowConstants(
            extractedRotors_.data(),
            static_cast<uint32_t>(extractedRotors_.size()),
            csmFrame.cameraWorldPos,
            rotorCb
        );
        (void)backend->UpdateRotorShadowConstants(rotorCb);
    } else {
        backend->ClearRotorShadowConstantsIfActive();
    }

    ReplayContext bwReplayCtx{};
    bwReplayCtx.csmFrame = csmActiveForReplay ? &csmFrame : nullptr;
    bwReplayCtx.csmActiveForReplay = csmActiveForReplay;
    bwReplayCtx.isMissionFlush = isMissionFlush;
    bwReplayCtx.isWorldFlush = isWorldFlush;
    bwReplayCtx.activeDynamicLightCount = activeDynamicLightCount;
    bwReplayCtx.terrainCfg = terrainCfg;
    bwReplayCtx.graphicsCfg = graphicsCfg;

    const D3D11SurfaceSyncStats beforeReplayStats = backend->GetStats();
    ReplayMutationFlags replayMutations{};

    const HRESULT replayHr = ReplayRecordedRange(
        backend,
        rtv.Get(),
        dsv.Get(),
        rtW,
        rtH,
        renderTarget_,
        zbufRaw,
        vanillaOverride,
        /*mutateSceneState=*/true,
        vanillaOverride ? nullptr : &bwReplayCtx,
        &replayMutations
    );

    const D3D11SurfaceSyncStats afterReplayStats = backend->GetStats();
    const bool pbrDrawsRan = afterReplayStats.pbrDrawsRendered > beforeReplayStats.pbrDrawsRendered;
    if (afterReplayStats.instancedMeshMainBatches > beforeReplayStats.instancedMeshMainBatches) {
        replayMutations.drewInstancedMeshes = true;
    }
    if (afterReplayStats.skinnedCharMainDraws > beforeReplayStats.skinnedCharMainDraws) {
        replayMutations.drewSkinnedChars = true;
    }

    // Track world-mutating flushes separately from pre-world StockShadowRttGen SetRenderTarget
    // flushes (Clear + SkyBox2::RenderPass1 before terrain/world geometry) so a pre-world
    // shadow RTT switch never disables F10/F11 dual-pass capture at WorldEnd when Shadows=0,
    // SkipStockShadowRtt=0, or on Frame 1 before csmReady latches.
    const bool flushMutatedWorld =
        !isPreWorldRttFlush ||
        isEndOfScene ||
        worldGeometryEndSeenInScene_ ||
        worldEndSeenInScene_ ||
        csmActiveForReplay ||
        vfxPreparedThisScene_ ||
        hasQueuedInstancedMeshes ||
        hasQueuedSkinnedChars ||
        pbrDrawsRan ||
        replayMutations.drewTerrain ||
        replayMutations.drewDynamicLit ||
        replayMutations.drewAdaptiveFog ||
        replayMutations.drewInstancedMeshes ||
        replayMutations.drewSkinnedChars ||
        replayMutations.ranSsao ||
        replayMutations.ranGrass;
    if (flushMutatedWorld) {
        hasWorldMutatingFlushThisScene_ = true;
    }

    // Defense-in-depth: clear DynamicLightsCB, BlastMaskCB, instanced-mesh frame batches,
    // and queued Stage 8 skinned characters after world flush so Pass A (vanillaOverride),
    // post-WorldEnd GUI/HUD, and subsequent RTT/Bunker/Start draws can never observe stale data.
    backend->ClearInstancedMeshFrameBatches();
    backend->ClearQueuedSkinnedChars();
    if (activeDynamicLightCount > 0u) {
        DynamicLightsConstants zeroDyn{};
        (void)backend->UpdateDynamicLightsConstants(zeroDyn);
    }
    backend->ClearBlastMaskConstantsIfActive();
    backend->ClearRotorShadowConstantsIfActive();

    if (!hasFlushedThisScene_) {
        lastFlushedWorldGeometryEndCmdIndex_ = worldGeometryEndCmdIndex_;
        lastFlushedWorldEndCmdIndex_ = worldEndCmdIndex_;
        lastFlushedDynamicLightCount_ = activeDynamicLightCount;
        hasFlushedThisScene_ = true;
    } else {
        if (worldGeometryEndCmdIndex_ != kInvalidRecordedCmdIndex) {
            lastFlushedWorldGeometryEndCmdIndex_ = worldGeometryEndCmdIndex_;
        }
        if (worldEndCmdIndex_ != kInvalidRecordedCmdIndex) {
            lastFlushedWorldEndCmdIndex_ = worldEndCmdIndex_;
        }
        if (activeDynamicLightCount > 0u) {
            lastFlushedDynamicLightCount_ = activeDynamicLightCount;
        }
    }
    worldGeometryEndCmdIndex_ = kInvalidRecordedCmdIndex;
    worldEndCmdIndex_ = kInvalidRecordedCmdIndex;

    ++recordedFrames_;
    ClearRecordedFrame(deferredReleases);
    capturedCameraPriority_ = 0u;

    if (isEndOfScene && renderTarget_ == mainBackbuffer_ && !csmRenderedThisScene_) {
        SetBridgeCsmReady(false);
    }
    return replayHr;
} catch (const std::exception& ex) {
    BW_LOG_ERROR("Dx7Direct3DDevice::FlushRecordedFrame caught C++ exception: %s", ex.what());
    if (backend) {
        backend->ClearInstancedMeshFrameBatches();
        backend->ClearQueuedSkinnedChars();
        DynamicLightsConstants zeroDyn{};
        (void)backend->UpdateDynamicLightsConstants(zeroDyn);
        backend->ClearBlastMaskConstantsIfActive();
        backend->ClearRotorShadowConstantsIfActive();
    }
    ClearRecordedFrame(deferredReleases);
    capturedCameraPriority_ = 0u;
    worldGeometryEndCmdIndex_ = kInvalidRecordedCmdIndex;
    worldEndCmdIndex_ = kInvalidRecordedCmdIndex;
    SetBridgeCsmReady(false);
    return kDDERR_GENERIC;
} catch (...) {
    BW_LOG_ERROR("Dx7Direct3DDevice::FlushRecordedFrame caught unknown C++ exception");
    if (backend) {
        backend->ClearInstancedMeshFrameBatches();
        backend->ClearQueuedSkinnedChars();
        DynamicLightsConstants zeroDyn{};
        (void)backend->UpdateDynamicLightsConstants(zeroDyn);
        backend->ClearBlastMaskConstantsIfActive();
        backend->ClearRotorShadowConstantsIfActive();
    }
    ClearRecordedFrame(deferredReleases);
    capturedCameraPriority_ = 0u;
    worldGeometryEndCmdIndex_ = kInvalidRecordedCmdIndex;
    worldEndCmdIndex_ = kInvalidRecordedCmdIndex;
    SetBridgeCsmReady(false);
    return kDDERR_GENERIC;
}

HRESULT Dx7Direct3DDevice::SubmitRawDraw(
    DeferredComReleaseList& deferredReleases,
    D3D11Backend::ScopedOperation& backendOp,
    const FfpState& drawState,
    IDirectDrawSurface7* const drawTextures[kMaxTextureStages],
    DWORD dptPrimitiveType,
    DWORD fvf,
    const void* rawVertices,
    DWORD vertexCount,
    const uint16_t* indices,
    DWORD indexCount,
    bool fromProcessVerticesLink
) {
    D3D11_PRIMITIVE_TOPOLOGY topology = D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST;
    uint32_t minCount = 0u;
    bool isTriangleFan = false;
    if (!MapPrimitiveTopology(dptPrimitiveType, topology, minCount, isTriangleFan)) {
        return kD3DERR_INVALIDPRIMITIVETYPE;
    }

    const FvfLayout layout = DescribeFvf(fvf);
    if (!layout.valid) {
        return kD3DERR_INVALIDVERTEXTYPE;
    }

    if (vertexCount == 0u) {
        return kD3D_OK;
    }
    if (!rawVertices) {
        return kDDERR_INVALIDPARAMS;
    }

    const bool isIndexed = (indices != nullptr);
    const uint32_t elemCount = isIndexed ? indexCount : vertexCount;
    if (elemCount < minCount) {
        return kD3D_OK;
    }

    if (!renderTarget_ || !ddraw_) {
        return kDDERR_GENERIC;
    }
    std::shared_ptr<D3D11Backend> acquired = ddraw_->AcquireD3D11Backend();
    if (!acquired) {
        return kDDERR_GENERIC;
    }
    backendOp = D3D11Backend::TryEnterOperation(std::move(acquired));
    if (!backendOp || backendOp->IsDeviceLost()) {
        return kDDERR_SURFACELOST;
    }
    D3D11Backend* backend = backendOp.Get();

    if (!NormalizeFfpVertices(fvf, rawVertices, vertexCount, drawState.viewport, normVertScratch_, 0.5f)) {
        return kD3DERR_INVALIDVERTEXTYPE;
    }

    const NormalizedFfpVertex* submitVerts = normVertScratch_.data();
    uint32_t submitVertCount = vertexCount;
    const uint16_t* submitIndices = indices;
    uint32_t submitIndexCount = indexCount;

    if (isTriangleFan) {
        if (isIndexed) {
            const uint32_t triCount = indexCount - 2u;
            fanIndexScratch_.resize(static_cast<size_t>(triCount) * 3u);
            const uint16_t anchor = indices[0];
            for (uint32_t i = 0u; i < triCount; ++i) {
                fanIndexScratch_[static_cast<size_t>(i) * 3u + 0u] = anchor;
                fanIndexScratch_[static_cast<size_t>(i) * 3u + 1u] = indices[i + 1u];
                fanIndexScratch_[static_cast<size_t>(i) * 3u + 2u] = indices[i + 2u];
            }
            submitIndices = fanIndexScratch_.data();
            submitIndexCount = static_cast<uint32_t>(fanIndexScratch_.size());
        } else if (vertexCount <= 65536u) {
            const uint32_t triCount = vertexCount - 2u;
            fanIndexScratch_.resize(static_cast<size_t>(triCount) * 3u);
            for (uint32_t i = 0u; i < triCount; ++i) {
                fanIndexScratch_[static_cast<size_t>(i) * 3u + 0u] = 0u;
                fanIndexScratch_[static_cast<size_t>(i) * 3u + 1u] = static_cast<uint16_t>(i + 1u);
                fanIndexScratch_[static_cast<size_t>(i) * 3u + 2u] = static_cast<uint16_t>(i + 2u);
            }
            submitIndices = fanIndexScratch_.data();
            submitIndexCount = static_cast<uint32_t>(fanIndexScratch_.size());
        } else {
            const uint32_t triCount = vertexCount - 2u;
            fanVertScratch_.resize(static_cast<size_t>(triCount) * 3u);
            for (uint32_t i = 0u; i < triCount; ++i) {
                fanVertScratch_[static_cast<size_t>(i) * 3u + 0u] = normVertScratch_[0];
                fanVertScratch_[static_cast<size_t>(i) * 3u + 1u] = normVertScratch_[i + 1u];
                fanVertScratch_[static_cast<size_t>(i) * 3u + 2u] = normVertScratch_[i + 2u];
            }
            submitVerts = fanVertScratch_.data();
            submitVertCount = static_cast<uint32_t>(fanVertScratch_.size());
            submitIndices = nullptr;
            submitIndexCount = 0u;
        }
    } else if (isIndexed) {
        submitIndexCount = TruncatePrimitiveCount(dptPrimitiveType, indexCount);
        if (submitIndexCount < minCount) {
            return kD3D_OK;
        }
    } else {
        submitVertCount = TruncatePrimitiveCount(dptPrimitiveType, vertexCount);
        if (submitVertCount < minCount) {
            return kD3D_OK;
        }
    }

    // Record Mission / Bunker main-backbuffer world draws into the reusable per-frame arena
    // so WorldEnd (or EndScene fallback) can run CSM and DynamicLights before 2D GUI draws.
    if (ShouldRecordCurrentPass(backend)) {
        const dx7_bridge::SceneMode recMode = GetBridgeSceneMode();
        if (recMode == dx7_bridge::SceneMode::Mission) {
            missionPassLatched_ = true;
            worldPassLatched_ = true;
        } else if (recMode == dx7_bridge::SceneMode::Bunker) {
            worldPassLatched_ = true;
        }
        const bool isTerrainDraw = ClassifyTerrainDraw(
            renderTarget_, mainBackbuffer_, layout, fvf, fromProcessVerticesLink
        );

        const bool isTriangleTopology =
            (topology == D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST ||
             topology == D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);

        const bool isCasterCandidate =
            !layout.isTransformed &&
            !isTerrainDraw &&
            isTriangleTopology &&
            (drawState.renderStates[kD3DRENDERSTATE_ZENABLE] != kD3DZB_FALSE) &&
            (drawState.renderStates[kD3DRENDERSTATE_ZWRITEENABLE] != 0u) &&
            ((drawState.renderStates[kD3DRENDERSTATE_ALPHABLENDENABLE] == 0u) ||
             (drawState.renderStates[kD3DRENDERSTATE_ALPHATESTENABLE] != 0u));

        if (!layout.isTransformed) {
            CaptureMainSceneCamera(drawState, isTerrainDraw, isCasterCandidate);
            if ((drawState.lightSetMask & 1u) != 0u &&
                (drawState.lightEnabledMask & 1u) != 0u &&
                drawState.lights[0].dltType == kD3DLIGHT_DIRECTIONAL) {
                const D3DVECTOR& d = drawState.lights[0].dvDirection;
                const float lenSq = d.x * d.x + d.y * d.y + d.z * d.z;
                if (std::isfinite(lenSq) && lenSq > 1.0e-8f) {
                    capturedSunDir_ = d;
                    hasCapturedSun_ = true;
                }
            }
        }

        const uint32_t vertBytes = submitVertCount * static_cast<uint32_t>(sizeof(NormalizedFfpVertex));
        const uint32_t vertOffset = AppendToRecordedArena(
            submitVerts,
            vertBytes,
            static_cast<uint32_t>(alignof(NormalizedFfpVertex))
        );

        uint32_t idxOffset = 0u;
        if (submitIndices != nullptr && submitIndexCount > 0u) {
            const uint32_t idxBytes = submitIndexCount * static_cast<uint32_t>(sizeof(uint16_t));
            idxOffset = AppendToRecordedArena(
                submitIndices,
                idxBytes,
                static_cast<uint32_t>(alignof(uint16_t))
            );
        }

        RecordedDrawData rec{};
        rec.state = drawState;
        for (uint32_t s = 0u; s < kMaxTextureStages; ++s) {
            rec.state.textures[s] = nullptr;
            rec.snapTextures[s] = drawTextures[s];
            if (rec.snapTextures[s]) {
                rec.snapTextures[s]->AddRef();
            }
        }
        rec.fvf = fvf;
        rec.topology = topology;
        rec.vertexOffset = vertOffset;
        rec.vertexCount = submitVertCount;
        rec.indexOffset = idxOffset;
        rec.indexCount = (submitIndices != nullptr) ? submitIndexCount : 0u;
        rec.modelTagHash = GetBridgeModelTag();
        rec.isSkinnedCharVanillaDraw = IsBridgeCharVanillaTagActive();
        rec.isVfxVanillaDraw = IsBridgeVfxVanillaTagActive();
        rec.isTerrainDraw = isTerrainDraw;
        rec.isCasterCandidate = isCasterCandidate;
        rec.isTransformed2D = layout.isTransformed;

        if (recordedDraws_.empty() && recordedDrawsRecyclePool_) {
            recordedDrawsRecyclePool_->TakeSpareIfLarger(recordedDraws_);
        }
        const uint32_t payloadIdx = static_cast<uint32_t>(recordedDraws_.size());
        recordedDraws_.push_back(rec);
        recordedCommands_.push_back(RecordedCommand{RecordedCmdKind::Draw, payloadIdx});
        ++recordedDrawCount_;
        return kD3D_OK;
    }

    // Immediate path: non-Mission scenes (Bunker, Start, Editor), Shadows=0, or RTT targets.
#ifdef BW_ENABLE_CAPTURE_AB
    const bool liveVanillaImmediate =
        (renderTarget_ == mainBackbuffer_) && IsLiveVanillaPreviewActive(backend);
    if (renderTarget_ == mainBackbuffer_ && !recordedCommands_.empty()) {
        const HRESULT flushHr = FlushRecordedFrame(
            backend,
            /*isEndOfScene=*/false,
            liveVanillaImmediate,
            /*isPreWorldRttFlush=*/false,
            &deferredReleases
        );
        if (FAILED(flushHr)) {
            return flushHr;
        }
    }
#else
    if (renderTarget_ == mainBackbuffer_ && !recordedCommands_.empty()) {
        const HRESULT flushHr = FlushRecordedFrame(
            backend,
            /*isEndOfScene=*/false,
            /*vanillaOverride=*/false,
            /*isPreWorldRttFlush=*/false,
            &deferredReleases
        );
        if (FAILED(flushHr)) {
            return flushHr;
        }
    }
#endif

    ComRef<ID3D11RenderTargetView> rtv = backend->AcquireSurfaceRtv(renderTarget_);
    if (!rtv) {
        return kDDERR_GENERIC;
    }

    Dx7Surface* zbufRaw = nullptr;
    ComRef<ID3D11DepthStencilView> dsv;
    if (ValidateAttachedZBuffer(renderTarget_, zbufRaw, nullptr, &deferredReleases) && zbufRaw != nullptr) {
        deferredReleases.Push(zbufRaw);
        dsv = backend->AcquireSurfaceDsv(zbufRaw, /*shaderReadable=*/(renderTarget_ == mainBackbuffer_));
    }

    const CsmTerrainConstants* immediateCsmCb = nullptr;
    CsmTerrainConstants localCsmCb{};
    bool immediateTerrainDraw = false;
#ifdef BW_ENABLE_CAPTURE_AB
    if (renderTarget_ == mainBackbuffer_ && !liveVanillaImmediate) {
#else
    if (renderTarget_ == mainBackbuffer_) {
#endif
        immediateTerrainDraw = ClassifyTerrainDraw(
            renderTarget_, mainBackbuffer_, layout, fvf, fromProcessVerticesLink
        );
        const TerrainConfig terrainCfg = backend->GetEffectiveTerrainConfig();
        float camPos[3]{};
        float sunDir[3]{};
        bool hasCamPos = false;
        bool hasSunDir = false;
        if (immediateTerrainDraw || !layout.isTransformed) {
            ExtractCameraAndSunFromState(
                drawState,
                hasCapturedSun_,
                capturedSunDir_,
                camPos,
                hasCamPos,
                sunDir,
                hasSunDir
            );
        }
        PopulateCsmTerrainConstants(
            nullptr,
            /*csmActiveForDraw=*/false,
            immediateTerrainDraw,
            layout.isTransformed,
            layout.hasNormal,
            localCsmCb,
            &terrainCfg,
            hasCamPos ? camPos : nullptr,
            hasSunDir ? sunDir : nullptr
        );
        immediateCsmCb = &localCsmCb;
    }

    const bool isMissionImmediate =
        (GetBridgeSceneMode() == dx7_bridge::SceneMode::Mission);
#ifdef BW_ENABLE_CAPTURE_AB
    const float fogDensityOverride = liveVanillaImmediate
        ? -1.0f
        : ComputeDrawAdaptiveFogDensityOverride(
              drawState,
              hasCapturedSun_,
              capturedSunDir_,
              isMissionImmediate,
              renderTarget_ == mainBackbuffer_,
              layout.isTransformed,
              backend->GetEffectiveGraphicsConfig().adaptiveFog
          );
    const uint32_t immediateAnisoOverride = liveVanillaImmediate ? 1u : 0u;
#else
    const float fogDensityOverride = ComputeDrawAdaptiveFogDensityOverride(
        drawState,
        hasCapturedSun_,
        capturedSunDir_,
        isMissionImmediate,
        renderTarget_ == mainBackbuffer_,
        layout.isTransformed,
        backend->GetEffectiveGraphicsConfig().adaptiveFog
    );
    const uint32_t immediateAnisoOverride = 0u;
#endif

#ifdef BW_ENABLE_CAPTURE_AB
    const bool allowPbrImmediate =
        (renderTarget_ == mainBackbuffer_) &&
        !liveVanillaImmediate &&
        backend->GetEffectiveGraphicsConfig().hdContent &&
        !layout.isTransformed &&
        !immediateTerrainDraw;
    const bool allowBlastImmediate =
        isMissionImmediate &&
        (renderTarget_ == mainBackbuffer_) &&
        !liveVanillaImmediate &&
        immediateTerrainDraw;
#else
    const bool allowPbrImmediate =
        (renderTarget_ == mainBackbuffer_) &&
        backend->GetEffectiveGraphicsConfig().hdContent &&
        !layout.isTransformed &&
        !immediateTerrainDraw;
    const bool allowBlastImmediate =
        isMissionImmediate &&
        (renderTarget_ == mainBackbuffer_) &&
        immediateTerrainDraw;
#endif

    if (allowBlastImmediate) {
        (void)backend->DrainAndSyncBlastMask();
        const TerrainConfig immTerrainCfg = backend->GetEffectiveTerrainConfig();
        float mapW = 0.0f;
        float mapH = 0.0f;
        bool hasAnyBurn = false;
        const bool hasValidBounds = backend->QueryBlastMaskState(mapW, mapH, hasAnyBurn);
        uint32_t blastFlags = 0u;
        if (hasValidBounds && hasAnyBurn) {
            blastFlags |= kBlastFlagActive;
        }
        if (immTerrainCfg.grassBlastCutout) {
            blastFlags |= kBlastFlagGrassCutout;
        }
        if (immTerrainCfg.terrainScorchStrength > 0.001f) {
            blastFlags |= kBlastFlagTerrainScorch;
        }
        (void)backend->UpdateBlastMaskConstants(
            MakeBlastMaskConstants(mapW, mapH, immTerrainCfg.terrainScorchStrength, blastFlags)
        );
    } else {
        backend->ClearBlastMaskConstantsIfActive();
    }
    backend->ClearRotorShadowConstantsIfActive();

    const uint32_t immModelTagHash = GetBridgeModelTag();
    if (allowPbrImmediate &&
        immModelTagHash != 0u &&
        GetBridgeSceneMode() != dx7_bridge::SceneMode::Start &&
        backend->AreInstancedMeshShadersReady()) {
        std::string immTexKey;
        std::string immBiome;
        if (drawTextures[0] != nullptr) {
            Dx7Surface* texSurf0 = Dx7Surface::FromInterface(drawTextures[0]);
            if (texSurf0 && texSurf0->HasTextureTag()) {
                (void)texSurf0->GetTextureTag(immTexKey, immBiome);
            }
        }

        const TerrainConfig immTerrainCfg = backend->GetEffectiveTerrainConfig();
        const GraphicsConfig immGfxCfg = backend->GetEffectiveGraphicsConfig();
        InstancedMeshMainFrameParams immParams{};
        immParams.targetRtv = rtv.Get();
        immParams.targetDsv = dsv.Get();
        immParams.viewport = drawState.viewport;
        immParams.view = drawState.view;
        immParams.proj = drawState.projection;
        D3DMATRIX invView{};
        if (InvertD3DMatrix(drawState.view, invView) &&
            std::isfinite(invView.m[3][0]) &&
            std::isfinite(invView.m[3][1]) &&
            std::isfinite(invView.m[3][2])) {
            immParams.cameraWorldPos[0] = invView.m[3][0];
            immParams.cameraWorldPos[1] = invView.m[3][1];
            immParams.cameraWorldPos[2] = invView.m[3][2];
        }
        PopulateInstancedMeshLightingAndFog(
            &drawState,
            (drawState.renderStates[kD3DRENDERSTATE_FOGENABLE] != 0u) ? &drawState : nullptr,
            hasCapturedSun_,
            capturedSunDir_,
            isMissionImmediate,
            renderTarget_ == mainBackbuffer_,
            immGfxCfg.adaptiveFog,
            immParams
        );
        immParams.simTimeSec = GetBridgeSimTime();
        immParams.windScale = immTerrainCfg.grassWind;
        immParams.csmActive = false;
        immParams.dynamicLightsActive = false;
        grassBendersScratch_ = CopyBridgeSubmittedGrassBenders();
        immParams.submittedBenders = &grassBendersScratch_;
        immParams.interactiveBenders = immTerrainCfg.grassInteractive;

        const float immFowRgb[3] = {
            drawState.material.diffuse.r,
            drawState.material.diffuse.g,
            drawState.material.diffuse.b,
        };
        bool immShouldSkip = false;
        if (backend->TryExecuteInstancedMeshImmediate(
                immParams,
                immModelTagHash,
                immTexKey,
                immBiome,
                drawState.world,
                immFowRgb,
                drawState.material.diffuse.a,
                submitVerts,
                submitVertCount,
                immShouldSkip) && immShouldSkip) {
            renderTarget_->MarkGpuAuthoritative();
            if (inScene_ && renderTarget_ == mainBackbuffer_ && !worldEndFlushedInScene_) {
                const dx7_bridge::SceneMode immMode = GetBridgeSceneMode();
                if (immMode == dx7_bridge::SceneMode::Mission) {
                    missionPassLatched_ = true;
                    worldPassLatched_ = true;
                } else if (immMode == dx7_bridge::SceneMode::Bunker) {
                    worldPassLatched_ = true;
                }
                CaptureMainSceneCamera(drawState, false, true);
                worldPassHas3DDrawsInScene_ = true;
                if (!hasSceneGeometryProj_) {
                    hasSceneGeometryProj_ = true;
                    sceneGeometryProjPriority_ = 2u;
                    sceneGeometryProj_ = drawState.projection;
                    sceneGeometryViewport_ = drawState.viewport;
                }
            }
            return kD3D_OK;
        }
    }

    const HRESULT drawHr = SubmitNormalizedDrawToBackend(
        backend,
        rtv.Get(),
        dsv.Get(),
        drawState,
        drawTextures,
        fvf,
        topology,
        submitVerts,
        submitVertCount,
        submitIndices,
        submitIndexCount,
        immediateCsmCb,
        fogDensityOverride,
        immediateAnisoOverride,
        /*markGpuAuthoritative=*/true,
        allowPbrImmediate,
        immModelTagHash,
        immediateTerrainDraw
    );
    if (allowBlastImmediate) {
        backend->ClearBlastMaskConstantsIfActive();
    }
    if (SUCCEEDED(drawHr) &&
        inScene_ &&
        renderTarget_ == mainBackbuffer_ &&
        !worldEndFlushedInScene_ &&
        !layout.isTransformed) {
        const dx7_bridge::SceneMode immMode = GetBridgeSceneMode();
        if (immMode == dx7_bridge::SceneMode::Mission) {
            missionPassLatched_ = true;
            worldPassLatched_ = true;
        } else if (immMode == dx7_bridge::SceneMode::Bunker) {
            worldPassLatched_ = true;
        }

        const bool isTriangleTopology =
            (topology == D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST ||
             topology == D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
        const bool isCasterCandidate =
            !immediateTerrainDraw &&
            isTriangleTopology &&
            (drawState.renderStates[kD3DRENDERSTATE_ZENABLE] != kD3DZB_FALSE) &&
            (drawState.renderStates[kD3DRENDERSTATE_ZWRITEENABLE] != 0u) &&
            ((drawState.renderStates[kD3DRENDERSTATE_ALPHABLENDENABLE] == 0u) ||
             (drawState.renderStates[kD3DRENDERSTATE_ALPHATESTENABLE] != 0u));

        CaptureMainSceneCamera(drawState, immediateTerrainDraw, isCasterCandidate);
        worldPassHas3DDrawsInScene_ = true;
        if (drawState.renderStates[kD3DRENDERSTATE_ZENABLE] != kD3DZB_FALSE &&
            drawState.renderStates[kD3DRENDERSTATE_ZWRITEENABLE] != 0u) {
            const uint32_t pri = immediateTerrainDraw ? 3u : (isCasterCandidate ? 2u : 1u);
            if (!hasSceneGeometryProj_ || pri >= sceneGeometryProjPriority_) {
                hasSceneGeometryProj_ = true;
                sceneGeometryProjPriority_ = pri;
                sceneGeometryProj_ = drawState.projection;
                sceneGeometryViewport_ = drawState.viewport;
            }
        }
    }
    return drawHr;
}

HRESULT Dx7Direct3DDevice::SubmitVertexBufferDraw(
    DeferredComReleaseList& deferredReleases,
    D3D11Backend::ScopedOperation& backendOp,
    DWORD dptPrimitiveType,
    IDirect3DVertexBuffer7* vertexBuffer,
    DWORD startVertex,
    DWORD numVertices,
    const uint16_t* indices,
    DWORD indexCount
) {
    if (!vertexBuffer) {
        return kDDERR_INVALIDPARAMS;
    }

    Dx7VertexBuffer* vb = Dx7VertexBuffer::FromInterface(vertexBuffer);
    if (!vb) {
        return kDDERR_INVALIDPARAMS;
    }

    const DWORD vbTotal = vb->GetNumVertices();
    if (startVertex > vbTotal || numVertices > (vbTotal - startVertex)) {
        return kDDERR_INVALIDPARAMS;
    }
    if (numVertices == 0u) {
        return kD3D_OK;
    }

    // Honor ProcessVerticesLink (Terrain 0x252 -> 0x2C4) by drawing directly from
    // world-space source vertices with captured matrices while preserving live textures & states.
    ProcessVerticesLink pvLink{};
    if (vb->AcquireProcessVerticesLink(pvLink)) {
        deferredReleases.Push(pvLink.srcVb);

        const bool destCovered =
            (startVertex >= pvLink.destStartIndex) &&
            (numVertices <= pvLink.vertexCount) &&
            ((startVertex - pvLink.destStartIndex) <= (pvLink.vertexCount - numVertices));

        if (destCovered && pvLink.srcVb != nullptr) {
            const DWORD srcOffset = pvLink.srcStartIndex + (startVertex - pvLink.destStartIndex);
            const DWORD srcTotal = pvLink.srcVb->GetNumVertices();
            const bool srcCovered =
                (srcOffset <= srcTotal) &&
                (numVertices <= (srcTotal - srcOffset));

            if (srcCovered) {
                uint64_t snapGen = 0u;
                if (pvLink.srcVb->CopyVerticesSnapshot(vbSnapScratch_, snapGen)) {
                    const uint32_t srcStride = pvLink.srcVb->GetStride();
                    const size_t byteOffset = static_cast<size_t>(srcOffset) * srcStride;
                    const size_t byteSize = static_cast<size_t>(numVertices) * srcStride;
                    if (byteOffset + byteSize <= vbSnapScratch_.size()) {
                        // Shallow POD copy of liveState_ (clear raw texture pointers so nothing
                        // mistakes this temporary copy for an owning COM container).
                        // Preserves live textures, texture stage states, blend, alpha-test, depth,
                        // and fog states set after ProcessVertices (e.g. via ApplyStateBlock).
                        FfpState drawState = liveState_;
                        for (uint32_t s = 0u; s < kMaxTextureStages; ++s) {
                            drawState.textures[s] = nullptr;
                        }
                        drawState.world = pvLink.world;
                        drawState.view = pvLink.view;
                        drawState.projection = pvLink.proj;
                        if ((pvLink.vertexOp & kD3DVOP_LIGHT) == 0u) {
                            drawState.renderStates[kD3DRENDERSTATE_LIGHTING] = FALSE;
                        } else if (pvLink.hasLightingSnapshot) {
                            drawState.renderStates[kD3DRENDERSTATE_LIGHTING] = pvLink.lightingEnable;
                            drawState.renderStates[kD3DRENDERSTATE_NORMALIZENORMALS] = pvLink.normalizeNormals;
                            drawState.renderStates[kD3DRENDERSTATE_COLORVERTEX] = pvLink.colorVertex;
                            drawState.renderStates[kD3DRENDERSTATE_DIFFUSEMATERIALSOURCE] = pvLink.diffuseMaterialSource;
                            drawState.renderStates[kD3DRENDERSTATE_AMBIENTMATERIALSOURCE] = pvLink.ambientMaterialSource;
                            drawState.renderStates[kD3DRENDERSTATE_EMISSIVEMATERIALSOURCE] = pvLink.emissiveMaterialSource;
                            drawState.renderStates[kD3DRENDERSTATE_SPECULARMATERIALSOURCE] = pvLink.specularMaterialSource;
                            drawState.renderStates[kD3DRENDERSTATE_AMBIENT] = pvLink.ambient;
                            drawState.material = pvLink.material;
                            drawState.lightSetMask = pvLink.lightSetMask;
                            drawState.lightEnabledMask = pvLink.lightEnabledMask;
                            std::memcpy(drawState.lights, pvLink.lights, sizeof(drawState.lights));
                        }

                        const bool isTerrainPvLink =
                            (pvLink.srcVb->GetFvf() == kTerrainFvf0x252) &&
                            (vb->GetFvf() == kTerrainDestFvf0x2C4);

                        ++processVerticesDraws_;
                        IDirectDrawSurface7* const drawTextures[kMaxTextureStages] = {
                            liveState_.textures[0],
                            liveState_.textures[1],
                        };
                        return SubmitRawDraw(
                            deferredReleases,
                            backendOp,
                            drawState,
                            drawTextures,
                            dptPrimitiveType,
                            pvLink.srcVb->GetFvf(),
                            vbSnapScratch_.data() + byteOffset,
                            numVertices,
                            indices,
                            indexCount,
                            /*fromProcessVerticesLink=*/isTerrainPvLink
                        );
                    }
                }
            }
        }
    }

    // Standard VB path: draw directly from the vertex buffer's own vertices.
    uint64_t snapGen = 0u;
    if (!vb->CopyVerticesSnapshot(vbSnapScratch_, snapGen)) {
        return kDDERR_GENERIC;
    }

    const uint32_t stride = vb->GetStride();
    const size_t byteOffset = static_cast<size_t>(startVertex) * stride;
    const size_t byteSize = static_cast<size_t>(numVertices) * stride;
    if (byteOffset + byteSize > vbSnapScratch_.size()) {
        return kDDERR_INVALIDPARAMS;
    }

    IDirectDrawSurface7* const drawTextures[kMaxTextureStages] = {
        liveState_.textures[0],
        liveState_.textures[1],
    };
    return SubmitRawDraw(
        deferredReleases,
        backendOp,
        liveState_,
        drawTextures,
        dptPrimitiveType,
        vb->GetFvf(),
        vbSnapScratch_.data() + byteOffset,
        numVertices,
        indices,
        indexCount,
        /*fromProcessVerticesLink=*/false
    );
}

HRESULT STDMETHODCALLTYPE Dx7Direct3DDevice::DrawPrimitive(
    DWORD dptPrimitiveType,
    DWORD dwVertexTypeDesc,
    LPVOID lpvVertices,
    DWORD dwVertexCount,
    DWORD /*dwFlags*/
) {
    if (dwVertexCount > 0u && !lpvVertices) {
        return kDDERR_INVALIDPARAMS;
    }
    const DWORD curTid = GetCurrentThreadId();
    DeferredComReleaseList deferredReleases;
    D3D11Backend::ScopedOperation backendOp;
    std::unique_lock<std::mutex> devLock(deviceMutex_);
    WaitForDeviceTurnLocked(devLock, curTid);
    IDirectDrawSurface7* const drawTextures[kMaxTextureStages] = {
        liveState_.textures[0],
        liveState_.textures[1],
    };
    return SubmitRawDraw(
        deferredReleases,
        backendOp,
        liveState_,
        drawTextures,
        dptPrimitiveType,
        dwVertexTypeDesc,
        lpvVertices,
        dwVertexCount,
        nullptr,
        0u,
        /*fromProcessVerticesLink=*/false
    );
}

HRESULT STDMETHODCALLTYPE Dx7Direct3DDevice::DrawIndexedPrimitive(
    DWORD d3dptPrimitiveType,
    DWORD dwVertexTypeDesc,
    LPVOID lpvVertices,
    DWORD dwVertexCount,
    LPWORD lpwIndices,
    DWORD dwIndexCount,
    DWORD /*dwFlags*/
) {
    if (dwVertexCount == 0u || dwIndexCount == 0u) {
        D3D11_PRIMITIVE_TOPOLOGY dummyTopo{};
        uint32_t dummyMin = 0u;
        bool dummyFan = false;
        if (!MapPrimitiveTopology(d3dptPrimitiveType, dummyTopo, dummyMin, dummyFan)) {
            return kD3DERR_INVALIDPRIMITIVETYPE;
        }
        if (!DescribeFvf(dwVertexTypeDesc).valid) {
            return kD3DERR_INVALIDVERTEXTYPE;
        }
        return kD3D_OK;
    }
    if (!lpvVertices || !lpwIndices) {
        return kDDERR_INVALIDPARAMS;
    }
    const DWORD curTid = GetCurrentThreadId();
    DeferredComReleaseList deferredReleases;
    D3D11Backend::ScopedOperation backendOp;
    std::unique_lock<std::mutex> devLock(deviceMutex_);
    WaitForDeviceTurnLocked(devLock, curTid);
    IDirectDrawSurface7* const drawTextures[kMaxTextureStages] = {
        liveState_.textures[0],
        liveState_.textures[1],
    };
    return SubmitRawDraw(
        deferredReleases,
        backendOp,
        liveState_,
        drawTextures,
        d3dptPrimitiveType,
        dwVertexTypeDesc,
        lpvVertices,
        dwVertexCount,
        lpwIndices,
        dwIndexCount,
        /*fromProcessVerticesLink=*/false
    );
}

HRESULT STDMETHODCALLTYPE Dx7Direct3DDevice::DrawPrimitiveVB(
    DWORD d3dptPrimitiveType,
    IDirect3DVertexBuffer7* lpd3dVertexBuffer,
    DWORD dwStartVertex,
    DWORD dwNumVertices,
    DWORD /*dwFlags*/
) {
    const DWORD curTid = GetCurrentThreadId();
    DeferredComReleaseList deferredReleases;
    D3D11Backend::ScopedOperation backendOp;
    std::unique_lock<std::mutex> devLock(deviceMutex_);
    WaitForDeviceTurnLocked(devLock, curTid);
    return SubmitVertexBufferDraw(
        deferredReleases,
        backendOp,
        d3dptPrimitiveType,
        lpd3dVertexBuffer,
        dwStartVertex,
        dwNumVertices,
        nullptr,
        0u
    );
}

HRESULT STDMETHODCALLTYPE Dx7Direct3DDevice::DrawIndexedPrimitiveVB(
    DWORD d3dptPrimitiveType,
    IDirect3DVertexBuffer7* lpd3dVertexBuffer,
    DWORD dwStartVertex,
    DWORD dwNumVertices,
    LPWORD lpwIndices,
    DWORD dwIndexCount,
    DWORD /*dwFlags*/
) {
    if (!lpd3dVertexBuffer) {
        return kDDERR_INVALIDPARAMS;
    }
    if (dwIndexCount == 0u) {
        D3D11_PRIMITIVE_TOPOLOGY dummyTopo{};
        uint32_t dummyMin = 0u;
        bool dummyFan = false;
        if (!MapPrimitiveTopology(d3dptPrimitiveType, dummyTopo, dummyMin, dummyFan)) {
            return kD3DERR_INVALIDPRIMITIVETYPE;
        }
        return kD3D_OK;
    }
    if (!lpwIndices) {
        return kDDERR_INVALIDPARAMS;
    }
    const DWORD curTid = GetCurrentThreadId();
    DeferredComReleaseList deferredReleases;
    D3D11Backend::ScopedOperation backendOp;
    std::unique_lock<std::mutex> devLock(deviceMutex_);
    WaitForDeviceTurnLocked(devLock, curTid);
    return SubmitVertexBufferDraw(
        deferredReleases,
        backendOp,
        d3dptPrimitiveType,
        lpd3dVertexBuffer,
        dwStartVertex,
        dwNumVertices,
        lpwIndices,
        dwIndexCount
    );
}

// ---------------------------------------------------------------------------
// Remaining IDirect3DDevice7 Methods (Clip Status/Planes, Load, Unused Strided)
// ---------------------------------------------------------------------------

HRESULT STDMETHODCALLTYPE Dx7Direct3DDevice::SetClipStatus(D3DCLIPSTATUS* lpD3DClipStatus) {
    if (!lpD3DClipStatus) {
        return kDDERR_INVALIDPARAMS;
    }
    const DWORD curTid = GetCurrentThreadId();
    std::unique_lock<std::mutex> devLock(deviceMutex_);
    WaitForDeviceTurnLocked(devLock, curTid);
    clipStatus_ = *lpD3DClipStatus;
    return kD3D_OK;
}

HRESULT STDMETHODCALLTYPE Dx7Direct3DDevice::GetClipStatus(D3DCLIPSTATUS* lpD3DClipStatus) {
    if (!lpD3DClipStatus) {
        return kDDERR_INVALIDPARAMS;
    }
    const DWORD curTid = GetCurrentThreadId();
    std::unique_lock<std::mutex> devLock(deviceMutex_);
    WaitForDeviceTurnLocked(devLock, curTid);
    *lpD3DClipStatus = clipStatus_;
    return kD3D_OK;
}

HRESULT STDMETHODCALLTYPE Dx7Direct3DDevice::DrawPrimitiveStrided(
    DWORD,
    DWORD,
    D3DDRAWPRIMITIVESTRIDEDDATA*,
    DWORD,
    DWORD
) {
    return kDDERR_UNSUPPORTED;
}

HRESULT STDMETHODCALLTYPE Dx7Direct3DDevice::DrawIndexedPrimitiveStrided(
    DWORD,
    DWORD,
    D3DDRAWPRIMITIVESTRIDEDDATA*,
    DWORD,
    LPWORD,
    DWORD,
    DWORD
) {
    return kDDERR_UNSUPPORTED;
}

HRESULT STDMETHODCALLTYPE Dx7Direct3DDevice::ComputeSphereVisibility(
    D3DVECTOR* lpCenters,
    float* lpRadii,
    DWORD dwNumSpheres,
    DWORD /*dwFlags*/,
    LPDWORD lpdwReturnValues
) {
    if (!lpCenters || !lpRadii || !lpdwReturnValues) {
        return kDDERR_INVALIDPARAMS;
    }
    for (DWORD i = 0u; i < dwNumSpheres; ++i) {
        lpdwReturnValues[i] = 0u;
    }
    return kD3D_OK;
}

HRESULT STDMETHODCALLTYPE Dx7Direct3DDevice::Load(
    IDirectDrawSurface7* lpDestTex,
    LPPOINT lpDestPoint,
    IDirectDrawSurface7* lpSrcTex,
    LPRECT lprcSrcRect,
    DWORD /*dwFlags*/
) {
    if (!lpDestTex || !lpSrcTex) {
        return kDDERR_INVALIDPARAMS;
    }
    Dx7Surface* dstSurf = Dx7Surface::FromInterface(lpDestTex);
    Dx7Surface* srcSurf = Dx7Surface::FromInterface(lpSrcTex);
    if (!dstSurf || !srcSurf) {
        return kDDERR_INVALIDPARAMS;
    }

    RECT srcRc = lprcSrcRect
        ? *lprcSrcRect
        : RECT{0, 0, static_cast<LONG>(srcSurf->GetWidth()), static_cast<LONG>(srcSurf->GetHeight())};
    const LONG w = srcRc.right - srcRc.left;
    const LONG h = srcRc.bottom - srcRc.top;
    if (w <= 0 || h <= 0) {
        return kDDERR_INVALIDRECT;
    }

    const LONG dstX = lpDestPoint ? lpDestPoint->x : 0;
    const LONG dstY = lpDestPoint ? lpDestPoint->y : 0;
    RECT dstRc{dstX, dstY, dstX + w, dstY + h};
    return lpDestTex->Blt(&dstRc, lpSrcTex, &srcRc, kDDBLT_WAIT, nullptr);
}

HRESULT STDMETHODCALLTYPE Dx7Direct3DDevice::SetClipPlane(DWORD dwIndex, float* pPlaneEquation) {
    if (!pPlaneEquation || dwIndex >= 6u) {
        return kDDERR_INVALIDPARAMS;
    }
    const DWORD curTid = GetCurrentThreadId();
    std::unique_lock<std::mutex> devLock(deviceMutex_);
    WaitForDeviceTurnLocked(devLock, curTid);
    std::memcpy(clipPlanes_[dwIndex], pPlaneEquation, sizeof(float) * 4u);
    return kD3D_OK;
}

HRESULT STDMETHODCALLTYPE Dx7Direct3DDevice::GetClipPlane(DWORD dwIndex, float* pPlaneEquation) {
    if (!pPlaneEquation || dwIndex >= 6u) {
        return kDDERR_INVALIDPARAMS;
    }
    const DWORD curTid = GetCurrentThreadId();
    std::unique_lock<std::mutex> devLock(deviceMutex_);
    WaitForDeviceTurnLocked(devLock, curTid);
    std::memcpy(pPlaneEquation, clipPlanes_[dwIndex], sizeof(float) * 4u);
    return kD3D_OK;
}

HRESULT STDMETHODCALLTYPE Dx7Direct3DDevice::GetInfo(DWORD, LPVOID, DWORD) {
    return S_FALSE;
}

} // namespace bw::dx7
