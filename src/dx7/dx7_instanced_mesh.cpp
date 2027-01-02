#include "dx7/dx7_instanced_mesh.h"

#include "common/bw_logger.h"
#include "dx7/dx7_state.h"

#include <d3dcompiler.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <limits>
#include <mutex>

namespace bw::dx7 {

static_assert(offsetof(InstancedMeshVertex, pos) == 0u, "InstancedMeshVertex::pos layout mismatch");
static_assert(offsetof(InstancedMeshVertex, normal) == 12u, "InstancedMeshVertex::normal layout mismatch");
static_assert(offsetof(InstancedMeshVertex, uv) == 24u, "InstancedMeshVertex::uv layout mismatch");
static_assert(offsetof(InstancedMeshVertex, color) == 32u, "InstancedMeshVertex::color layout mismatch");
static_assert(offsetof(InstancedMeshInstance, worldMatrix) == 0u, "InstancedMeshInstance::worldMatrix layout mismatch");
static_assert(offsetof(InstancedMeshInstance, fowFadeParams) == 64u, "InstancedMeshInstance::fowFadeParams layout mismatch");

namespace {

template <typename T>
void SafeReleaseInst(T*& ptr) noexcept {
    if (ptr) {
        ptr->Release();
        ptr = nullptr;
    }
}

bool SameFileTimeInst(const FILETIME& a, const FILETIME& b) noexcept {
    return a.dwLowDateTime == b.dwLowDateTime && a.dwHighDateTime == b.dwHighDateTime;
}

bool QueryFileMetaInst(const std::wstring& path, FILETIME& outWrite, uint64_t& outSize) noexcept {
    WIN32_FILE_ATTRIBUTE_DATA fad{};
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &fad)) {
        return false;
    }
    if ((fad.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0u) {
        return false;
    }
    outWrite = fad.ftLastWriteTime;
    outSize = (static_cast<uint64_t>(fad.nFileSizeHigh) << 32u) | static_cast<uint64_t>(fad.nFileSizeLow);
    return true;
}

bool CompileInstMeshShaderBytecode(
    const char* entryPoint,
    const char* profile,
    const D3D_SHADER_MACRO* defines,
    std::vector<uint8_t>& outBytecode
) {
    outBytecode.clear();
    if (!entryPoint || !profile) {
        return false;
    }

    std::string cacheKey = std::string(entryPoint) + "|" + profile;
    if (defines) {
        for (const D3D_SHADER_MACRO* m = defines; m->Name != nullptr; ++m) {
            cacheKey.push_back('|');
            cacheKey += m->Name;
            cacheKey.push_back('=');
            if (m->Definition) {
                cacheKey += m->Definition;
            }
        }
    }

    static std::mutex s_cacheMutex;
    static std::map<std::string, std::vector<uint8_t>> s_bytecodeCache;
    {
        std::lock_guard<std::mutex> lock(s_cacheMutex);
        const auto it = s_bytecodeCache.find(cacheKey);
        if (it != s_bytecodeCache.end()) {
            outBytecode = it->second;
            return true;
        }
    }

    ID3DBlob* codeBlob = nullptr;
    ID3DBlob* errBlob = nullptr;
    const UINT flags = D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_OPTIMIZATION_LEVEL3;

    const HRESULT hr = D3DCompile(
        kFfpHlslSource,
        std::strlen(kFfpHlslSource),
        "bw_dx7_inst_mesh.hlsl",
        defines,
        nullptr,
        entryPoint,
        profile,
        flags,
        0u,
        &codeBlob,
        &errBlob
    );

    if (FAILED(hr) || !codeBlob || !codeBlob->GetBufferPointer() || codeBlob->GetBufferSize() == 0u) {
        if (errBlob && errBlob->GetBufferPointer()) {
            BW_LOG_ERROR(
                "D3DCompile(bw_dx7_inst_mesh.hlsl:%s, %s) failed (hr=0x%08X): %s",
                entryPoint,
                profile,
                static_cast<unsigned>(hr),
                static_cast<const char*>(errBlob->GetBufferPointer())
            );
        } else {
            BW_LOG_ERROR(
                "D3DCompile(bw_dx7_inst_mesh.hlsl:%s, %s) failed (hr=0x%08X)",
                entryPoint,
                profile,
                static_cast<unsigned>(hr)
            );
        }
        SafeReleaseInst(errBlob);
        SafeReleaseInst(codeBlob);
        return false;
    }

    SafeReleaseInst(errBlob);
    const auto* rawBytes = static_cast<const uint8_t*>(codeBlob->GetBufferPointer());
    outBytecode.assign(rawBytes, rawBytes + codeBlob->GetBufferSize());
    SafeReleaseInst(codeBlob);

    {
        std::lock_guard<std::mutex> lock(s_cacheMutex);
        s_bytecodeCache.emplace(std::move(cacheKey), outBytecode);
    }
    return true;
}

bool CreateEmbeddedTextureFromDecoded(
    ID3D11Device* device,
    const DecodedTexture2D& decoded,
    ID3D11Texture2D*& outTex,
    ID3D11ShaderResourceView*& outSrv
) {
    outTex = nullptr;
    outSrv = nullptr;
    if (!device || decoded.width == 0u || decoded.height == 0u ||
        decoded.mipCount == 0u || decoded.mips.size() != decoded.mipCount ||
        decoded.format == DXGI_FORMAT_UNKNOWN) {
        return false;
    }

    std::vector<D3D11_SUBRESOURCE_DATA> initData(decoded.mipCount);
    for (uint32_t m = 0u; m < decoded.mipCount; ++m) {
        const auto& slice = decoded.mips[m];
        if (slice.data.empty() || slice.rowPitch == 0u) {
            return false;
        }
        initData[m].pSysMem = slice.data.data();
        initData[m].SysMemPitch = slice.rowPitch;
        initData[m].SysMemSlicePitch = slice.slicePitch;
    }

    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = decoded.width;
    desc.Height = decoded.height;
    desc.MipLevels = decoded.mipCount;
    desc.ArraySize = 1u;
    desc.Format = decoded.format;
    desc.SampleDesc.Count = 1u;
    desc.SampleDesc.Quality = 0u;
    desc.Usage = D3D11_USAGE_IMMUTABLE;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;

    ID3D11Texture2D* tex = nullptr;
    HRESULT hr = device->CreateTexture2D(&desc, initData.data(), &tex);
    if (FAILED(hr) || !tex) {
        return false;
    }

    D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc{};
    srvDesc.Format = decoded.format;
    srvDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    srvDesc.Texture2D.MostDetailedMip = 0u;
    srvDesc.Texture2D.MipLevels = decoded.mipCount;

    ID3D11ShaderResourceView* srv = nullptr;
    hr = device->CreateShaderResourceView(tex, &srvDesc, &srv);
    if (FAILED(hr) || !srv) {
        SafeReleaseInst(tex);
        return false;
    }

    outTex = tex;
    outSrv = srv;
    return true;
}

bool HasExtensionAscii(std::string_view path) noexcept {
    const size_t slash = path.find_last_of("/\\");
    const size_t nameStart = (slash == std::string_view::npos) ? 0u : (slash + 1u);
    const size_t dot = path.find_last_of('.');
    return (dot != std::string_view::npos) && (dot > nameStart) && (dot + 1u < path.size());
}

std::wstring ResolveGlbPath(const std::wstring& baseDir, const std::string& meshKey) {
    std::wstring resolved = ResolveAssetPath(baseDir, meshKey);
    if (!resolved.empty()) {
        return resolved;
    }
    if (!HasExtensionAscii(meshKey)) {
        resolved = ResolveAssetPath(baseDir, meshKey + ".glb");
    }
    return resolved;
}

InstMeshFrameConstants BuildBaseFrameConstants(const InstancedMeshMainFrameParams& params) noexcept {
    InstMeshFrameConstants cb{};
    cb.viewProj = MultiplyD3DMatrix(params.view, params.proj);
    cb.view = params.view;

    cb.cameraPosTime[0] = std::isfinite(params.cameraWorldPos[0]) ? params.cameraWorldPos[0] : 0.0f;
    cb.cameraPosTime[1] = std::isfinite(params.cameraWorldPos[1]) ? params.cameraWorldPos[1] : 0.0f;
    cb.cameraPosTime[2] = std::isfinite(params.cameraWorldPos[2]) ? params.cameraWorldPos[2] : 0.0f;
    cb.cameraPosTime[3] = std::isfinite(params.simTimeSec) ? params.simTimeSec : 0.0f;

    float sx = params.sunDir[0];
    float sy = params.sunDir[1];
    float sz = params.sunDir[2];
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
    cb.sunDir[0] = sx;
    cb.sunDir[1] = sy;
    cb.sunDir[2] = sz;
    cb.sunDir[3] = 0.0f;

    cb.sunDiffuse[0] = std::isfinite(params.sunDiffuse[0]) ? std::max(0.0f, params.sunDiffuse[0]) : 0.72f;
    cb.sunDiffuse[1] = std::isfinite(params.sunDiffuse[1]) ? std::max(0.0f, params.sunDiffuse[1]) : 0.70f;
    cb.sunDiffuse[2] = std::isfinite(params.sunDiffuse[2]) ? std::max(0.0f, params.sunDiffuse[2]) : 0.66f;
    cb.sunDiffuse[3] = params.hasDirSun ? 1.0f : 0.0f;

    cb.sunAmbient[0] = std::isfinite(params.sunAmbient[0]) ? std::max(0.0f, params.sunAmbient[0]) : 0.42f;
    cb.sunAmbient[1] = std::isfinite(params.sunAmbient[1]) ? std::max(0.0f, params.sunAmbient[1]) : 0.44f;
    cb.sunAmbient[2] = std::isfinite(params.sunAmbient[2]) ? std::max(0.0f, params.sunAmbient[2]) : 0.42f;
    cb.sunAmbient[3] = 1.0f;

    cb.fogColorParams[0] = std::isfinite(params.fogColor[0]) ? std::clamp(params.fogColor[0], 0.0f, 1.0f) : 0.0f;
    cb.fogColorParams[1] = std::isfinite(params.fogColor[1]) ? std::clamp(params.fogColor[1], 0.0f, 1.0f) : 0.0f;
    cb.fogColorParams[2] = std::isfinite(params.fogColor[2]) ? std::clamp(params.fogColor[2], 0.0f, 1.0f) : 0.0f;
    cb.fogColorParams[3] = std::isfinite(params.fogDensity) ? std::max(0.0f, params.fogDensity) : 0.0f;

    cb.fogRange[0] = std::isfinite(params.fogStart) ? params.fogStart : 0.0f;
    cb.fogRange[1] = std::isfinite(params.fogEnd) ? params.fogEnd : 0.0f;
    cb.fogRange[2] = 0.0f;
    cb.fogRange[3] = 0.0f;

    uint32_t frameFlags = 0u;
    if (params.csmActive)           frameFlags |= kInstFrameFlagCsmActive;
    if (params.dynamicLightsActive) frameFlags |= kInstFrameFlagDynamicLights;
    if (params.fogEnable && params.fogMode != 0u) frameFlags |= kInstFrameFlagFogEnable;
    if (params.rangeFog)            frameFlags |= kInstFrameFlagRangeFog;

    cb.flags[0] = frameFlags;
    cb.flags[1] = params.fogMode;
    cb.flags[2] = 0u;
    cb.flags[3] = 0u;
    return cb;
}

uint8_t ComputeMaterialAlphaCutoutMask(const MeshOverrideSpec& spec) noexcept {
    uint8_t mask = 0u;
    for (uint32_t m = 0u; m < kGlbMaxMaterials; ++m) {
        if (spec.materials[m].alphaCutout) {
            mask |= static_cast<uint8_t>(1u << m);
        }
    }
    return mask;
}

float ComputeOverrideBaseZCm(
    const MeshOverrideSpec& spec,
    const NormalizedFfpVertex* recordedVerts,
    uint32_t recordedVertCount
) noexcept {
    switch (spec.baseZMode) {
        case MeshBaseZMode::AutoMinZ:
            return ComputeMinVertexZ(recordedVerts, recordedVertCount, 0.0f);
        case MeshBaseZMode::Origin:
            return 0.0f;
        case MeshBaseZMode::Fixed:
            return spec.baseZCm;
    }
    return 0.0f;
}

void ComputeWorldBaseXYMeters(
    const D3DMATRIX& stateWorld,
    float baseZCm,
    float& outWorldBaseXM,
    float& outWorldBaseYM
) noexcept {
    const float safeBaseZ = std::isfinite(baseZCm) ? baseZCm : 0.0f;
    // Matches local (0, 0, 0) transformed by localToDiff3d * stateWorld, independent of S_var / R_yaw / R_fall.
    outWorldBaseXM = safeBaseZ * stateWorld.m[2][0] + stateWorld.m[3][0];
    outWorldBaseYM = safeBaseZ * stateWorld.m[2][1] + stateWorld.m[3][1];
}

constexpr double kDedupRadiusSqM =
    static_cast<double>(kInstancedMeshDedupRadiusM) * static_cast<double>(kInstancedMeshDedupRadiusM);
constexpr double kInvDedupCellSizeM = 1.0 / static_cast<double>(kInstancedMeshDedupRadiusM);
constexpr double kMaxSafeDedupCellCoord = 2.0e9;
constexpr size_t kNoDedupEntryId = std::numeric_limits<size_t>::max();

uint64_t PackDedupCellKey(int32_t cx, int32_t cy) noexcept {
    return (static_cast<uint64_t>(static_cast<uint32_t>(cx)) << 32u) |
           static_cast<uint64_t>(static_cast<uint32_t>(cy));
}

bool ComputeDedupCellCoords(float x, float y, int32_t& outCx, int32_t& outCy) noexcept {
    if (!std::isfinite(x) || !std::isfinite(y)) {
        return false;
    }
    const double sx = static_cast<double>(x) * kInvDedupCellSizeM;
    const double sy = static_cast<double>(y) * kInvDedupCellSizeM;
    if (!std::isfinite(sx) || !std::isfinite(sy) ||
        std::fabs(sx) >= kMaxSafeDedupCellCoord ||
        std::fabs(sy) >= kMaxSafeDedupCellCoord) {
        return false;
    }
    outCx = static_cast<int32_t>(std::floor(sx));
    outCy = static_cast<int32_t>(std::floor(sy));
    return true;
}

bool SubmeshMatchesFilter(bool isFoliage, InstancedMeshSubmeshFilter filter) noexcept {
    switch (filter) {
        case InstancedMeshSubmeshFilter::OpaqueOnly:
            return !isFoliage;
        case InstancedMeshSubmeshFilter::FoliageOnly:
            return isFoliage;
        case InstancedMeshSubmeshFilter::All:
        default:
            return true;
    }
}

bool BatchHasMatchingSubmesh(
    const MeshOverrideSpec& spec,
    const std::vector<GlbSubmesh>& submeshes,
    InstancedMeshSubmeshFilter filter
) noexcept {
    for (const GlbSubmesh& sub : submeshes) {
        if (sub.indexCount == 0u) {
            continue;
        }
        const uint32_t matIdx = std::min<uint32_t>(sub.materialIndex, kGlbMaxMaterials - 1u);
        if (SubmeshMatchesFilter(spec.materials[matIdx].foliage, filter)) {
            return true;
        }
    }
    return false;
}

} // namespace

