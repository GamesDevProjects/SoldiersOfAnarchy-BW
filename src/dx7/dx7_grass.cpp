#include "dx7/dx7_grass.h"

#include "common/bw_logger.h"

#include <d3dcompiler.h>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace bw::dx7 {

namespace {

template <typename T>
void SafeReleaseGrass(T*& ptr) noexcept {
    if (ptr) {
        ptr->Release();
        ptr = nullptr;
    }
}

bool CompileGrassShaderBlob(
    const char* entryPoint,
    const char* profile,
    const D3D_SHADER_MACRO* defines,
    ID3DBlob** outBlob
) {
    if (!outBlob || !entryPoint || !profile) {
        return false;
    }
    *outBlob = nullptr;

    ID3DBlob* codeBlob = nullptr;
    ID3DBlob* errBlob = nullptr;
    const UINT flags = D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_OPTIMIZATION_LEVEL3;

    const HRESULT hr = D3DCompile(
        kFfpHlslSource,
        std::strlen(kFfpHlslSource),
        "bw_dx7_grass.hlsl",
        defines,
        nullptr,
        entryPoint,
        profile,
        flags,
        0u,
        &codeBlob,
        &errBlob
    );

    if (FAILED(hr) || !codeBlob) {
        if (errBlob && errBlob->GetBufferPointer()) {
            BW_LOG_ERROR(
                "D3DCompile(bw_dx7_grass.hlsl:%s, %s) failed (hr=0x%08X): %s",
                entryPoint,
                profile,
                static_cast<unsigned>(hr),
                static_cast<const char*>(errBlob->GetBufferPointer())
            );
        } else {
            BW_LOG_ERROR(
                "D3DCompile(bw_dx7_grass.hlsl:%s, %s) failed (hr=0x%08X)",
                entryPoint,
                profile,
                static_cast<unsigned>(hr)
            );
        }
        SafeReleaseGrass(errBlob);
        SafeReleaseGrass(codeBlob);
        return false;
    }

    SafeReleaseGrass(errBlob);
    *outBlob = codeBlob;
    return true;
}

inline void TransformPointRowVec(const float p[3], const D3DMATRIX& m, float out[3]) noexcept {
    out[0] = p[0] * m.m[0][0] + p[1] * m.m[1][0] + p[2] * m.m[2][0] + m.m[3][0];
    out[1] = p[0] * m.m[0][1] + p[1] * m.m[1][1] + p[2] * m.m[2][1] + m.m[3][1];
    out[2] = p[0] * m.m[0][2] + p[1] * m.m[1][2] + p[2] * m.m[2][2] + m.m[3][2];
}

inline void TransformNormalRowVec(const float n[3], const D3DMATRIX& invT, bool hasNormal, float out[3]) noexcept {
    if (!hasNormal) {
        out[0] = 0.0f;
        out[1] = 0.0f;
        out[2] = 1.0f;
        return;
    }
    const float nx = n[0] * invT.m[0][0] + n[1] * invT.m[1][0] + n[2] * invT.m[2][0];
    const float ny = n[0] * invT.m[0][1] + n[1] * invT.m[1][1] + n[2] * invT.m[2][1];
    const float nz = n[0] * invT.m[0][2] + n[1] * invT.m[1][2] + n[2] * invT.m[2][2];
    const float lenSq = nx * nx + ny * ny + nz * nz;
    if (std::isfinite(lenSq) && lenSq > 1.0e-10f) {
        const float invLen = 1.0f / std::sqrt(lenSq);
        out[0] = nx * invLen;
        out[1] = ny * invLen;
        out[2] = nz * invLen;
    } else {
        out[0] = 0.0f;
        out[1] = 0.0f;
        out[2] = 1.0f;
    }
}

inline void PackVertexIntoTriangle(
    const NormalizedFfpVertex& v,
    const D3DMATRIX& world,
    const D3DMATRIX& worldInvT,
    uint32_t texCoordIdx,
    bool hasNormal,
    float outPos[3],
    float outTexel0[4],
    float outTexel1[4],
    float outTexel2[4]
) noexcept {
    TransformPointRowVec(v.pos, world, outPos);
    float norm[3]{};
    TransformNormalRowVec(v.worldNormal, worldInvT, hasNormal, norm);

    const float u = ((texCoordIdx & 1u) != 0u) ? v.uv1[0] : v.uv0[0];
    const float tv = ((texCoordIdx & 1u) != 0u) ? v.uv1[1] : v.uv0[1];

    outTexel0[0] = outPos[0];
    outTexel0[1] = outPos[1];
    outTexel0[2] = outPos[2];
    outTexel0[3] = std::isfinite(u) ? u : 0.0f;

    outTexel1[0] = norm[0];
    outTexel1[1] = norm[1];
    outTexel1[2] = norm[2];
    outTexel1[3] = std::isfinite(tv) ? tv : 0.0f;

    outTexel2[0] = std::isfinite(v.diffuse[0]) ? std::clamp(v.diffuse[0], 0.0f, 1.0f) : 1.0f;
    outTexel2[1] = std::isfinite(v.diffuse[1]) ? std::clamp(v.diffuse[1], 0.0f, 1.0f) : 1.0f;
    outTexel2[2] = std::isfinite(v.diffuse[2]) ? std::clamp(v.diffuse[2], 0.0f, 1.0f) : 1.0f;
    outTexel2[3] = 0.0f;
}

bool ComputeTerrainDrawWorldXyBounds(
    const GrassTerrainDrawInput& draw,
    float& outCenterX,
    float& outCenterY,
    float& outRadius
) noexcept {
    outCenterX = 0.0f;
    outCenterY = 0.0f;
    outRadius = 0.0f;
    if (!draw.vertices || draw.vertexCount < 3u) {
        return false;
    }

    bool anyValid = false;
    float minX = 0.0f, maxX = 0.0f;
    float minY = 0.0f, maxY = 0.0f;

    for (uint32_t i = 0u; i < draw.vertexCount; ++i) {
        float wp[3]{};
        TransformPointRowVec(draw.vertices[i].pos, draw.world, wp);
        if (!std::isfinite(wp[0]) || !std::isfinite(wp[1]) || !std::isfinite(wp[2])) {
            continue;
        }
        if (!anyValid) {
            minX = maxX = wp[0];
            minY = maxY = wp[1];
            anyValid = true;
        } else {
            minX = std::min(minX, wp[0]);
            maxX = std::max(maxX, wp[0]);
            minY = std::min(minY, wp[1]);
            maxY = std::max(maxY, wp[1]);
        }
    }

    if (!anyValid) {
        return false;
    }

    outCenterX = 0.5f * (minX + maxX);
    outCenterY = 0.5f * (minY + maxY);
    const float halfDx = 0.5f * (maxX - minX);
    const float halfDy = 0.5f * (maxY - minY);
    outRadius = std::sqrt(halfDx * halfDx + halfDy * halfDy);
    return std::isfinite(outCenterX) && std::isfinite(outCenterY) && std::isfinite(outRadius);
}

} // namespace