bool ShouldUseFrontCounterClockwiseForGlb(const D3DMATRIX& viewProj) noexcept {
    // For any non-degenerate 4x4 row-vector transform mapping RH world space into D3D NDC
    // (+X right, +Y up, +Z in [0, 1]), the projective Jacobian satisfies det(J) = det(M) / w^4.
    // Standard glTF 2.0 CCW front faces wind CCW on screen (FrontCounterClockwise = TRUE)
    // iff det(viewProj) < 0, covering LH/RH perspective and orthographic transforms uniformly.
    const double a00 = static_cast<double>(viewProj.m[0][0]);
    const double a01 = static_cast<double>(viewProj.m[0][1]);
    const double a02 = static_cast<double>(viewProj.m[0][2]);
    const double a03 = static_cast<double>(viewProj.m[0][3]);

    const double a10 = static_cast<double>(viewProj.m[1][0]);
    const double a11 = static_cast<double>(viewProj.m[1][1]);
    const double a12 = static_cast<double>(viewProj.m[1][2]);
    const double a13 = static_cast<double>(viewProj.m[1][3]);

    const double a20 = static_cast<double>(viewProj.m[2][0]);
    const double a21 = static_cast<double>(viewProj.m[2][1]);
    const double a22 = static_cast<double>(viewProj.m[2][2]);
    const double a23 = static_cast<double>(viewProj.m[2][3]);

    const double a30 = static_cast<double>(viewProj.m[3][0]);
    const double a31 = static_cast<double>(viewProj.m[3][1]);
    const double a32 = static_cast<double>(viewProj.m[3][2]);
    const double a33 = static_cast<double>(viewProj.m[3][3]);

    const double s0 = a00 * a11 - a01 * a10;
    const double s1 = a00 * a12 - a02 * a10;
    const double s2 = a00 * a13 - a03 * a10;
    const double s3 = a01 * a12 - a02 * a11;
    const double s4 = a01 * a13 - a03 * a11;
    const double s5 = a02 * a13 - a03 * a12;

    const double c5 = a22 * a33 - a23 * a32;
    const double c4 = a21 * a33 - a23 * a31;
    const double c3 = a21 * a32 - a22 * a31;
    const double c2 = a20 * a33 - a23 * a30;
    const double c1 = a20 * a32 - a22 * a30;
    const double c0 = a20 * a31 - a21 * a30;

    const double det = s0 * c5 - s1 * c4 + s2 * c3 + s3 * c2 - s4 * c1 + s5 * c0;
    if (!std::isfinite(det)) {
        return false;
    }
    return det < 0.0;
}

bool IsMirroredWorldMatrix(const D3DMATRIX& world) noexcept {
    const double a00 = static_cast<double>(world.m[0][0]);
    const double a01 = static_cast<double>(world.m[0][1]);
    const double a02 = static_cast<double>(world.m[0][2]);

    const double a10 = static_cast<double>(world.m[1][0]);
    const double a11 = static_cast<double>(world.m[1][1]);
    const double a12 = static_cast<double>(world.m[1][2]);

    const double a20 = static_cast<double>(world.m[2][0]);
    const double a21 = static_cast<double>(world.m[2][1]);
    const double a22 = static_cast<double>(world.m[2][2]);

    const double det =
        a00 * (a11 * a22 - a12 * a21) -
        a01 * (a10 * a22 - a12 * a20) +
        a02 * (a10 * a21 - a11 * a20);
    return std::isfinite(det) && (det < 0.0);
}

// ---------------------------------------------------------------------------
// CachedGpuMesh
// ---------------------------------------------------------------------------

void Dx7InstancedMeshPass::CachedGpuMesh::ReleaseGpu() noexcept {
    for (EmbeddedGpuTexture& t : embeddedTextures) {
        SafeReleaseInst(t.srv);
        SafeReleaseInst(t.tex);
    }
    embeddedTextures.clear();
    SafeReleaseInst(ib);
    SafeReleaseInst(vb);
    submeshes.clear();
    materialBaseColorImageIndex = {-1, -1, -1, -1};
}

// ---------------------------------------------------------------------------
// Lifecycle
// ---------------------------------------------------------------------------