GrassQualityPreset GetGrassQualityPreset(uint32_t quality) noexcept {
    switch (quality) {
        case 1u:  return GrassQualityPreset{4.0f,  0.70f, 120000u};
        case 2u:  return GrassQualityPreset{9.0f,  0.85f, 240000u};
        case 3u:  return GrassQualityPreset{16.0f, 1.00f, 360000u};
        default:  return GrassQualityPreset{0.0f,  0.00f, 0u};
    }
}

uint32_t SelectNearestGrassBenders(
    const std::vector<BwDx7GrassBender>& submittedBenders,
    const float cameraWorldPos[3],
    bool interactiveEnabled,
    GrassBendersConstants& outCb,
    float maxDistFromCamera
) noexcept {
    std::memset(&outCb, 0, sizeof(outCb));
    if (!interactiveEnabled || submittedBenders.empty()) {
        return 0u;
    }

    const bool hasCam =
        (cameraWorldPos != nullptr) &&
        std::isfinite(cameraWorldPos[0]) &&
        std::isfinite(cameraWorldPos[1]) &&
        std::isfinite(cameraWorldPos[2]);
    const float cx = hasCam ? cameraWorldPos[0] : 0.0f;
    const float cy = hasCam ? cameraWorldPos[1] : 0.0f;
    const float cz = hasCam ? cameraWorldPos[2] : 0.0f;
    const bool applyDistCull = hasCam && std::isfinite(maxDistFromCamera) && maxDistFromCamera > 0.0f;

    struct Candidate {
        BwDx7GrassBender bender;
        float distSq = 0.0f;
    };

    std::vector<Candidate> valid;
    valid.reserve(std::min<size_t>(submittedBenders.size(), dx7_bridge::kMaxSubmittedGrassBenders));

    for (const BwDx7GrassBender& b : submittedBenders) {
        if (!std::isfinite(b.pos[0]) || !std::isfinite(b.pos[1]) || !std::isfinite(b.pos[2]) ||
            !std::isfinite(b.radius) || b.radius <= 1.0e-4f ||
            !std::isfinite(b.strength) || b.strength <= 1.0e-4f) {
            continue;
        }
        const float dx = b.pos[0] - cx;
        const float dy = b.pos[1] - cy;
        const float dz = b.pos[2] - cz;
        if (applyDistCull) {
            const float clampedRad = std::clamp(b.radius, 0.05f, 32.0f);
            const float maxXy = maxDistFromCamera + clampedRad;
            if ((dx * dx + dy * dy) > (maxXy * maxXy)) {
                continue;
            }
        }
        const float distSq = dx * dx + dy * dy + dz * dz;
        if (!std::isfinite(distSq)) {
            continue;
        }
        valid.push_back(Candidate{b, distSq});
    }

    if (valid.empty()) {
        return 0u;
    }

    std::stable_sort(valid.begin(), valid.end(), [](const Candidate& a, const Candidate& b) noexcept {
        return a.distSq < b.distSq;
    });

    const uint32_t count = static_cast<uint32_t>(
        std::min<size_t>(valid.size(), static_cast<size_t>(kMaxGrassBendersGpu))
    );

    for (uint32_t i = 0u; i < count; ++i) {
        const BwDx7GrassBender& b = valid[i].bender;
        outCb.posRadius[i][0] = b.pos[0];
        outCb.posRadius[i][1] = b.pos[1];
        outCb.posRadius[i][2] = b.pos[2];
        outCb.posRadius[i][3] = std::clamp(b.radius, 0.05f, 32.0f);

        outCb.strengthFlags[i][0] = std::clamp(b.strength, 0.0f, 4.0f);
        outCb.strengthFlags[i][1] = static_cast<float>(b.flags);
        outCb.strengthFlags[i][2] = 0.0f;
        outCb.strengthFlags[i][3] = 0.0f;
    }

    outCb.benderInfo[0] = count;
    return count;
}