bool Dx7InstancedMeshPass::Initialize(ID3D11Device* device, D3D_FEATURE_LEVEL featureLevel) {
    ReleaseGpuResources();
    if (!device) {
        return false;
    }

    static constexpr D3D_SHADER_MACRO kMainVsDefines[] = {
        {"BW_INST_MESH_SHADER", "1"},
        {nullptr, nullptr},
    };
    static constexpr D3D_SHADER_MACRO kMainPs101Defines[] = {
        {"BW_INST_MESH_SHADER", "1"},
        {"BW_INST_MESH_PS", "1"},
        {nullptr, nullptr},
    };
    static constexpr D3D_SHADER_MACRO kMainPs100Defines[] = {
        {"BW_INST_MESH_SHADER", "1"},
        {"BW_INST_MESH_PS", "1"},
        {"BW_NO_TEX2DARRAY_CMP", "1"},
        {nullptr, nullptr},
    };
    static constexpr D3D_SHADER_MACRO kCsmVsDefines[] = {
        {"BW_INST_MESH_SHADER", "1"},
        {"BW_INST_MESH_CSM", "1"},
        {nullptr, nullptr},
    };
    static constexpr D3D_SHADER_MACRO kCsmPsDefines[] = {
        {"BW_INST_MESH_SHADER", "1"},
        {"BW_INST_MESH_CSM", "1"},
        {"BW_INST_MESH_PS", "1"},
        {nullptr, nullptr},
    };

    const bool supportsPs41 = (featureLevel >= D3D_FEATURE_LEVEL_10_1);

    std::vector<uint8_t> mainVsBytes;
    std::vector<uint8_t> mainPsBytes;
    std::vector<uint8_t> csmVsBytes;
    std::vector<uint8_t> csmPsBytes;

    if (!CompileInstMeshShaderBytecode("InstMeshVSMain", "vs_4_0", kMainVsDefines, mainVsBytes) ||
        !CompileInstMeshShaderBytecode(
            "InstMeshPSMain",
            supportsPs41 ? "ps_4_1" : "ps_4_0",
            supportsPs41 ? kMainPs101Defines : kMainPs100Defines,
            mainPsBytes) ||
        !CompileInstMeshShaderBytecode("InstMeshCsmVSMain", "vs_4_0", kCsmVsDefines, csmVsBytes) ||
        !CompileInstMeshShaderBytecode("InstMeshCsmPSMain", "ps_4_0", kCsmPsDefines, csmPsBytes)) {
        return false;
    }

    HRESULT hr = device->CreateVertexShader(
        mainVsBytes.data(), mainVsBytes.size(), nullptr, &mainVs_);
    if (FAILED(hr) || !mainVs_) {
        BW_LOG_ERROR("Dx7InstancedMeshPass CreateVertexShader(Main) failed (hr=0x%08X)", static_cast<unsigned>(hr));
        ReleaseGpuResources();
        return false;
    }

    hr = device->CreateInputLayout(
        kInstancedMeshInputElements,
        kInstancedMeshInputElementCount,
        mainVsBytes.data(),
        mainVsBytes.size(),
        &mainInputLayout_
    );
    if (FAILED(hr) || !mainInputLayout_) {
        BW_LOG_ERROR("Dx7InstancedMeshPass CreateInputLayout(Main) failed (hr=0x%08X)", static_cast<unsigned>(hr));
        ReleaseGpuResources();
        return false;
    }

    hr = device->CreatePixelShader(
        mainPsBytes.data(), mainPsBytes.size(), nullptr, &mainPs_);
    if (FAILED(hr) || !mainPs_) {
        BW_LOG_ERROR("Dx7InstancedMeshPass CreatePixelShader(Main) failed (hr=0x%08X)", static_cast<unsigned>(hr));
        ReleaseGpuResources();
        return false;
    }

    hr = device->CreateVertexShader(
        csmVsBytes.data(), csmVsBytes.size(), nullptr, &csmVs_);
    if (FAILED(hr) || !csmVs_) {
        BW_LOG_ERROR("Dx7InstancedMeshPass CreateVertexShader(CSM) failed (hr=0x%08X)", static_cast<unsigned>(hr));
        ReleaseGpuResources();
        return false;
    }

    hr = device->CreateInputLayout(
        kInstancedMeshInputElements,
        kInstancedMeshInputElementCount,
        csmVsBytes.data(),
        csmVsBytes.size(),
        &csmInputLayout_
    );
    if (FAILED(hr) || !csmInputLayout_) {
        BW_LOG_ERROR("Dx7InstancedMeshPass CreateInputLayout(CSM) failed (hr=0x%08X)", static_cast<unsigned>(hr));
        ReleaseGpuResources();
        return false;
    }

    hr = device->CreatePixelShader(
        csmPsBytes.data(), csmPsBytes.size(), nullptr, &csmPs_);
    if (FAILED(hr) || !csmPs_) {
        BW_LOG_ERROR("Dx7InstancedMeshPass CreatePixelShader(CSM) failed (hr=0x%08X)", static_cast<unsigned>(hr));
        ReleaseGpuResources();
        return false;
    }

    D3D11_BUFFER_DESC cbDesc{};
    cbDesc.Usage = D3D11_USAGE_DYNAMIC;
    cbDesc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    cbDesc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;

    cbDesc.ByteWidth = sizeof(InstMeshFrameConstants);
    hr = device->CreateBuffer(&cbDesc, nullptr, &frameCb_);
    if (FAILED(hr) || !frameCb_) {
        BW_LOG_ERROR("Dx7InstancedMeshPass CreateBuffer(InstMeshFrameCB) failed (hr=0x%08X)", static_cast<unsigned>(hr));
        ReleaseGpuResources();
        return false;
    }

    cbDesc.ByteWidth = sizeof(InstMeshCsmConstants);
    hr = device->CreateBuffer(&cbDesc, nullptr, &csmCb_);
    if (FAILED(hr) || !csmCb_) {
        BW_LOG_ERROR("Dx7InstancedMeshPass CreateBuffer(InstMeshCsmCB) failed (hr=0x%08X)", static_cast<unsigned>(hr));
        ReleaseGpuResources();
        return false;
    }

    cbDesc.ByteWidth = sizeof(InstMeshMatConstants);
    hr = device->CreateBuffer(&cbDesc, nullptr, &matCb_);
    if (FAILED(hr) || !matCb_) {
        BW_LOG_ERROR("Dx7InstancedMeshPass CreateBuffer(InstMeshMatCB) failed (hr=0x%08X)", static_cast<unsigned>(hr));
        ReleaseGpuResources();
        return false;
    }

    cbDesc.ByteWidth = sizeof(GrassBendersConstants);
    hr = device->CreateBuffer(&cbDesc, nullptr, &bendersCb_);
    if (FAILED(hr) || !bendersCb_) {
        BW_LOG_ERROR("Dx7InstancedMeshPass CreateBuffer(GrassBendersCB) failed (hr=0x%08X)", static_cast<unsigned>(hr));
        ReleaseGpuResources();
        return false;
    }

    if (!EnsureInstanceBuffer(device, kInstancedMeshInitialInstanceCapacity)) {
        ReleaseGpuResources();
        return false;
    }

    D3D11_RASTERIZER_DESC rsDesc{};
    rsDesc.FillMode = D3D11_FILL_SOLID;
    rsDesc.CullMode = D3D11_CULL_BACK;
    rsDesc.FrontCounterClockwise = FALSE;
    rsDesc.DepthClipEnable = TRUE;
    rsDesc.ScissorEnable = FALSE;
    hr = device->CreateRasterizerState(&rsDesc, &rsOpaqueCw_);
    if (FAILED(hr) || !rsOpaqueCw_) {
        BW_LOG_ERROR("Dx7InstancedMeshPass CreateRasterizerState(OpaqueCW) failed (hr=0x%08X)", static_cast<unsigned>(hr));
        ReleaseGpuResources();
        return false;
    }

    rsDesc.FrontCounterClockwise = TRUE;
    hr = device->CreateRasterizerState(&rsDesc, &rsOpaqueCcw_);
    if (FAILED(hr) || !rsOpaqueCcw_) {
        BW_LOG_ERROR("Dx7InstancedMeshPass CreateRasterizerState(OpaqueCCW) failed (hr=0x%08X)", static_cast<unsigned>(hr));
        ReleaseGpuResources();
        return false;
    }

    rsDesc.CullMode = D3D11_CULL_NONE;
    rsDesc.FrontCounterClockwise = FALSE;
    hr = device->CreateRasterizerState(&rsDesc, &rsFoliageCw_);
    if (FAILED(hr) || !rsFoliageCw_) {
        BW_LOG_ERROR("Dx7InstancedMeshPass CreateRasterizerState(FoliageCW) failed (hr=0x%08X)", static_cast<unsigned>(hr));
        ReleaseGpuResources();
        return false;
    }

    rsDesc.FrontCounterClockwise = TRUE;
    hr = device->CreateRasterizerState(&rsDesc, &rsFoliageCcw_);
    if (FAILED(hr) || !rsFoliageCcw_) {
        BW_LOG_ERROR("Dx7InstancedMeshPass CreateRasterizerState(FoliageCCW) failed (hr=0x%08X)", static_cast<unsigned>(hr));
        ReleaseGpuResources();
        return false;
    }

    D3D11_DEPTH_STENCIL_DESC dssDesc{};
    dssDesc.DepthEnable = TRUE;
    dssDesc.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL;
    dssDesc.DepthFunc = D3D11_COMPARISON_LESS_EQUAL;
    dssDesc.StencilEnable = FALSE;
    hr = device->CreateDepthStencilState(&dssDesc, &dss_);
    if (FAILED(hr) || !dss_) {
        BW_LOG_ERROR("Dx7InstancedMeshPass CreateDepthStencilState failed (hr=0x%08X)", static_cast<unsigned>(hr));
        ReleaseGpuResources();
        return false;
    }

    D3D11_BLEND_DESC opaqueBsDesc{};
    opaqueBsDesc.RenderTarget[0].BlendEnable = FALSE;
    opaqueBsDesc.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    hr = device->CreateBlendState(&opaqueBsDesc, &opaqueBs_);
    if (FAILED(hr) || !opaqueBs_) {
        BW_LOG_ERROR("Dx7InstancedMeshPass CreateBlendState(Opaque) failed (hr=0x%08X)", static_cast<unsigned>(hr));
        ReleaseGpuResources();
        return false;
    }

    D3D11_SAMPLER_DESC sampDesc{};
    sampDesc.Filter = D3D11_FILTER_ANISOTROPIC;
    sampDesc.AddressU = D3D11_TEXTURE_ADDRESS_WRAP;
    sampDesc.AddressV = D3D11_TEXTURE_ADDRESS_WRAP;
    sampDesc.AddressW = D3D11_TEXTURE_ADDRESS_WRAP;
    sampDesc.MaxAnisotropy = 8u;
    sampDesc.ComparisonFunc = D3D11_COMPARISON_NEVER;
    sampDesc.MinLOD = 0.0f;
    sampDesc.MaxLOD = D3D11_FLOAT32_MAX;
    hr = device->CreateSamplerState(&sampDesc, &anisoSampler_);
    if (FAILED(hr) || !anisoSampler_) {
        BW_LOG_ERROR("Dx7InstancedMeshPass CreateSamplerState failed (hr=0x%08X)", static_cast<unsigned>(hr));
        ReleaseGpuResources();
        return false;
    }

    ownerDevice_ = device;
    return true;
}

void Dx7InstancedMeshPass::ReleaseMeshCache() noexcept {
    for (auto& [_, entry] : meshCache_) {
        entry.ReleaseGpu();
    }
    meshCache_.clear();
    missingMeshProbes_.clear();
}

void Dx7InstancedMeshPass::ReleaseGpuResources() noexcept {
    ClearFrameBatches();
    ReleaseMeshCache();

    SafeReleaseInst(anisoSampler_);
    SafeReleaseInst(opaqueBs_);
    SafeReleaseInst(dss_);
    SafeReleaseInst(rsFoliageCcw_);
    SafeReleaseInst(rsFoliageCw_);
    SafeReleaseInst(rsOpaqueCcw_);
    SafeReleaseInst(rsOpaqueCw_);
    SafeReleaseInst(instanceVb_);
    SafeReleaseInst(bendersCb_);
    SafeReleaseInst(matCb_);
    SafeReleaseInst(csmCb_);
    SafeReleaseInst(frameCb_);
    SafeReleaseInst(csmInputLayout_);
    SafeReleaseInst(mainInputLayout_);
    SafeReleaseInst(csmPs_);
    SafeReleaseInst(csmVs_);
    SafeReleaseInst(mainPs_);
    SafeReleaseInst(mainVs_);

    instanceCapacity_ = 0u;
    ownerDevice_ = nullptr;
    flatInstances_.clear();
    flatInstances_.shrink_to_fit();
    skipDrawMask_.clear();
    skipDrawMask_.shrink_to_fit();
}

void Dx7InstancedMeshPass::Shutdown() noexcept {
    ReleaseGpuResources();
    registry_.Reset();
}

void Dx7InstancedMeshPass::ResetRegistry() noexcept {
    ClearFrameBatches();
    ReleaseMeshCache();
    registry_.Reset();
}

void Dx7InstancedMeshPass::ClearMeshCache() noexcept {
    ClearFrameBatches();
    ReleaseMeshCache();
}

bool Dx7InstancedMeshPass::HasOverrides(const std::wstring& baseDir) {
    return registry_.HasAnyOverrides(baseDir);
}

// ---------------------------------------------------------------------------
// GPU Mesh Cache & Dynamic Instance Buffer
// ---------------------------------------------------------------------------