bool DoesTileIntersectAnyGrassBender(
    float tileCenterX,
    float tileCenterY,
    float tileRadius,
    const GrassBendersConstants& bendersCb
) noexcept {
    const uint32_t count = std::min(bendersCb.benderInfo[0], kMaxGrassBendersGpu);
    if (count == 0u || !std::isfinite(tileCenterX) || !std::isfinite(tileCenterY) ||
        !std::isfinite(tileRadius) || tileRadius < 0.0f) {
        return false;
    }
    for (uint32_t i = 0u; i < count; ++i) {
        const float bx = bendersCb.posRadius[i][0];
        const float by = bendersCb.posRadius[i][1];
        const float br = bendersCb.posRadius[i][3];
        const float dx = bx - tileCenterX;
        const float dy = by - tileCenterY;
        const float sumR = tileRadius + br;
        if ((dx * dx + dy * dy) <= (sumR * sumR)) {
            return true;
        }
    }
    return false;
}

uint32_t UnpackTerrainDrawTriangles(
    const GrassTerrainDrawInput& draw,
    std::vector<GrassTriangleGpu>& outTriangles,
    float& outTotalArea
) {
    outTriangles.clear();
    outTotalArea = 0.0f;

    if (!draw.vertices || draw.vertexCount < 3u) {
        return 0u;
    }
    if (draw.topology != D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST &&
        draw.topology != D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP) {
        return 0u;
    }

    const bool isIndexed = (draw.indices != nullptr);
    const uint32_t elemCount = isIndexed ? draw.indexCount : draw.vertexCount;
    if (elemCount < 3u) {
        return 0u;
    }

    const D3DMATRIX worldInvT = ComputeWorldInverseTranspose(draw.world);
    const uint32_t maxPossibleTris =
        (draw.topology == D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST)
            ? (elemCount / 3u)
            : (elemCount - 2u);
    outTriangles.reserve(maxPossibleTris);

    auto fetchIndex = [&](uint32_t elemIdx) noexcept -> uint32_t {
        return isIndexed ? static_cast<uint32_t>(draw.indices[elemIdx]) : elemIdx;
    };

    auto tryEmitTri = [&](uint32_t i0, uint32_t i1, uint32_t i2) {
        if (i0 >= draw.vertexCount || i1 >= draw.vertexCount || i2 >= draw.vertexCount) {
            return;
        }
        if (i0 == i1 || i1 == i2 || i0 == i2) {
            return;
        }

        GrassTriangleGpu tri{};
        float p0[3]{}, p1[3]{}, p2[3]{};
        PackVertexIntoTriangle(
            draw.vertices[i0], draw.world, worldInvT, draw.texCoordIndex0, draw.hasNormal,
            p0, tri.texels[0], tri.texels[1], tri.texels[2]
        );
        PackVertexIntoTriangle(
            draw.vertices[i1], draw.world, worldInvT, draw.texCoordIndex0, draw.hasNormal,
            p1, tri.texels[3], tri.texels[4], tri.texels[5]
        );
        PackVertexIntoTriangle(
            draw.vertices[i2], draw.world, worldInvT, draw.texCoordIndex0, draw.hasNormal,
            p2, tri.texels[6], tri.texels[7], tri.texels[8]
        );

        if (!std::isfinite(p0[0]) || !std::isfinite(p0[1]) || !std::isfinite(p0[2]) ||
            !std::isfinite(p1[0]) || !std::isfinite(p1[1]) || !std::isfinite(p1[2]) ||
            !std::isfinite(p2[0]) || !std::isfinite(p2[1]) || !std::isfinite(p2[2])) {
            return;
        }

        const float e1x = p1[0] - p0[0], e1y = p1[1] - p0[1], e1z = p1[2] - p0[2];
        const float e2x = p2[0] - p0[0], e2y = p2[1] - p0[1], e2z = p2[2] - p0[2];
        const float cx = e1y * e2z - e1z * e2y;
        const float cy = e1z * e2x - e1x * e2z;
        const float cz = e1x * e2y - e1y * e2x;
        const float area = 0.5f * std::sqrt(cx * cx + cy * cy + cz * cz);
        if (!std::isfinite(area) || area < 1.0e-4f) {
            return;
        }

        outTriangles.push_back(tri);
        outTotalArea += area;
    };

    if (draw.topology == D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST) {
        for (uint32_t i = 0u; i + 2u < elemCount; i += 3u) {
            tryEmitTri(fetchIndex(i), fetchIndex(i + 1u), fetchIndex(i + 2u));
        }
    } else {
        for (uint32_t i = 0u; i + 2u < elemCount; ++i) {
            const uint32_t a = fetchIndex(i);
            const uint32_t b = fetchIndex(i + 1u);
            const uint32_t c = fetchIndex(i + 2u);
            if ((i & 1u) == 0u) {
                tryEmitTri(a, b, c);
            } else {
                tryEmitTri(a, c, b);
            }
        }
    }

    return static_cast<uint32_t>(outTriangles.size());
}