const Dx7InstancedMeshPass::CachedGpuMesh* Dx7InstancedMeshPass::GetOrLoadGpuMesh(
    ID3D11Device* device,
    const std::wstring& baseDir,
    const std::string& meshKey,
    GlbUpAxis upAxis,
    uint8_t alphaCutoutMask
) {
    if (!device || baseDir.empty() || meshKey.empty()) {
        return nullptr;
    }

    if (ownerDevice_ != nullptr && ownerDevice_ != device) {
        ReleaseMeshCache();
        ownerDevice_ = device;
    }

    const uint64_t nowTick = GetTickCount64();
    const uint8_t maskedCutout = static_cast<uint8_t>(alphaCutoutMask & 0x0Fu);
    const MeshCacheKey cacheKey{baseDir, meshKey, upAxis, maskedCutout};

    std::wstring resolvedPath;
    FILETIME writeTime{};
    uint64_t fileSize = 0u;

    auto it = meshCache_.find(cacheKey);
    if (it != meshCache_.end()) {
        CachedGpuMesh& existing = it->second;
        if (nowTick >= existing.lastProbeTickMs &&
            (nowTick - existing.lastProbeTickMs) < kMeshOverrideHotReloadIntervalMs) {
            return existing.failed ? nullptr : &existing;
        }
        existing.lastProbeTickMs = nowTick;

        resolvedPath = ResolveGlbPath(baseDir, meshKey);
        if (resolvedPath.empty() || !QueryFileMetaInst(resolvedPath, writeTime, fileSize)) {
            existing.ReleaseGpu();
            existing.lastWriteTime = {};
            existing.fileSize = 0u;
            existing.failed = true;
            return nullptr;
        }
        if (SameFileTimeInst(existing.lastWriteTime, writeTime) &&
            existing.fileSize == fileSize) {
            if (!existing.failed && existing.vb != nullptr && existing.ib != nullptr) {
                return &existing;
            }
            if (existing.failed) {
                return nullptr;
            }
        }
        // File changed on disk: fall through to reload.
        existing.ReleaseGpu();
    } else {
        const MissingMeshProbeKey missingKey{baseDir, meshKey};
        const auto missIt = missingMeshProbes_.find(missingKey);
        if (missIt != missingMeshProbes_.end() &&
            nowTick >= missIt->second &&
            (nowTick - missIt->second) < kMeshOverrideHotReloadIntervalMs) {
            return nullptr;
        }

        resolvedPath = ResolveGlbPath(baseDir, meshKey);
        if (resolvedPath.empty() || !QueryFileMetaInst(resolvedPath, writeTime, fileSize)) {
            missingMeshProbes_[missingKey] = nowTick;
            return nullptr;
        }
        if (missIt != missingMeshProbes_.end()) {
            missingMeshProbes_.erase(missIt);
        }
    }

    CachedGpuMesh& slot = meshCache_[cacheKey];
    slot.ReleaseGpu();
    slot.lastProbeTickMs = nowTick;
    slot.lastWriteTime = writeTime;
    slot.fileSize = fileSize;
    slot.failed = true;

    GlbMeshData glbData{};
    std::string err;
    if (!LoadGlbFromFile(resolvedPath, upAxis, glbData, &err) ||
        glbData.vertices.empty() ||
        glbData.indices.empty() ||
        glbData.submeshes.empty()) {
        BW_LOG_WARN(
            "Dx7InstancedMeshPass: failed to load '%s': %s",
            meshKey.c_str(),
            err.empty() ? "invalid mesh data" : err.c_str()
        );
        return nullptr;
    }

    D3D11_BUFFER_DESC vbDesc{};
    vbDesc.ByteWidth = static_cast<UINT>(glbData.vertices.size() * sizeof(InstancedMeshVertex));
    vbDesc.Usage = D3D11_USAGE_IMMUTABLE;
    vbDesc.BindFlags = D3D11_BIND_VERTEX_BUFFER;
    D3D11_SUBRESOURCE_DATA vbInit{};
    vbInit.pSysMem = glbData.vertices.data();
    HRESULT hr = device->CreateBuffer(&vbDesc, &vbInit, &slot.vb);
    if (FAILED(hr) || !slot.vb) {
        slot.ReleaseGpu();
        return nullptr;
    }

    D3D11_BUFFER_DESC ibDesc{};
    ibDesc.ByteWidth = static_cast<UINT>(glbData.indices.size() * sizeof(uint32_t));
    ibDesc.Usage = D3D11_USAGE_IMMUTABLE;
    ibDesc.BindFlags = D3D11_BIND_INDEX_BUFFER;
    D3D11_SUBRESOURCE_DATA ibInit{};
    ibInit.pSysMem = glbData.indices.data();
    hr = device->CreateBuffer(&ibDesc, &ibInit, &slot.ib);
    if (FAILED(hr) || !slot.ib) {
        slot.ReleaseGpu();
        return nullptr;
    }

    slot.submeshes = std::move(glbData.submeshes);
    slot.materialBaseColorImageIndex = glbData.materialBaseColorImageIndex;
    slot.embeddedTextures.resize(glbData.embeddedImages.size());

    for (size_t i = 0u; i < glbData.embeddedImages.size(); ++i) {
        const GlbEmbeddedImage& img = glbData.embeddedImages[i];
        if (img.bytes.empty()) {
            continue;
        }
        bool preserveCoverage = false;
        for (uint32_t m = 0u; m < kGlbMaxMaterials; ++m) {
            if ((maskedCutout & static_cast<uint8_t>(1u << m)) != 0u &&
                slot.materialBaseColorImageIndex[m] == static_cast<int32_t>(i)) {
                preserveCoverage = true;
                break;
            }
        }
        TextureLoadOptions embOpts{};
        embOpts.srgb = true;
        embOpts.generateMips = true;
        embOpts.preserveAlphaCoverage = preserveCoverage;
        embOpts.alphaCoverageRef = kInstancedMeshAlphaCutoutRef;
        DecodedTexture2D decoded{};
        if (!DecodeImageFromMemory(img.bytes.data(), img.bytes.size(), embOpts, decoded)) {
            continue;
        }
        ID3D11Texture2D* tex = nullptr;
        ID3D11ShaderResourceView* srv = nullptr;
        if (CreateEmbeddedTextureFromDecoded(device, decoded, tex, srv)) {
            slot.embeddedTextures[i].tex = tex;
            slot.embeddedTextures[i].srv = srv;
        }
    }

    slot.failed = false;
    BW_LOG_INFO(
        "Dx7InstancedMeshPass: cached '%s' (%u verts, %u indices, %u submeshes)",
        meshKey.c_str(),
        static_cast<unsigned>(glbData.vertices.size()),
        static_cast<unsigned>(glbData.indices.size()),
        static_cast<unsigned>(slot.submeshes.size())
    );
    return &slot;
}

const Dx7InstancedMeshPass::CachedGpuMesh* Dx7InstancedMeshPass::ResolveVariantGpuMesh(
    ID3D11Device* device,
    const std::wstring& baseDir,
    const MeshOverrideSpec& spec,
    uint32_t requestedVariantIdx,
    uint8_t alphaCutoutMask,
    std::string& outResolvedMeshKey
) {
    outResolvedMeshKey.clear();

    if (requestedVariantIdx > 0u) {
        const size_t varPos = static_cast<size_t>(requestedVariantIdx - 1u);
        if (varPos < spec.variantMeshKeys.size() && !spec.variantMeshKeys[varPos].empty()) {
            const std::string& candidateKey = spec.variantMeshKeys[varPos];
            const CachedGpuMesh* variantMesh =
                GetOrLoadGpuMesh(device, baseDir, candidateKey, spec.upAxis, alphaCutoutMask);
            if (variantMesh && variantMesh->vb && variantMesh->ib && !variantMesh->submeshes.empty()) {
                outResolvedMeshKey = candidateKey;
                return variantMesh;
            }
        }
    }

    const CachedGpuMesh* primaryMesh =
        GetOrLoadGpuMesh(device, baseDir, spec.meshKey, spec.upAxis, alphaCutoutMask);
    if (primaryMesh && primaryMesh->vb && primaryMesh->ib && !primaryMesh->submeshes.empty()) {
        outResolvedMeshKey = spec.meshKey;
        return primaryMesh;
    }
    return nullptr;
}

bool Dx7InstancedMeshPass::EnsureInstanceBuffer(ID3D11Device* device, uint32_t requiredInstances) {
    if (!device || requiredInstances == 0u) {
        return false;
    }
    if (instanceVb_ != nullptr && instanceCapacity_ >= requiredInstances) {
        return true;
    }

    uint32_t newCap = std::max(instanceCapacity_, kInstancedMeshInitialInstanceCapacity);
    while (newCap < requiredInstances) {
        if (newCap > (0x10000000u / 2u)) {
            newCap = requiredInstances;
            break;
        }
        newCap *= 2u;
    }

    D3D11_BUFFER_DESC desc{};
    desc.ByteWidth = newCap * static_cast<UINT>(sizeof(InstancedMeshInstance));
    desc.Usage = D3D11_USAGE_DYNAMIC;
    desc.BindFlags = D3D11_BIND_VERTEX_BUFFER;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;

    ID3D11Buffer* newVb = nullptr;
    const HRESULT hr = device->CreateBuffer(&desc, nullptr, &newVb);
    if (FAILED(hr) || !newVb) {
        BW_LOG_ERROR(
            "Dx7InstancedMeshPass::EnsureInstanceBuffer(%u) failed (hr=0x%08X)",
            static_cast<unsigned>(newCap),
            static_cast<unsigned>(hr)
        );
        return false;
    }

    SafeReleaseInst(instanceVb_);
    instanceVb_ = newVb;
    instanceCapacity_ = newCap;
    instancesUploaded_ = false;
    return true;
}

bool Dx7InstancedMeshPass::UploadQueuedInstances(ID3D11Device* device, ID3D11DeviceContext* context) {
    if (totalQueuedInstances_ == 0u) {
        return false;
    }
    if (instancesUploaded_ && instanceVb_ != nullptr && instanceCapacity_ >= totalQueuedInstances_) {
        return true;
    }

    if (!EnsureInstanceBuffer(device, totalQueuedInstances_)) {
        return false;
    }

    flatInstances_.clear();
    flatInstances_.reserve(totalQueuedInstances_);
    for (QueuedBatch& batch : queuedBatches_) {
        batch.flatStartInstance = static_cast<uint32_t>(flatInstances_.size());
        uint32_t fadedCount = 0u;
        for (const InstancedMeshInstance& inst : batch.instances) {
            if (inst.fowFadeParams[3] < kInstancedMeshFadeThreshold) {
                ++fadedCount;
            }
            flatInstances_.push_back(inst);
        }
        batch.fadedInstanceCount = fadedCount;
        batch.hasFadedInstance = (fadedCount > 0u);
    }

    if (flatInstances_.empty()) {
        return false;
    }

    D3D11_MAPPED_SUBRESOURCE mapped{};
    const HRESULT hr = context->Map(instanceVb_, 0u, D3D11_MAP_WRITE_DISCARD, 0u, &mapped);
    if (FAILED(hr) || !mapped.pData) {
        return false;
    }
    std::memcpy(
        mapped.pData,
        flatInstances_.data(),
        flatInstances_.size() * sizeof(InstancedMeshInstance)
    );
    context->Unmap(instanceVb_, 0u);
    instancesUploaded_ = true;
    ++instanceBufferUploadCount_;
    return true;
}

bool Dx7InstancedMeshPass::UploadGrassBenders(
    ID3D11DeviceContext* context,
    const float cameraWorldPos[3],
    const std::vector<BwDx7GrassBender>* submittedBenders,
    bool interactiveEnabled
) {
    if (!context || !bendersCb_) {
        return false;
    }

    GrassBendersConstants cb{};
    if (submittedBenders != nullptr && !submittedBenders->empty()) {
        (void)SelectNearestGrassBenders(*submittedBenders, cameraWorldPos, interactiveEnabled, cb);
    }

    D3D11_MAPPED_SUBRESOURCE mapped{};
    const HRESULT hr = context->Map(bendersCb_, 0u, D3D11_MAP_WRITE_DISCARD, 0u, &mapped);
    if (FAILED(hr) || !mapped.pData) {
        return false;
    }
    std::memcpy(mapped.pData, &cb, sizeof(cb));
    context->Unmap(bendersCb_, 0u);
    return true;
}

// ---------------------------------------------------------------------------
// Per-Frame Batching & Interception
// ---------------------------------------------------------------------------

void Dx7InstancedMeshPass::BeginFrameBatches(size_t recordedDrawCount) {
    skipDrawMask_.assign(recordedDrawCount, 0u);
    queuedBatches_.clear();
    batchIndexByKey_.clear();
    dedupBySpecId_.clear();
    flatInstances_.clear();
    totalQueuedInstances_ = 0u;
    instancesUploaded_ = false;
}

void Dx7InstancedMeshPass::ClearFrameBatches() noexcept {
    skipDrawMask_.clear();
    queuedBatches_.clear();
    batchIndexByKey_.clear();
    dedupBySpecId_.clear();
    flatInstances_.clear();
    totalQueuedInstances_ = 0u;
    instancesUploaded_ = false;
}