bool Dx7GrassPass::EnsureTriangleBuffer(ID3D11Device* device, uint32_t requiredTriangles) {
    if (!device || requiredTriangles == 0u) {
        return false;
    }
    if (triBuffer_ != nullptr && triSrv_ != nullptr && triCapacity_ >= requiredTriangles) {
        return true;
    }

    uint32_t newCapacity = std::max(triCapacity_, kGrassInitialTriangleCapacity);
    while (newCapacity < requiredTriangles) {
        if (newCapacity > (0x40000000u / 2u)) {
            newCapacity = requiredTriangles;
            break;
        }
        newCapacity *= 2u;
    }

    D3D11_BUFFER_DESC bufDesc{};
    bufDesc.ByteWidth = newCapacity * static_cast<UINT>(sizeof(GrassTriangleGpu));
    bufDesc.Usage = D3D11_USAGE_DYNAMIC;
    bufDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    bufDesc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    bufDesc.MiscFlags = 0u;
    bufDesc.StructureByteStride = 0u;

    ID3D11Buffer* newBuf = nullptr;
    HRESULT hr = device->CreateBuffer(&bufDesc, nullptr, &newBuf);
    if (FAILED(hr) || !newBuf) {
        BW_LOG_ERROR(
            "Dx7GrassPass::EnsureTriangleBuffer CreateBuffer(%u tris) failed (hr=0x%08X)",
            static_cast<unsigned>(newCapacity),
            static_cast<unsigned>(hr)
        );
        return false;
    }

    D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc{};
    srvDesc.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
    srvDesc.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
    srvDesc.Buffer.FirstElement = 0u;
    srvDesc.Buffer.NumElements = newCapacity * kGrassTexelsPerTriangle;

    ID3D11ShaderResourceView* newSrv = nullptr;
    hr = device->CreateShaderResourceView(newBuf, &srvDesc, &newSrv);
    if (FAILED(hr) || !newSrv) {
        SafeReleaseGrass(newBuf);
        BW_LOG_ERROR(
            "Dx7GrassPass::EnsureTriangleBuffer CreateShaderResourceView(%u elements) failed (hr=0x%08X)",
            static_cast<unsigned>(srvDesc.Buffer.NumElements),
            static_cast<unsigned>(hr)
        );
        return false;
    }

    SafeReleaseGrass(triSrv_);
    SafeReleaseGrass(triBuffer_);
    triBuffer_ = newBuf;
    triSrv_ = newSrv;
    triCapacity_ = newCapacity;
    return true;
}

bool Dx7GrassPass::Initialize(ID3D11Device* device, D3D_FEATURE_LEVEL featureLevel) {
    Release();
    if (!device) {
        return false;
    }

    static constexpr D3D_SHADER_MACRO kGrassVsDefines[] = {
        {"BW_GRASS_SHADER", "1"},
        {nullptr, nullptr},
    };
    static constexpr D3D_SHADER_MACRO kGrassPsDefines[] = {
        {"BW_GRASS_SHADER", "1"},
        {"BW_GRASS_PS", "1"},
        {nullptr, nullptr},
    };
    static constexpr D3D_SHADER_MACRO kGrassPs100Defines[] = {
        {"BW_GRASS_SHADER", "1"},
        {"BW_GRASS_PS", "1"},
        {"BW_NO_TEX2DARRAY_CMP", "1"},
        {nullptr, nullptr},
    };

    const bool supportsPs41 = (featureLevel >= D3D_FEATURE_LEVEL_10_1);

    ID3DBlob* vsBlob = nullptr;
    ID3DBlob* psBlob = nullptr;
    if (!CompileGrassShaderBlob("GrassVSMain", "vs_4_0", kGrassVsDefines, &vsBlob)) {
        return false;
    }
    // Mirror CreateFfpPipeline() directly: Texture2DArray::SampleCmpLevelZero requires ps_4_1
    // on FL 10_1+, while FL 10_0 compiles directly as ps_4_0 with BW_NO_TEX2DARRAY_CMP.
    if (!CompileGrassShaderBlob(
            "GrassPSMain",
            supportsPs41 ? "ps_4_1" : "ps_4_0",
            supportsPs41 ? kGrassPsDefines : kGrassPs100Defines,
            &psBlob)) {
        SafeReleaseGrass(vsBlob);
        return false;
    }

    HRESULT hr = device->CreateVertexShader(
        vsBlob->GetBufferPointer(),
        vsBlob->GetBufferSize(),
        nullptr,
        &vs_
    );
    SafeReleaseGrass(vsBlob);
    if (FAILED(hr) || !vs_) {
        SafeReleaseGrass(psBlob);
        BW_LOG_ERROR("Dx7GrassPass CreateVertexShader failed (hr=0x%08X)", static_cast<unsigned>(hr));
        Release();
        return false;
    }

    hr = device->CreatePixelShader(
        psBlob->GetBufferPointer(),
        psBlob->GetBufferSize(),
        nullptr,
        &ps_
    );
    SafeReleaseGrass(psBlob);
    if (FAILED(hr) || !ps_) {
        BW_LOG_ERROR("Dx7GrassPass CreatePixelShader failed (hr=0x%08X)", static_cast<unsigned>(hr));
        Release();
        return false;
    }

    D3D11_BUFFER_DESC cbDesc{};
    cbDesc.ByteWidth = sizeof(GrassFrameConstants);
    cbDesc.Usage = D3D11_USAGE_DYNAMIC;
    cbDesc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    cbDesc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    hr = device->CreateBuffer(&cbDesc, nullptr, &frameCb_);
    if (FAILED(hr) || !frameCb_) {
        BW_LOG_ERROR("Dx7GrassPass CreateBuffer(GrassFrameCB) failed (hr=0x%08X)", static_cast<unsigned>(hr));
        Release();
        return false;
    }

    cbDesc.ByteWidth = sizeof(GrassBendersConstants);
    hr = device->CreateBuffer(&cbDesc, nullptr, &bendersCb_);
    if (FAILED(hr) || !bendersCb_) {
        BW_LOG_ERROR("Dx7GrassPass CreateBuffer(GrassBendersCB) failed (hr=0x%08X)", static_cast<unsigned>(hr));
        Release();
        return false;
    }

    if (!EnsureTriangleBuffer(device, kGrassInitialTriangleCapacity)) {
        Release();
        return false;
    }

    D3D11_RASTERIZER_DESC rsDesc{};
    rsDesc.FillMode = D3D11_FILL_SOLID;
    rsDesc.CullMode = D3D11_CULL_NONE;
    rsDesc.FrontCounterClockwise = FALSE;
    rsDesc.DepthClipEnable = TRUE;
    rsDesc.ScissorEnable = FALSE;
    hr = device->CreateRasterizerState(&rsDesc, &rs_);
    if (FAILED(hr) || !rs_) {
        BW_LOG_ERROR("Dx7GrassPass CreateRasterizerState failed (hr=0x%08X)", static_cast<unsigned>(hr));
        Release();
        return false;
    }

    D3D11_DEPTH_STENCIL_DESC dssDesc{};
    dssDesc.DepthEnable = TRUE;
    dssDesc.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL;
    dssDesc.DepthFunc = D3D11_COMPARISON_LESS_EQUAL;
    dssDesc.StencilEnable = FALSE;
    hr = device->CreateDepthStencilState(&dssDesc, &dss_);
    if (FAILED(hr) || !dss_) {
        BW_LOG_ERROR("Dx7GrassPass CreateDepthStencilState failed (hr=0x%08X)", static_cast<unsigned>(hr));
        Release();
        return false;
    }

    D3D11_BLEND_DESC bsDesc{};
    bsDesc.RenderTarget[0].BlendEnable = FALSE;
    bsDesc.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    hr = device->CreateBlendState(&bsDesc, &bs_);
    if (FAILED(hr) || !bs_) {
        BW_LOG_ERROR("Dx7GrassPass CreateBlendState failed (hr=0x%08X)", static_cast<unsigned>(hr));
        Release();
        return false;
    }

    D3D11_SAMPLER_DESC sampDesc{};
    sampDesc.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sampDesc.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
    sampDesc.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
    sampDesc.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sampDesc.ComparisonFunc = D3D11_COMPARISON_NEVER;
    sampDesc.MinLOD = 0.0f;
    sampDesc.MaxLOD = D3D11_FLOAT32_MAX;
    hr = device->CreateSamplerState(&sampDesc, &linearClampSampler_);
    if (FAILED(hr) || !linearClampSampler_) {
        BW_LOG_ERROR("Dx7GrassPass CreateSamplerState failed (hr=0x%08X)", static_cast<unsigned>(hr));
        Release();
        return false;
    }

    D3D11_SAMPLER_DESC atlasSampDesc{};
    atlasSampDesc.Filter = D3D11_FILTER_ANISOTROPIC;
    atlasSampDesc.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
    atlasSampDesc.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
    atlasSampDesc.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    atlasSampDesc.MipLODBias = 0.0f;
    atlasSampDesc.MaxAnisotropy = 8u;
    atlasSampDesc.ComparisonFunc = D3D11_COMPARISON_NEVER;
    atlasSampDesc.MinLOD = 0.0f;
    atlasSampDesc.MaxLOD = D3D11_FLOAT32_MAX;
    hr = device->CreateSamplerState(&atlasSampDesc, &atlasSampler_);
    if (FAILED(hr) || !atlasSampler_) {
        BW_LOG_ERROR("Dx7GrassPass CreateSamplerState(atlas) failed (hr=0x%08X)", static_cast<unsigned>(hr));
        Release();
        return false;
    }

    return true;
}

void Dx7GrassPass::Release() noexcept {
    SafeReleaseGrass(atlasSampler_);
    SafeReleaseGrass(linearClampSampler_);
    SafeReleaseGrass(bs_);
    SafeReleaseGrass(dss_);
    SafeReleaseGrass(rs_);
    SafeReleaseGrass(triSrv_);
    SafeReleaseGrass(triBuffer_);
    SafeReleaseGrass(bendersCb_);
    SafeReleaseGrass(frameCb_);
    SafeReleaseGrass(ps_);
    SafeReleaseGrass(vs_);
    triCapacity_ = 0u;
    triScratch_.clear();
    triScratch_.shrink_to_fit();
}