bool Dx7InstancedMeshPass::HasQueuedSubmeshesForFilter(InstancedMeshSubmeshFilter filter) const noexcept {
    if (queuedBatches_.empty() || totalQueuedInstances_ == 0u) {
        return false;
    }
    for (const QueuedBatch& batch : queuedBatches_) {
        if (batch.mesh && batch.mesh->vb && batch.mesh->ib && !batch.instances.empty() &&
            BatchHasMatchingSubmesh(batch.spec, batch.mesh->submeshes, filter)) {
            return true;
        }
    }
    return false;
}

InstancedMeshInstance Dx7InstancedMeshPass::BuildInstanceData(
    const MeshOverrideSpec& spec,
    const D3DMATRIX& stateWorld,
    const float fowRgb[3],
    float fadeAlpha,
    const NormalizedFfpVertex* recordedVerts,
    uint32_t recordedVertCount,
    float baseZCm,
    const InstanceVariation& variation
) noexcept {
    D3DMATRIX fallRot{};
    bool hasFallRot = false;
    if (spec.fallFromVertices) {
        hasFallRot = ComputeFallRotationFromVertices(recordedVerts, recordedVertCount, baseZCm, fallRot);
    }

    const D3DMATRIX localToDiff3d = ComputeOverrideLocalToDiff3dMatrix(
        baseZCm,
        spec.scaleX,
        spec.scaleY,
        spec.scaleZ,
        hasFallRot ? &fallRot : nullptr,
        variation.yawRadians,
        variation.scaleXY,
        variation.scaleZ
    );

    InstancedMeshInstance inst{};
    inst.worldMatrix = MultiplyD3DMatrix(localToDiff3d, stateWorld);
    inst.fowFadeParams[0] = (fowRgb && std::isfinite(fowRgb[0])) ? std::clamp(fowRgb[0], 0.0f, 2.0f) : 1.0f;
    inst.fowFadeParams[1] = (fowRgb && std::isfinite(fowRgb[1])) ? std::clamp(fowRgb[1], 0.0f, 2.0f) : 1.0f;
    inst.fowFadeParams[2] = (fowRgb && std::isfinite(fowRgb[2])) ? std::clamp(fowRgb[2], 0.0f, 2.0f) : 1.0f;
    inst.fowFadeParams[3] = std::isfinite(fadeAlpha) ? std::clamp(fadeAlpha, 0.0f, 1.0f) : 1.0f;
    return inst;
}

bool Dx7InstancedMeshPass::TryInterceptDraw(
    ID3D11Device* device,
    Dx7AssetManager& /*assetManager*/,
    const std::wstring& baseDir,
    size_t drawIndex,
    uint32_t modelTagHash,
    std::string_view textureKey,
    std::string_view biome,
    const D3DMATRIX& stateWorld,
    const float fowRgb[3],
    float fadeAlpha,
    const NormalizedFfpVertex* recordedVerts,
    uint32_t recordedVertCount,
    bool& outShouldSkip,
    InstancedMeshStats* ioStats
) {
    outShouldSkip = false;
    if (!IsReady() || !device || modelTagHash == 0u) {
        return false;
    }

    MeshOverrideSpec spec{};
    if (!registry_.Lookup(baseDir, modelTagHash, textureKey, biome, spec)) {
        return false;
    }

    if (spec.action == MeshOverrideAction::Hide) {
        outShouldSkip = true;
        if (drawIndex < skipDrawMask_.size()) {
            skipDrawMask_[drawIndex] = 1u;
        }
        if (ioStats != nullptr) {
            ++ioStats->drawsHidden;
        }
        return true;
    }

    // Action == Replace: compute deterministic variation from world-meter base XY and load/cache
    // the selected variant (falling back to primary spec.meshKey if variant is unavailable,
    // and failing open to vanilla if primary is also unavailable).
    const float baseZCm = ComputeOverrideBaseZCm(spec, recordedVerts, recordedVertCount);
    float worldBaseXM = 0.0f;
    float worldBaseYM = 0.0f;
    ComputeWorldBaseXYMeters(stateWorld, baseZCm, worldBaseXM, worldBaseYM);
    const InstanceVariation variation = ComputeInstanceVariation(spec, worldBaseXM, worldBaseYM);

    const uint8_t alphaCutoutMask = ComputeMaterialAlphaCutoutMask(spec);
    std::string resolvedMeshKey;
    const CachedGpuMesh* mesh = ResolveVariantGpuMesh(
        device, baseDir, spec, variation.variantIndex, alphaCutoutMask, resolvedMeshKey
    );
    if (!mesh || !mesh->vb || !mesh->ib || mesh->submeshes.empty()) {
        return false;
    }

    const InstancedMeshInstance inst = BuildInstanceData(
        spec, stateWorld, fowRgb, fadeAlpha, recordedVerts, recordedVertCount, baseZCm, variation
    );
    const bool mirrored = IsMirroredWorldMatrix(inst.worldMatrix);

    if (!spec.dedup) {
        const QueuedBatchKey targetKey{spec.id, resolvedMeshKey, mirrored};
        const auto batchIt = batchIndexByKey_.find(targetKey);
        size_t targetBatchIdx = 0u;
        if (batchIt == batchIndexByKey_.end()) {
            targetBatchIdx = queuedBatches_.size();
            batchIndexByKey_.emplace(targetKey, targetBatchIdx);
            QueuedBatch batch{};
            batch.spec = std::move(spec);
            batch.meshKey = std::move(resolvedMeshKey);
            batch.mirrored = mirrored;
            batch.mesh = mesh;
            queuedBatches_.push_back(std::move(batch));
        } else {
            targetBatchIdx = batchIt->second;
        }

        QueuedBatch& batch = queuedBatches_[targetBatchIdx];
        batch.instances.push_back(inst);
        if (!batch.dedupEntryIds.empty()) {
            batch.dedupEntryIds.push_back(kNoDedupEntryId);
        }
        if (inst.fowFadeParams[3] < kInstancedMeshFadeThreshold) {
            ++batch.fadedInstanceCount;
            batch.hasFadedInstance = true;
        }
        ++totalQueuedInstances_;
        instancesUploaded_ = false;

        outShouldSkip = true;
        if (drawIndex < skipDrawMask_.size()) {
            skipDrawMask_[drawIndex] = 1u;
        }
        return true;
    }

    const float wx = inst.worldMatrix.m[3][0];
    const float wy = inst.worldMatrix.m[3][1];
    const float wz = inst.worldMatrix.m[3][2];
    int32_t cx = 0;
    int32_t cy = 0;
    const bool hasCell = ComputeDedupCellCoords(wx, wy, cx, cy);

    // O(1) XY deduplication scoped per spec.id across ALL variant/mirrored batches so multi-submesh
    // draws straddling a 0.25m quantization boundary still collapse cleanly to one lower-Z instance.
    SpecDedupTable& dedup = dedupBySpecId_[spec.id];

    bool foundDuplicate = false;
    size_t matchEntryId = 0u;
    double bestDistSq = kDedupRadiusSqM + 1.0;

    if (hasCell && !dedup.xySpatialBuckets.empty()) {
        for (int32_t dyCell = -1; dyCell <= 1; ++dyCell) {
            for (int32_t dxCell = -1; dxCell <= 1; ++dxCell) {
                const auto bucketIt = dedup.xySpatialBuckets.find(PackDedupCellKey(cx + dxCell, cy + dyCell));
                if (bucketIt == dedup.xySpatialBuckets.end()) {
                    continue;
                }
                for (const size_t entryId : bucketIt->second) {
                    if (entryId >= dedup.entries.size()) {
                        continue;
                    }
                    const DedupEntryRef& ref = dedup.entries[entryId];
                    if (ref.batchIdx >= queuedBatches_.size() ||
                        ref.instIdx >= queuedBatches_[ref.batchIdx].instances.size()) {
                        continue;
                    }
                    const InstancedMeshInstance& existing = queuedBatches_[ref.batchIdx].instances[ref.instIdx];
                    const double dx = static_cast<double>(wx) - static_cast<double>(existing.worldMatrix.m[3][0]);
                    const double dy = static_cast<double>(wy) - static_cast<double>(existing.worldMatrix.m[3][1]);
                    const double distSq = dx * dx + dy * dy;
                    if (distSq <= kDedupRadiusSqM && (!foundDuplicate || distSq < bestDistSq)) {
                        foundDuplicate = true;
                        matchEntryId = entryId;
                        bestDistSq = distSq;
                    }
                }
            }
        }
    }

    auto updateSpatialCell = [&](size_t entryId, float oldX, float oldY) {
        int32_t oldCx = 0;
        int32_t oldCy = 0;
        const bool hadOldCell = ComputeDedupCellCoords(oldX, oldY, oldCx, oldCy);
        if (hadOldCell && hasCell && oldCx == cx && oldCy == cy) {
            return;
        }
        if (hadOldCell) {
            const auto oldIt = dedup.xySpatialBuckets.find(PackDedupCellKey(oldCx, oldCy));
            if (oldIt != dedup.xySpatialBuckets.end()) {
                auto& vec = oldIt->second;
                vec.erase(std::remove(vec.begin(), vec.end(), entryId), vec.end());
            }
        }
        if (hasCell) {
            dedup.xySpatialBuckets[PackDedupCellKey(cx, cy)].push_back(entryId);
        }
    };

    if (foundDuplicate) {
        DedupEntryRef& ref = dedup.entries[matchEntryId];
        const size_t oldBatchIdx = ref.batchIdx;
        const size_t oldInstIdx = ref.instIdx;
        const InstancedMeshInstance oldInst = queuedBatches_[oldBatchIdx].instances[oldInstIdx];
        const float existingZ = oldInst.worldMatrix.m[3][2];

        if (std::isfinite(wz) && (!std::isfinite(existingZ) || wz < existingZ)) {
            const QueuedBatchKey targetKey{spec.id, resolvedMeshKey, mirrored};
            const auto targetBatchIt = batchIndexByKey_.find(targetKey);
            const bool sameBatch = (targetBatchIt != batchIndexByKey_.end() && targetBatchIt->second == oldBatchIdx);

            if (sameBatch) {
                QueuedBatch& batch = queuedBatches_[oldBatchIdx];
                const bool oldFaded = (oldInst.fowFadeParams[3] < kInstancedMeshFadeThreshold);
                const bool newFaded = (inst.fowFadeParams[3] < kInstancedMeshFadeThreshold);
                batch.instances[oldInstIdx] = inst;
                if (oldFaded && !newFaded && batch.fadedInstanceCount > 0u) {
                    --batch.fadedInstanceCount;
                } else if (!oldFaded && newFaded) {
                    ++batch.fadedInstanceCount;
                }
                batch.hasFadedInstance = (batch.fadedInstanceCount > 0u);
            } else {
                // Remove oldInstIdx from oldBatch in O(1) via swap-with-back, updating the
                // swapped entry's instIdx so all spatial bucket references stay valid.
                QueuedBatch& oldBatch = queuedBatches_[oldBatchIdx];
                const bool oldFaded = (oldInst.fowFadeParams[3] < kInstancedMeshFadeThreshold);
                const size_t lastInstIdx = oldBatch.instances.size() - 1u;
                if (oldInstIdx != lastInstIdx) {
                    oldBatch.instances[oldInstIdx] = oldBatch.instances[lastInstIdx];
                    if (lastInstIdx < oldBatch.dedupEntryIds.size() &&
                        oldInstIdx < oldBatch.dedupEntryIds.size()) {
                        const size_t movedEntryId = oldBatch.dedupEntryIds[lastInstIdx];
                        oldBatch.dedupEntryIds[oldInstIdx] = movedEntryId;
                        if (movedEntryId != kNoDedupEntryId && movedEntryId < dedup.entries.size()) {
                            dedup.entries[movedEntryId].instIdx = oldInstIdx;
                        }
                    }
                }
                oldBatch.instances.pop_back();
                if (!oldBatch.dedupEntryIds.empty()) {
                    oldBatch.dedupEntryIds.pop_back();
                }
                if (oldFaded && oldBatch.fadedInstanceCount > 0u) {
                    --oldBatch.fadedInstanceCount;
                }
                oldBatch.hasFadedInstance = (oldBatch.fadedInstanceCount > 0u);

                if (oldBatch.instances.empty() && targetBatchIt == batchIndexByKey_.end()) {
                    // Repurpose oldBatch in place for the winning variant/mirrored batch.
                    batchIndexByKey_.erase(QueuedBatchKey{oldBatch.spec.id, oldBatch.meshKey, oldBatch.mirrored});
                    oldBatch.meshKey = std::move(resolvedMeshKey);
                    oldBatch.mirrored = mirrored;
                    oldBatch.mesh = mesh;
                    const bool newFaded = (inst.fowFadeParams[3] < kInstancedMeshFadeThreshold);
                    oldBatch.fadedInstanceCount = newFaded ? 1u : 0u;
                    oldBatch.hasFadedInstance = newFaded;
                    oldBatch.instances.push_back(inst);
                    oldBatch.dedupEntryIds.clear();
                    oldBatch.dedupEntryIds.push_back(matchEntryId);
                    batchIndexByKey_.emplace(targetKey, oldBatchIdx);
                    ref.batchIdx = oldBatchIdx;
                    ref.instIdx = 0u;
                } else {
                    size_t targetBatchIdx = 0u;
                    if (targetBatchIt != batchIndexByKey_.end()) {
                        targetBatchIdx = targetBatchIt->second;
                    } else {
                        targetBatchIdx = queuedBatches_.size();
                        batchIndexByKey_.emplace(targetKey, targetBatchIdx);
                        QueuedBatch newBatch{};
                        newBatch.spec = spec;
                        newBatch.meshKey = std::move(resolvedMeshKey);
                        newBatch.mirrored = mirrored;
                        newBatch.mesh = mesh;
                        queuedBatches_.push_back(std::move(newBatch));
                    }

                    // Keep queuedBatches_ compact by removing oldBatch if it became empty.
                    if (queuedBatches_[oldBatchIdx].instances.empty()) {
                        batchIndexByKey_.erase(QueuedBatchKey{
                            queuedBatches_[oldBatchIdx].spec.id,
                            queuedBatches_[oldBatchIdx].meshKey,
                            queuedBatches_[oldBatchIdx].mirrored
                        });
                        const size_t lastBatchIdx = queuedBatches_.size() - 1u;
                        if (oldBatchIdx != lastBatchIdx) {
                            queuedBatches_[oldBatchIdx] = std::move(queuedBatches_[lastBatchIdx]);
                            QueuedBatch& movedBatch = queuedBatches_[oldBatchIdx];
                            batchIndexByKey_[QueuedBatchKey{
                                movedBatch.spec.id, movedBatch.meshKey, movedBatch.mirrored
                            }] = oldBatchIdx;
                            if (!movedBatch.dedupEntryIds.empty()) {
                                const auto movedDedupIt = dedupBySpecId_.find(movedBatch.spec.id);
                                if (movedDedupIt != dedupBySpecId_.end()) {
                                    for (const size_t movedEid : movedBatch.dedupEntryIds) {
                                        if (movedEid != kNoDedupEntryId &&
                                            movedEid < movedDedupIt->second.entries.size()) {
                                            movedDedupIt->second.entries[movedEid].batchIdx = oldBatchIdx;
                                        }
                                    }
                                }
                            }
                            if (targetBatchIdx == lastBatchIdx) {
                                targetBatchIdx = oldBatchIdx;
                            }
                        }
                        queuedBatches_.pop_back();
                    }

                    QueuedBatch& targetBatch = queuedBatches_[targetBatchIdx];
                    const size_t newInstIdx = targetBatch.instances.size();
                    if (targetBatch.dedupEntryIds.size() < newInstIdx) {
                        targetBatch.dedupEntryIds.resize(newInstIdx, kNoDedupEntryId);
                    }
                    targetBatch.instances.push_back(inst);
                    targetBatch.dedupEntryIds.push_back(matchEntryId);
                    if (inst.fowFadeParams[3] < kInstancedMeshFadeThreshold) {
                        ++targetBatch.fadedInstanceCount;
                        targetBatch.hasFadedInstance = true;
                    }
                    ref.batchIdx = targetBatchIdx;
                    ref.instIdx = newInstIdx;
                }
            }

            updateSpatialCell(matchEntryId, oldInst.worldMatrix.m[3][0], oldInst.worldMatrix.m[3][1]);
            instancesUploaded_ = false;
        }
    } else {
        const QueuedBatchKey targetKey{spec.id, resolvedMeshKey, mirrored};
        const auto batchIt = batchIndexByKey_.find(targetKey);
        size_t targetBatchIdx = 0u;
        if (batchIt == batchIndexByKey_.end()) {
            targetBatchIdx = queuedBatches_.size();
            batchIndexByKey_.emplace(targetKey, targetBatchIdx);
            QueuedBatch batch{};
            batch.spec = std::move(spec);
            batch.meshKey = std::move(resolvedMeshKey);
            batch.mirrored = mirrored;
            batch.mesh = mesh;
            queuedBatches_.push_back(std::move(batch));
        } else {
            targetBatchIdx = batchIt->second;
        }

        QueuedBatch& batch = queuedBatches_[targetBatchIdx];
        const size_t newInstIdx = batch.instances.size();
        const size_t newEntryId = dedup.entries.size();
        dedup.entries.push_back(DedupEntryRef{targetBatchIdx, newInstIdx});
        if (batch.dedupEntryIds.size() < newInstIdx) {
            batch.dedupEntryIds.resize(newInstIdx, kNoDedupEntryId);
        }
        batch.instances.push_back(inst);
        batch.dedupEntryIds.push_back(newEntryId);
        if (inst.fowFadeParams[3] < kInstancedMeshFadeThreshold) {
            ++batch.fadedInstanceCount;
            batch.hasFadedInstance = true;
        }
        if (hasCell) {
            dedup.xySpatialBuckets[PackDedupCellKey(cx, cy)].push_back(newEntryId);
        }
        ++totalQueuedInstances_;
        instancesUploaded_ = false;
    }

    outShouldSkip = true;
    if (drawIndex < skipDrawMask_.size()) {
        skipDrawMask_[drawIndex] = 1u;
    }
    return true;
}