bool Dx7GrassPass::Execute(
    ID3D11Device* device,
    ID3D11DeviceContext* context,
    const GrassFrameInput& input,
    GrassPassStats* ioStats
) {
    if (!IsReady() || !device || !context || !input.targetRtv || !input.targetDsv ||
        !input.terrainDraws || input.terrainDrawCount == 0u) {
        return false;
    }

    const GrassQualityPreset preset = GetGrassQualityPreset(input.terrainCfg.grassQuality);
    if (preset.frameCap == 0u || preset.baseDensity <= 0.0f) {
        return false;
    }

    if (input.viewport.dwWidth == 0u || input.viewport.dwHeight == 0u) {
        return false;
    }

    const float clampedDist = std::clamp(
        std::isfinite(input.terrainCfg.grassDistance) ? input.terrainCfg.grassDistance : 75.0f,
        20.0f,
        180.0f
    );
    const float effectiveDist = clampedDist * preset.distanceScale;
    const float fadeStart = effectiveDist * 0.65f;
    const float fadeEnd = effectiveDist;

    const float clampedHeight = std::clamp(
        std::isfinite(input.terrainCfg.grassHeight) ? input.terrainCfg.grassHeight : 0.40f,
        0.10f,
        1.50f
    );
    const float clampedDensity = std::clamp(
        std::isfinite(input.terrainCfg.grassDensity) ? input.terrainCfg.grassDensity : 1.0f,
        0.25f,
        2.00f
    );
    const float clampedWind = std::clamp(
        std::isfinite(input.terrainCfg.grassWind) ? input.terrainCfg.grassWind : 1.0f,
        0.0f,
        3.0f
    );
    const float clampedCrackTufts = std::clamp(
        std::isfinite(input.terrainCfg.grassCrackTufts) ? input.terrainCfg.grassCrackTufts : 0.35f,
        0.0f,
        1.5f
    );

    GrassBendersConstants bendersCb{};
    uint32_t activeBenderCount = 0u;
    if (input.submittedBenders != nullptr) {
        activeBenderCount = SelectNearestGrassBenders(
            *input.submittedBenders,
            input.cameraWorldPos,
            input.terrainCfg.grassInteractive,
            bendersCb,
            effectiveDist
        );
    }

    {
        D3D11_MAPPED_SUBRESOURCE mapped{};
        const HRESULT hr = context->Map(bendersCb_, 0u, D3D11_MAP_WRITE_DISCARD, 0u, &mapped);
        if (FAILED(hr) || !mapped.pData) {
            return false;
        }
        std::memcpy(mapped.pData, &bendersCb, sizeof(bendersCb));
        context->Unmap(bendersCb_, 0u);
    }

    GrassFrameConstants frameCb{};
    frameCb.viewProj = MultiplyD3DMatrix(input.view, input.proj);
    frameCb.view = input.view;
    frameCb.cameraWorldPos[0] = input.cameraWorldPos[0];
    frameCb.cameraWorldPos[1] = input.cameraWorldPos[1];
    frameCb.cameraWorldPos[2] = input.cameraWorldPos[2];
    frameCb.cameraWorldPos[3] = std::isfinite(input.simTimeSec) ? input.simTimeSec : 0.0f;

    float sx = input.sunDir[0];
    float sy = input.sunDir[1];
    float sz = input.sunDir[2];
    const float sunLenSq = sx * sx + sy * sy + sz * sz;
    if (std::isfinite(sunLenSq) && sunLenSq > 1.0e-10f) {
        const float invLen = 1.0f / std::sqrt(sunLenSq);
        sx *= invLen;
        sy *= invLen;
        sz *= invLen;
    } else {
        sx = -0.35f;
        sy = -0.45f;
        sz = -0.82f;
    }
    frameCb.sunDir[0] = sx;
    frameCb.sunDir[1] = sy;
    frameCb.sunDir[2] = sz;
    frameCb.sunDir[3] = 0.0f;

    frameCb.sunDiffuse[0] = input.sunDiffuse[0];
    frameCb.sunDiffuse[1] = input.sunDiffuse[1];
    frameCb.sunDiffuse[2] = input.sunDiffuse[2];
    frameCb.sunDiffuse[3] = 0.0f;

    frameCb.sunAmbient[0] = input.sunAmbient[0];
    frameCb.sunAmbient[1] = input.sunAmbient[1];
    frameCb.sunAmbient[2] = input.sunAmbient[2];
    frameCb.sunAmbient[3] = 0.0f;

    frameCb.fogColor[0] = input.fogColor[0];
    frameCb.fogColor[1] = input.fogColor[1];
    frameCb.fogColor[2] = input.fogColor[2];
    frameCb.fogColor[3] = std::isfinite(input.fogDensity) ? std::max(0.0f, input.fogDensity) : 0.0f;

    frameCb.grassParams0[0] = clampedHeight;
    frameCb.grassParams0[1] = clampedDensity;
    frameCb.grassParams0[2] = fadeStart;
    frameCb.grassParams0[3] = fadeEnd;

    frameCb.grassParams1[0] = clampedWind;
    frameCb.grassParams1[1] = clampedCrackTufts;
    frameCb.grassParams1[2] = std::isfinite(input.fogStart) ? input.fogStart : 0.0f;
    frameCb.grassParams1[3] = std::isfinite(input.fogEnd) ? input.fogEnd : 0.0f;

    ID3D11ShaderResourceView* atlasSrv = nullptr;
    if (input.assetManager != nullptr) {
        const std::wstring effectiveBaseDir = input.useAssetBaseDirOverride
            ? input.assetBaseDir
            : (!input.assetBaseDir.empty() ? input.assetBaseDir : GetDx7BaseDirectory());
        if (!effectiveBaseDir.empty()) {
            TextureLoadOptions atlasOpts{};
            atlasOpts.srgb = false;
            atlasOpts.generateMips = true;
            atlasOpts.preserveAlphaCoverage = true;
            atlasOpts.alphaCoverageRef = kGrassAlphaCutoutRef;
            atlasSrv = input.assetManager->GetOrLoadTexture(
                device,
                effectiveBaseDir,
                kGrassAtlasAssetKey,
                atlasOpts
            );
        }
    }

    uint32_t grassFlags = 0u;
    const bool bindCsm = input.csmActive && input.csmSrv != nullptr &&
                         input.csmCmpSampler != nullptr && input.csmTerrainCb != nullptr;
    if (bindCsm) {
        grassFlags |= kGrassFlagCsmActive;
    }
    if (input.dynamicLightsActive && input.dynamicLightsCb != nullptr) {
        grassFlags |= kGrassFlagDynamicLights;
    }
    if (input.fogEnable && input.fogMode != 0u) {
        grassFlags |= kGrassFlagFogEnable;
    }
    if (input.rangeFog) {
        grassFlags |= kGrassFlagRangeFog;
    }
    if (input.terrainCfg.grassInteractive && activeBenderCount > 0u) {
        grassFlags |= kGrassFlagInteractive;
    }
    if (atlasSrv != nullptr) {
        grassFlags |= kGrassFlagHasAtlas;
    }
    const uint32_t baseGrassFlags = grassFlags;
    frameCb.grassCounts[2] = baseGrassFlags;
    frameCb.grassCounts[3] = input.fogMode;

    D3D11_VIEWPORT vp{};
    vp.TopLeftX = static_cast<float>(input.viewport.dwX);
    vp.TopLeftY = static_cast<float>(input.viewport.dwY);
    vp.Width = static_cast<float>(input.viewport.dwWidth);
    vp.Height = static_cast<float>(input.viewport.dwHeight);
    vp.MinDepth = input.viewport.dvMinZ;
    vp.MaxDepth = input.viewport.dvMaxZ;

    const float blendFactor[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    context->OMSetRenderTargets(1u, &input.targetRtv, input.targetDsv);
    context->RSSetViewports(1u, &vp);
    context->RSSetState(rs_);
    context->OMSetDepthStencilState(dss_, 0u);
    context->OMSetBlendState(bs_, blendFactor, 0xFFFFFFFFu);

    context->IASetInputLayout(nullptr);
    context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);

    context->VSSetShader(vs_, nullptr, 0u);
    context->PSSetShader(ps_, nullptr, 0u);

    ID3D11Buffer* vsCbs[2] = {frameCb_, bendersCb_};
    context->VSSetConstantBuffers(0u, 2u, vsCbs);
    context->VSSetSamplers(0u, 1u, &linearClampSampler_);
    context->VSSetConstantBuffers(5u, 1u, &input.blastMaskCb);
    context->VSSetShaderResources(6u, 1u, &input.blastMaskSrv);
    context->VSSetSamplers(3u, 1u, &input.blastMaskSamp);

    ID3D11Buffer* psCbs[7] = {
        frameCb_,
        nullptr,
        input.csmTerrainCb,
        input.dynamicLightsCb,
        nullptr,
        nullptr,
        input.rotorShadowCb,
    };
    context->PSSetConstantBuffers(0u, 7u, psCbs);

    ID3D11ShaderResourceView* psSrvs[2] = {atlasSrv, bindCsm ? input.csmSrv : nullptr};
    ID3D11SamplerState* psSamps[2] = {atlasSrv ? atlasSampler_ : nullptr, bindCsm ? input.csmCmpSampler : nullptr};
    context->PSSetShaderResources(1u, 2u, psSrvs);
    context->PSSetSamplers(1u, 2u, psSamps);

    uint32_t remainingCap = preset.frameCap;
    uint64_t drawCalls = 0u;
    uint64_t totalTris = 0u;
    uint64_t totalTufts = 0u;

    for (uint32_t d = 0u; d < input.terrainDrawCount && remainingCap > 0u; ++d) {
        const GrassTerrainDrawInput& draw = input.terrainDraws[d];
        if (!draw.tileSrv || !draw.vertices || draw.vertexCount < 3u) {
            continue;
        }

        float centerX = 0.0f, centerY = 0.0f, tileRadius = 0.0f;
        if (!ComputeTerrainDrawWorldXyBounds(draw, centerX, centerY, tileRadius)) {
            continue;
        }

        const float dx = centerX - input.cameraWorldPos[0];
        const float dy = centerY - input.cameraWorldPos[1];
        const float maxDist = effectiveDist + tileRadius;
        if ((dx * dx + dy * dy) > (maxDist * maxDist)) {
            continue;
        }

        float totalArea = 0.0f;
        uint32_t triCount = UnpackTerrainDrawTriangles(draw, triScratch_, totalArea);
        if (triCount == 0u || totalArea <= 0.0f) {
            continue;
        }

        const float avgTriArea = totalArea / static_cast<float>(triCount);
        const long desiredTufts = std::lround(
            static_cast<double>(avgTriArea) *
            static_cast<double>(preset.baseDensity) *
            static_cast<double>(clampedDensity)
        );
        uint32_t tuftsPerTri = static_cast<uint32_t>(
            std::clamp<long>(desiredTufts, 1L, static_cast<long>(kGrassMaxTuftsPerTriangle))
        );

        if (static_cast<uint64_t>(triCount) * static_cast<uint64_t>(tuftsPerTri) > remainingCap) {
            tuftsPerTri = std::max<uint32_t>(1u, remainingCap / triCount);
            if (static_cast<uint64_t>(triCount) * static_cast<uint64_t>(tuftsPerTri) > remainingCap) {
                triCount = remainingCap;
                tuftsPerTri = 1u;
            }
        }
        if (triCount == 0u) {
            break;
        }

        if (!EnsureTriangleBuffer(device, triCount)) {
            continue;
        }

        {
            D3D11_MAPPED_SUBRESOURCE mapped{};
            const HRESULT hr = context->Map(triBuffer_, 0u, D3D11_MAP_WRITE_DISCARD, 0u, &mapped);
            if (FAILED(hr) || !mapped.pData) {
                continue;
            }
            std::memcpy(mapped.pData, triScratch_.data(), static_cast<size_t>(triCount) * sizeof(GrassTriangleGpu));
            context->Unmap(triBuffer_, 0u);
        }

        frameCb.grassCounts[0] = tuftsPerTri;
        frameCb.grassCounts[1] = triCount;
        uint32_t tileFlags = baseGrassFlags;
        if ((tileFlags & kGrassFlagInteractive) != 0u &&
            !DoesTileIntersectAnyGrassBender(centerX, centerY, tileRadius, bendersCb)) {
            tileFlags &= ~kGrassFlagInteractive;
        }
        frameCb.grassCounts[2] = tileFlags;
        {
            D3D11_MAPPED_SUBRESOURCE mapped{};
            const HRESULT hr = context->Map(frameCb_, 0u, D3D11_MAP_WRITE_DISCARD, 0u, &mapped);
            if (FAILED(hr) || !mapped.pData) {
                continue;
            }
            std::memcpy(mapped.pData, &frameCb, sizeof(frameCb));
            context->Unmap(frameCb_, 0u);
        }

        ID3D11ShaderResourceView* vsSrvs[2] = {draw.tileSrv, triSrv_};
        context->VSSetShaderResources(0u, 2u, vsSrvs);

        const uint32_t instanceCount = triCount * tuftsPerTri;
        context->DrawInstanced(kGrassVertsPerTuft, instanceCount, 0u, 0u);

        remainingCap -= instanceCount;
        ++drawCalls;
        totalTris += triCount;
        totalTufts += instanceCount;
    }

    // Cleanly unbind all VS/PS SRVs, CBs, samplers, shaders, and OM views so subsequent passes see clean state.
    ID3D11ShaderResourceView* nullVsSrvs[2] = {nullptr, nullptr};
    ID3D11ShaderResourceView* nullBlastSrv = nullptr;
    ID3D11ShaderResourceView* nullPsSrvs[3] = {nullptr, nullptr, nullptr};
    ID3D11Buffer* nullVsCbs[2] = {nullptr, nullptr};
    ID3D11Buffer* nullBlastCb = nullptr;
    ID3D11Buffer* nullPsCbs[7] = {nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr};
    ID3D11SamplerState* nullVsSampler = nullptr;
    ID3D11SamplerState* nullBlastSamp = nullptr;
    ID3D11SamplerState* nullPsSamps[2] = {nullptr, nullptr};
    context->VSSetShaderResources(0u, 2u, nullVsSrvs);
    context->VSSetShaderResources(6u, 1u, &nullBlastSrv);
    context->PSSetShaderResources(0u, 3u, nullPsSrvs);
    context->VSSetConstantBuffers(0u, 2u, nullVsCbs);
    context->VSSetConstantBuffers(5u, 1u, &nullBlastCb);
    context->PSSetConstantBuffers(0u, 7u, nullPsCbs);
    context->VSSetSamplers(0u, 1u, &nullVsSampler);
    context->VSSetSamplers(3u, 1u, &nullBlastSamp);
    context->PSSetSamplers(1u, 2u, nullPsSamps);
    context->VSSetShader(nullptr, nullptr, 0u);
    context->PSSetShader(nullptr, nullptr, 0u);
    context->OMSetRenderTargets(0u, nullptr, nullptr);

    if (drawCalls > 0u && ioStats != nullptr) {
        ++ioStats->passesRendered;
        ioStats->drawCallsIssued += drawCalls;
        ioStats->trianglesProcessed += totalTris;
        ioStats->tuftsSubmitted += totalTufts;
    }
    return drawCalls > 0u;
}

} // namespace bw::dx7