// ---------------------------------------------------------------------------
// Material Texture Resolution
// ---------------------------------------------------------------------------

Dx7InstancedMeshPass::ResolvedSubmeshViews Dx7InstancedMeshPass::ResolveSubmeshViews(
    ID3D11Device* device,
    Dx7AssetManager* assetManager,
    const std::wstring& baseDir,
    const MeshOverrideSpec& spec,
    const CachedGpuMesh& mesh,
    uint32_t matIdx
) {
    ResolvedSubmeshViews out{};
    const uint32_t clampedIdx = std::min<uint32_t>(matIdx, kGlbMaxMaterials - 1u);
    const MeshOverrideSubmeshMaterial& mat = spec.materials[clampedIdx];

    if (assetManager != nullptr && !baseDir.empty()) {
        if (!mat.albedoKey.empty()) {
            TextureLoadOptions opts{};
            opts.srgb = true;
            opts.generateMips = true;
            opts.preserveAlphaCoverage = mat.alphaCutout;
            opts.alphaCoverageRef = kInstancedMeshAlphaCutoutRef;
            out.albedoSrv = assetManager->GetOrLoadTexture(device, baseDir, mat.albedoKey, opts);
        }
        if (!mat.normalKey.empty()) {
            TextureLoadOptions opts{};
            opts.srgb = false;
            opts.generateMips = true;
            opts.preserveAlphaCoverage = false;
            opts.weightMipsByAlpha = false;
            out.normalSrv = assetManager->GetOrLoadTexture(device, baseDir, mat.normalKey, opts);
            if (out.normalSrv != nullptr) {
                uint32_t nw = 0u, nh = 0u, nMips = 0u;
                DXGI_FORMAT nFmt = DXGI_FORMAT_UNKNOWN;
                if (assetManager->TryGetTextureInfo(baseDir, mat.normalKey, opts, nw, nh, nMips, nFmt)) {
                    out.normalIsBc5 = (nFmt == DXGI_FORMAT_BC5_UNORM || nFmt == DXGI_FORMAT_BC5_SNORM);
                }
            }
        }
        if (!mat.ormKey.empty()) {
            TextureLoadOptions opts{};
            opts.srgb = false;
            opts.generateMips = true;
            opts.preserveAlphaCoverage = false;
            opts.weightMipsByAlpha = false;
            out.ormSrv = assetManager->GetOrLoadTexture(device, baseDir, mat.ormKey, opts);
        }
    }

    if (out.albedoSrv == nullptr) {
        const int32_t imgIdx = mesh.materialBaseColorImageIndex[clampedIdx];
        if (imgIdx >= 0 && static_cast<size_t>(imgIdx) < mesh.embeddedTextures.size()) {
            out.albedoSrv = mesh.embeddedTextures[static_cast<size_t>(imgIdx)].srv;
        }
    }

    return out;
}

// ---------------------------------------------------------------------------
// CSM Shadow Pass (DrawIndexedInstanced into Active Cascade DSV)
// ---------------------------------------------------------------------------

void Dx7InstancedMeshPass::UnbindCsmPass(ID3D11DeviceContext* context) noexcept {
    if (!context) {
        return;
    }
    ID3D11Buffer* nullVbs[2] = {nullptr, nullptr};
    const UINT zeroStrides[2] = {0u, 0u};
    const UINT zeroOffsets[2] = {0u, 0u};
    ID3D11Buffer* nullVsCbs[2] = {nullptr, nullptr};
    ID3D11Buffer* nullMatCb = nullptr;
    ID3D11ShaderResourceView* nullSrv = nullptr;
    ID3D11SamplerState* nullSamp = nullptr;

    context->IASetVertexBuffers(0u, 2u, nullVbs, zeroStrides, zeroOffsets);
    context->IASetIndexBuffer(nullptr, DXGI_FORMAT_R32_UINT, 0u);
    context->IASetInputLayout(nullptr);
    context->VSSetConstantBuffers(0u, 2u, nullVsCbs);
    context->PSSetConstantBuffers(4u, 1u, &nullMatCb);
    context->PSSetShaderResources(0u, 1u, &nullSrv);
    context->PSSetSamplers(0u, 1u, &nullSamp);
    context->VSSetShader(nullptr, nullptr, 0u);
    context->PSSetShader(nullptr, nullptr, 0u);
}

bool Dx7InstancedMeshPass::RenderCsmPass(
    ID3D11Device* device,
    ID3D11DeviceContext* context,
    Dx7AssetManager& assetManager,
    const std::wstring& baseDir,
    const D3DMATRIX& cascadeLightViewProj,
    const float csmCameraPos[3],
    float simTimeSec,
    float windScale,
    const std::vector<BwDx7GrassBender>* submittedBenders,
    bool interactiveBenders,
    InstancedMeshStats* ioStats
) {
    if (!IsReady() || !device || !context || queuedBatches_.empty() || totalQueuedInstances_ == 0u) {
        return true;
    }

    if (!UploadQueuedInstances(device, context)) {
        return false;
    }

    if (!UploadGrassBenders(context, csmCameraPos, submittedBenders, interactiveBenders)) {
        return false;
    }

    const float clampedWind = std::clamp(std::isfinite(windScale) ? windScale : 1.0f, 0.0f, 3.0f);
    const float safeSimTime = std::isfinite(simTimeSec) ? simTimeSec : 0.0f;

    // Note: D3D11Backend::BeginCsmCascadePass binds shadowRs_ with D3D11_CULL_NONE and CSM
    // depth bias, so both det(world) > 0 and mirrored det(world) < 0 batches cast shadows
    // without backface culling or losing shadow bias.
    context->IASetInputLayout(csmInputLayout_);
    context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context->VSSetShader(csmVs_, nullptr, 0u);
    ID3D11Buffer* vsCbs[2] = {csmCb_, bendersCb_};
    context->VSSetConstantBuffers(0u, 2u, vsCbs);
    context->PSSetConstantBuffers(4u, 1u, &matCb_);
    context->PSSetSamplers(0u, 1u, &anisoSampler_);

    for (const QueuedBatch& batch : queuedBatches_) {
        if (!batch.mesh || !batch.mesh->vb || !batch.mesh->ib || batch.instances.empty()) {
            continue;
        }

        InstMeshCsmConstants csmCbData{};
        csmCbData.lightViewProj = cascadeLightViewProj;
        csmCbData.cameraPosTime[0] = (csmCameraPos && std::isfinite(csmCameraPos[0])) ? csmCameraPos[0] : 0.0f;
        csmCbData.cameraPosTime[1] = (csmCameraPos && std::isfinite(csmCameraPos[1])) ? csmCameraPos[1] : 0.0f;
        csmCbData.cameraPosTime[2] = (csmCameraPos && std::isfinite(csmCameraPos[2])) ? csmCameraPos[2] : 0.0f;
        csmCbData.cameraPosTime[3] = safeSimTime;
        csmCbData.swayParams[0] = batch.spec.swayAmplitude;
        csmCbData.swayParams[1] = batch.spec.leafFlutter;
        csmCbData.swayParams[2] = clampedWind;
        csmCbData.swayParams[3] = (batch.spec.bushBend && interactiveBenders) ? 1.0f : 0.0f;
        csmCbData.csmFlags[0] = (batch.spec.bushBend && interactiveBenders) ? kInstFrameFlagBushBend : 0u;

        {
            D3D11_MAPPED_SUBRESOURCE mapped{};
            const HRESULT hr = context->Map(csmCb_, 0u, D3D11_MAP_WRITE_DISCARD, 0u, &mapped);
            if (FAILED(hr) || !mapped.pData) {
                UnbindCsmPass(context);
                return false;
            }
            std::memcpy(mapped.pData, &csmCbData, sizeof(csmCbData));
            context->Unmap(csmCb_, 0u);
        }

        ID3D11Buffer* vbs[2] = {batch.mesh->vb, instanceVb_};
        const UINT strides[2] = {
            static_cast<UINT>(sizeof(InstancedMeshVertex)),
            static_cast<UINT>(sizeof(InstancedMeshInstance)),
        };
        const UINT offsets[2] = {0u, 0u};
        context->IASetVertexBuffers(0u, 2u, vbs, strides, offsets);
        context->IASetIndexBuffer(batch.mesh->ib, DXGI_FORMAT_R32_UINT, 0u);

        const uint32_t instCount = static_cast<uint32_t>(batch.instances.size());
        for (const GlbSubmesh& sub : batch.mesh->submeshes) {
            if (sub.indexCount == 0u) {
                continue;
            }
            const uint32_t matIdx = std::min<uint32_t>(sub.materialIndex, kGlbMaxMaterials - 1u);
            const MeshOverrideSubmeshMaterial& matSpec = batch.spec.materials[matIdx];

            if (matSpec.alphaCutout || batch.hasFadedInstance) {
                InstMeshMatConstants matCbData{};
                matCbData.foliageParams[2] = kInstancedMeshAlphaCutoutRef;
                uint32_t mf = 0u;
                ID3D11ShaderResourceView* albedoSrv = nullptr;
                if (matSpec.alphaCutout) {
                    const ResolvedSubmeshViews views = ResolveSubmeshViews(
                        device, &assetManager, baseDir, batch.spec, *batch.mesh, matIdx
                    );
                    mf |= kInstMatFlagAlphaCutout;
                    if (views.albedoSrv != nullptr) {
                        mf |= kInstMatFlagHasAlbedo;
                        albedoSrv = views.albedoSrv;
                    }
                }
                matCbData.matFlags[0] = mf;

                D3D11_MAPPED_SUBRESOURCE mapped{};
                const HRESULT hr = context->Map(matCb_, 0u, D3D11_MAP_WRITE_DISCARD, 0u, &mapped);
                if (FAILED(hr) || !mapped.pData) {
                    UnbindCsmPass(context);
                    return false;
                }
                std::memcpy(mapped.pData, &matCbData, sizeof(matCbData));
                context->Unmap(matCb_, 0u);

                context->PSSetShader(csmPs_, nullptr, 0u);
                context->PSSetShaderResources(0u, 1u, &albedoSrv);
            } else {
                ID3D11ShaderResourceView* nullSrv = nullptr;
                context->PSSetShader(nullptr, nullptr, 0u);
                context->PSSetShaderResources(0u, 1u, &nullSrv);
            }

            context->DrawIndexedInstanced(
                sub.indexCount,
                instCount,
                sub.indexOffset,
                static_cast<INT>(sub.baseVertex),
                batch.flatStartInstance
            );
        }

        if (ioStats != nullptr) {
            ++ioStats->csmBatchesRendered;
        }
    }

    UnbindCsmPass(context);
    return true;
}

// ---------------------------------------------------------------------------
// Main 3D Pass & Single-Instance Immediate Fallback
// ---------------------------------------------------------------------------

void Dx7InstancedMeshPass::UnbindMainPass(ID3D11DeviceContext* context) noexcept {
    if (!context) {
        return;
    }
    ID3D11Buffer* nullVbs[2] = {nullptr, nullptr};
    const UINT zeroStrides[2] = {0u, 0u};
    const UINT zeroOffsets[2] = {0u, 0u};
    ID3D11Buffer* nullVsCbs[2] = {nullptr, nullptr};
    ID3D11Buffer* nullPsCbs[7] = {nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr};
    ID3D11ShaderResourceView* nullPsSrvs[5] = {nullptr, nullptr, nullptr, nullptr, nullptr};
    ID3D11SamplerState* nullPsSamps[3] = {nullptr, nullptr, nullptr};

    context->IASetVertexBuffers(0u, 2u, nullVbs, zeroStrides, zeroOffsets);
    context->IASetIndexBuffer(nullptr, DXGI_FORMAT_R32_UINT, 0u);
    context->IASetInputLayout(nullptr);
    context->VSSetConstantBuffers(0u, 2u, nullVsCbs);
    context->PSSetConstantBuffers(0u, 7u, nullPsCbs);
    context->PSSetShaderResources(0u, 5u, nullPsSrvs);
    context->PSSetSamplers(0u, 3u, nullPsSamps);
    context->VSSetShader(nullptr, nullptr, 0u);
    context->PSSetShader(nullptr, nullptr, 0u);
    context->OMSetRenderTargets(0u, nullptr, nullptr);
}

bool Dx7InstancedMeshPass::DrawBatchMainPass(
    ID3D11Device* device,
    ID3D11DeviceContext* context,
    const InstancedMeshMainFrameParams& params,
    const MeshOverrideSpec& spec,
    const CachedGpuMesh& mesh,
    uint32_t startInstance,
    uint32_t instanceCount,
    bool mirrored,
    const InstMeshFrameConstants& baseFrameCb,
    InstancedMeshSubmeshFilter filter
) {
    if (!mesh.vb || !mesh.ib || mesh.submeshes.empty() || instanceCount == 0u) {
        return true;
    }
    if (!BatchHasMatchingSubmesh(spec, mesh.submeshes, filter)) {
        return true;
    }

    const float clampedWind = std::clamp(std::isfinite(params.windScale) ? params.windScale : 1.0f, 0.0f, 3.0f);
    const bool useBushBend = spec.bushBend && params.interactiveBenders;

    InstMeshFrameConstants frameCb = baseFrameCb;
    frameCb.swayParams[0] = spec.swayAmplitude;
    frameCb.swayParams[1] = spec.leafFlutter;
    frameCb.swayParams[2] = clampedWind;
    frameCb.swayParams[3] = useBushBend ? 1.0f : 0.0f;
    if (useBushBend) {
        frameCb.flags[0] |= kInstFrameFlagBushBend;
    }

    {
        D3D11_MAPPED_SUBRESOURCE mapped{};
        const HRESULT hr = context->Map(frameCb_, 0u, D3D11_MAP_WRITE_DISCARD, 0u, &mapped);
        if (FAILED(hr) || !mapped.pData) {
            return false;
        }
        std::memcpy(mapped.pData, &frameCb, sizeof(frameCb));
        context->Unmap(frameCb_, 0u);
    }

    const float blendFactor[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    context->OMSetBlendState(opaqueBs_, blendFactor, 0xFFFFFFFFu);

    ID3D11Buffer* vbs[2] = {mesh.vb, instanceVb_};
    const UINT strides[2] = {
        static_cast<UINT>(sizeof(InstancedMeshVertex)),
        static_cast<UINT>(sizeof(InstancedMeshInstance)),
    };
    const UINT offsets[2] = {0u, 0u};
    context->IASetVertexBuffers(0u, 2u, vbs, strides, offsets);
    context->IASetIndexBuffer(mesh.ib, DXGI_FORMAT_R32_UINT, 0u);

    const bool baseFrontCcw = ShouldUseFrontCounterClockwiseForGlb(baseFrameCb.viewProj);
    const bool useFrontCcw = mirrored ? !baseFrontCcw : baseFrontCcw;

    for (const GlbSubmesh& sub : mesh.submeshes) {
        if (sub.indexCount == 0u) {
            continue;
        }
        const uint32_t matIdx = std::min<uint32_t>(sub.materialIndex, kGlbMaxMaterials - 1u);
        const MeshOverrideSubmeshMaterial& matSpec = spec.materials[matIdx];
        if (!SubmeshMatchesFilter(matSpec.foliage, filter)) {
            continue;
        }
        const ResolvedSubmeshViews views = ResolveSubmeshViews(
            device, params.assetManager, params.baseDir, spec, mesh, matIdx
        );

        InstMeshMatConstants matCbData{};
        matCbData.matParams[0] = matSpec.normalStrength;
        matCbData.matParams[1] = matSpec.roughScale;
        matCbData.matParams[2] = matSpec.metalScale;
        matCbData.matParams[3] = matSpec.aoStrength;

        matCbData.foliageParams[0] = matSpec.sssStrength;
        matCbData.foliageParams[1] = spec.snowAmount;
        matCbData.foliageParams[2] = kInstancedMeshAlphaCutoutRef;
        matCbData.foliageParams[3] = 0.0f;

        uint32_t mf = 0u;
        if (views.albedoSrv != nullptr) mf |= kInstMatFlagHasAlbedo;
        if (views.normalSrv != nullptr) mf |= kInstMatFlagHasNormal;
        if (views.ormSrv != nullptr)    mf |= kInstMatFlagHasOrm;
        if (views.normalIsBc5)          mf |= kInstMatFlagBc5Normal;
        if (matSpec.foliage)            mf |= kInstMatFlagFoliage;
        if (matSpec.alphaCutout)        mf |= kInstMatFlagAlphaCutout;
        matCbData.matFlags[0] = mf;

        {
            D3D11_MAPPED_SUBRESOURCE mapped{};
            const HRESULT hr = context->Map(matCb_, 0u, D3D11_MAP_WRITE_DISCARD, 0u, &mapped);
            if (FAILED(hr) || !mapped.pData) {
                return false;
            }
            std::memcpy(mapped.pData, &matCbData, sizeof(matCbData));
            context->Unmap(matCb_, 0u);
        }

        ID3D11RasterizerState* rs = matSpec.foliage
            ? (useFrontCcw ? rsFoliageCcw_ : rsFoliageCw_)
            : (useFrontCcw ? rsOpaqueCcw_ : rsOpaqueCw_);
        context->RSSetState(rs);

        // Bind t0 (Albedo), t3 (Normal), t4 (ORM); t2 (CSM) remains bound across submeshes.
        context->PSSetShaderResources(0u, 1u, &views.albedoSrv);
        ID3D11ShaderResourceView* pbrSrvs[2] = {views.normalSrv, views.ormSrv};
        context->PSSetShaderResources(3u, 2u, pbrSrvs);

        context->DrawIndexedInstanced(
            sub.indexCount,
            instanceCount,
            sub.indexOffset,
            static_cast<INT>(sub.baseVertex),
            startInstance
        );
    }

    return true;
}

bool Dx7InstancedMeshPass::RenderMainPass(
    ID3D11Device* device,
    ID3D11DeviceContext* context,
    const InstancedMeshMainFrameParams& params,
    ID3D11Buffer* csmCb,
    ID3D11ShaderResourceView* csmSrv,
    ID3D11SamplerState* csmCmpSampler,
    ID3D11Buffer* dynLightsCb,
    InstancedMeshStats* ioStats,
    ID3D11Buffer* rotorShadowCb
) {
    return RenderMainPass(
        device,
        context,
        params,
        csmCb,
        csmSrv,
        csmCmpSampler,
        dynLightsCb,
        ioStats,
        params.submeshFilter,
        rotorShadowCb
    );
}

bool Dx7InstancedMeshPass::RenderMainPass(
    ID3D11Device* device,
    ID3D11DeviceContext* context,
    const InstancedMeshMainFrameParams& params,
    ID3D11Buffer* csmCb,
    ID3D11ShaderResourceView* csmSrv,
    ID3D11SamplerState* csmCmpSampler,
    ID3D11Buffer* dynLightsCb,
    InstancedMeshStats* ioStats,
    InstancedMeshSubmeshFilter filter,
    ID3D11Buffer* rotorShadowCb
) {
    if (!IsReady() || !device || !context || !params.targetRtv ||
        queuedBatches_.empty() || totalQueuedInstances_ == 0u) {
        return false;
    }
    if (params.viewport.dwWidth == 0u || params.viewport.dwHeight == 0u) {
        return false;
    }
    if (!HasQueuedSubmeshesForFilter(filter)) {
        return false;
    }

    if (!UploadQueuedInstances(device, context)) {
        return false;
    }
    if (!UploadGrassBenders(context, params.cameraWorldPos, params.submittedBenders, params.interactiveBenders)) {
        return false;
    }

    InstancedMeshMainFrameParams effParams = params;
    effParams.submeshFilter = filter;
    const bool bindCsm = params.csmActive && csmCb != nullptr && csmSrv != nullptr && csmCmpSampler != nullptr;
    effParams.csmActive = bindCsm;
    effParams.dynamicLightsActive = params.dynamicLightsActive && dynLightsCb != nullptr;
    const InstMeshFrameConstants baseFrameCb = BuildBaseFrameConstants(effParams);

    D3D11_VIEWPORT vp{};
    vp.TopLeftX = static_cast<float>(params.viewport.dwX);
    vp.TopLeftY = static_cast<float>(params.viewport.dwY);
    vp.Width = static_cast<float>(params.viewport.dwWidth);
    vp.Height = static_cast<float>(params.viewport.dwHeight);
    vp.MinDepth = params.viewport.dvMinZ;
    vp.MaxDepth = params.viewport.dvMaxZ;

    context->OMSetRenderTargets(1u, &params.targetRtv, params.targetDsv);
    context->RSSetViewports(1u, &vp);
    context->OMSetDepthStencilState(dss_, 0u);
    context->IASetInputLayout(mainInputLayout_);
    context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);

    context->VSSetShader(mainVs_, nullptr, 0u);
    context->PSSetShader(mainPs_, nullptr, 0u);

    ID3D11Buffer* vsCbs[2] = {frameCb_, bendersCb_};
    context->VSSetConstantBuffers(0u, 2u, vsCbs);

    ID3D11Buffer* psCbs[7] = {frameCb_, nullptr, csmCb, dynLightsCb, matCb_, nullptr, rotorShadowCb};
    context->PSSetConstantBuffers(0u, 7u, psCbs);

    ID3D11SamplerState* psSamps[3] = {anisoSampler_, nullptr, bindCsm ? csmCmpSampler : nullptr};
    context->PSSetSamplers(0u, 3u, psSamps);

    ID3D11ShaderResourceView* csmSrvBind = bindCsm ? csmSrv : nullptr;
    context->PSSetShaderResources(2u, 1u, &csmSrvBind);

    bool drewAny = false;
    for (QueuedBatch& batch : queuedBatches_) {
        if (!batch.mesh || !batch.mesh->vb || !batch.mesh->ib || batch.instances.empty()) {
            continue;
        }
        if (!BatchHasMatchingSubmesh(batch.spec, batch.mesh->submeshes, filter)) {
            continue;
        }
        const uint32_t instCount = static_cast<uint32_t>(batch.instances.size());
        if (!DrawBatchMainPass(
                device,
                context,
                effParams,
                batch.spec,
                *batch.mesh,
                batch.flatStartInstance,
                instCount,
                batch.mirrored,
                baseFrameCb,
                filter)) {
            UnbindMainPass(context);
            return false;
        }
        drewAny = true;
        if (ioStats != nullptr && !batch.mainStatsCounted) {
            batch.mainStatsCounted = true;
            ++ioStats->mainBatchesRendered;
            ioStats->instancesRendered += instCount;
        }
    }

    UnbindMainPass(context);
    return drewAny;
}

bool Dx7InstancedMeshPass::RenderSingleImmediate(
    ID3D11Device* device,
    ID3D11DeviceContext* context,
    const InstancedMeshMainFrameParams& params,
    uint32_t modelTagHash,
    std::string_view textureKey,
    std::string_view biome,
    const D3DMATRIX& stateWorld,
    const float fowRgb[3],
    float fadeAlpha,
    const NormalizedFfpVertex* recordedVerts,
    uint32_t recordedVertCount,
    ID3D11Buffer* csmCb,
    ID3D11ShaderResourceView* csmSrv,
    ID3D11SamplerState* csmCmpSampler,
    ID3D11Buffer* dynLightsCb,
    bool& outShouldSkip,
    InstancedMeshStats* ioStats,
    ID3D11Buffer* rotorShadowCb
) {
    outShouldSkip = false;
    if (!IsReady() || !device || !context || !params.targetRtv || modelTagHash == 0u) {
        return false;
    }
    if (params.viewport.dwWidth == 0u || params.viewport.dwHeight == 0u) {
        return false;
    }

    MeshOverrideSpec spec{};
    if (!registry_.Lookup(params.baseDir, modelTagHash, textureKey, biome, spec)) {
        return false;
    }

    if (spec.action == MeshOverrideAction::Hide) {
        outShouldSkip = true;
        if (ioStats != nullptr) {
            ++ioStats->drawsHidden;
        }
        return true;
    }

    const float baseZCm = ComputeOverrideBaseZCm(spec, recordedVerts, recordedVertCount);
    float worldBaseXM = 0.0f;
    float worldBaseYM = 0.0f;
    ComputeWorldBaseXYMeters(stateWorld, baseZCm, worldBaseXM, worldBaseYM);
    const InstanceVariation variation = ComputeInstanceVariation(spec, worldBaseXM, worldBaseYM);

    const uint8_t alphaCutoutMask = ComputeMaterialAlphaCutoutMask(spec);
    std::string resolvedMeshKey;
    const CachedGpuMesh* mesh = ResolveVariantGpuMesh(
        device, params.baseDir, spec, variation.variantIndex, alphaCutoutMask, resolvedMeshKey
    );
    if (!mesh || !mesh->vb || !mesh->ib || mesh->submeshes.empty()) {
        return false;
    }

    if (!EnsureInstanceBuffer(device, 1u)) {
        return false;
    }

    const InstancedMeshInstance inst = BuildInstanceData(
        spec, stateWorld, fowRgb, fadeAlpha, recordedVerts, recordedVertCount, baseZCm, variation
    );
    const bool mirrored = IsMirroredWorldMatrix(inst.worldMatrix);

    {
        D3D11_MAPPED_SUBRESOURCE mapped{};
        const HRESULT hr = context->Map(instanceVb_, 0u, D3D11_MAP_WRITE_DISCARD, 0u, &mapped);
        if (FAILED(hr) || !mapped.pData) {
            return false;
        }
        std::memcpy(mapped.pData, &inst, sizeof(inst));
        context->Unmap(instanceVb_, 0u);
        instancesUploaded_ = false;
        ++instanceBufferUploadCount_;
    }

    if (!UploadGrassBenders(context, params.cameraWorldPos, params.submittedBenders, params.interactiveBenders)) {
        return false;
    }

    InstancedMeshMainFrameParams effParams = params;
    const bool bindCsm = params.csmActive && csmCb != nullptr && csmSrv != nullptr && csmCmpSampler != nullptr;
    effParams.csmActive = bindCsm;
    effParams.dynamicLightsActive = params.dynamicLightsActive && dynLightsCb != nullptr;
    const InstMeshFrameConstants baseFrameCb = BuildBaseFrameConstants(effParams);

    D3D11_VIEWPORT vp{};
    vp.TopLeftX = static_cast<float>(params.viewport.dwX);
    vp.TopLeftY = static_cast<float>(params.viewport.dwY);
    vp.Width = static_cast<float>(params.viewport.dwWidth);
    vp.Height = static_cast<float>(params.viewport.dwHeight);
    vp.MinDepth = params.viewport.dvMinZ;
    vp.MaxDepth = params.viewport.dvMaxZ;

    context->OMSetRenderTargets(1u, &params.targetRtv, params.targetDsv);
    context->RSSetViewports(1u, &vp);
    context->OMSetDepthStencilState(dss_, 0u);
    context->IASetInputLayout(mainInputLayout_);
    context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);

    context->VSSetShader(mainVs_, nullptr, 0u);
    context->PSSetShader(mainPs_, nullptr, 0u);

    ID3D11Buffer* vsCbs[2] = {frameCb_, bendersCb_};
    context->VSSetConstantBuffers(0u, 2u, vsCbs);

    ID3D11Buffer* psCbs[7] = {frameCb_, nullptr, csmCb, dynLightsCb, matCb_, nullptr, rotorShadowCb};
    context->PSSetConstantBuffers(0u, 7u, psCbs);

    ID3D11SamplerState* psSamps[3] = {anisoSampler_, nullptr, bindCsm ? csmCmpSampler : nullptr};
    context->PSSetSamplers(0u, 3u, psSamps);

    ID3D11ShaderResourceView* csmSrvBind = bindCsm ? csmSrv : nullptr;
    context->PSSetShaderResources(2u, 1u, &csmSrvBind);

    const bool ok = DrawBatchMainPass(
        device,
        context,
        effParams,
        spec,
        *mesh,
        0u,
        1u,
        mirrored,
        baseFrameCb
    );

    UnbindMainPass(context);
    if (!ok) {
        return false;
    }

    outShouldSkip = true;
    if (ioStats != nullptr) {
        ++ioStats->mainBatchesRendered;
        ++ioStats->instancesRendered;
    }
    return true;
}

} // namespace bw::dx7
