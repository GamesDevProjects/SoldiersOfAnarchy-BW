#include "dx7/dx7_skinned_char.h"

#include "common/bw_logger.h"
#include "dx7/dx7_instanced_mesh.h"
#include "dx7/dx7_state.h"

#include <d3dcompiler.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <mutex>

namespace bw::dx7 {

namespace {

template <typename T>
void SafeReleaseChar(T*& ptr) noexcept {
    if (ptr) {
        ptr->Release();
        ptr = nullptr;
    }
}

bool SameFileTimeChar(const FILETIME& a, const FILETIME& b) noexcept {
    return a.dwLowDateTime == b.dwLowDateTime && a.dwHighDateTime == b.dwHighDateTime;
}

bool QueryFileMetaChar(const std::wstring& path, FILETIME& outWrite, uint64_t& outSize) noexcept {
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

bool AllFiniteMatrix16(const float m[16]) noexcept {
    for (int i = 0; i < 16; ++i) {
        if (!std::isfinite(m[i])) {
            return false;
        }
    }
    return true;
}

bool CompileSkinnedCharShaderBytecode(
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
        "bw_dx7_skinned_char.hlsl",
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
                "D3DCompile(bw_dx7_skinned_char.hlsl:%s, %s) failed (hr=0x%08X): %s",
                entryPoint,
                profile,
                static_cast<unsigned>(hr),
                static_cast<const char*>(errBlob->GetBufferPointer())
            );
        } else {
            BW_LOG_ERROR(
                "D3DCompile(bw_dx7_skinned_char.hlsl:%s, %s) failed (hr=0x%08X)",
                entryPoint,
                profile,
                static_cast<unsigned>(hr)
            );
        }
        SafeReleaseChar(errBlob);
        SafeReleaseChar(codeBlob);
        return false;
    }

    SafeReleaseChar(errBlob);
    const auto* rawBytes = static_cast<const uint8_t*>(codeBlob->GetBufferPointer());
    outBytecode.assign(rawBytes, rawBytes + codeBlob->GetBufferSize());
    SafeReleaseChar(codeBlob);

    {
        std::lock_guard<std::mutex> lock(s_cacheMutex);
        s_bytecodeCache.emplace(std::move(cacheKey), outBytecode);
    }
    return true;
}

SkinnedCharFrameConstants BuildSkinnedFrameConstants(const SkinnedCharMainFrameParams& params) noexcept {
    SkinnedCharFrameConstants cb{};
    cb.viewProj = MultiplyD3DMatrix(params.view, params.proj);
    cb.view = params.view;

    cb.cameraPos[0] = std::isfinite(params.cameraWorldPos[0]) ? params.cameraWorldPos[0] : 0.0f;
    cb.cameraPos[1] = std::isfinite(params.cameraWorldPos[1]) ? params.cameraWorldPos[1] : 0.0f;
    cb.cameraPos[2] = std::isfinite(params.cameraWorldPos[2]) ? params.cameraWorldPos[2] : 0.0f;
    cb.cameraPos[3] = 0.0f;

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
    if (params.csmActive)                          frameFlags |= kSkinnedFrameFlagCsmActive;
    if (params.dynamicLightsActive)                frameFlags |= kSkinnedFrameFlagDynamicLights;
    if (params.fogEnable && params.fogMode != 0u)  frameFlags |= kSkinnedFrameFlagFogEnable;
    if (params.rangeFog)                           frameFlags |= kSkinnedFrameFlagRangeFog;

    cb.flags[0] = frameFlags;
    cb.flags[1] = params.fogMode;
    cb.flags[2] = 0u;
    cb.flags[3] = 0u;
    return cb;
}

void UnpackTintRgb(uint32_t tintRgb, float outRgb[3]) noexcept {
    if (tintRgb == 0u || (tintRgb & 0x00FFFFFFu) == 0x00FFFFFFu) {
        outRgb[0] = 1.0f;
        outRgb[1] = 1.0f;
        outRgb[2] = 1.0f;
        return;
    }
    outRgb[0] = static_cast<float>((tintRgb >> 16u) & 0xFFu) / 255.0f;
    outRgb[1] = static_cast<float>((tintRgb >> 8u) & 0xFFu) / 255.0f;
    outRgb[2] = static_cast<float>(tintRgb & 0xFFu) / 255.0f;
}

struct AttachmentSlotBinding {
    uint32_t flagBit = 0u;
    const std::string CharRigManifestEntry::* pathMember = nullptr;
    uint32_t materialSlot = 0u;
    bool twoSided = false;
};

constexpr AttachmentSlotBinding kAttachmentBindings[] = {
    {BW_CHAR_ATTACH_BERET,    &CharRigManifestEntry::attachBeretPath,    static_cast<uint32_t>(BwCharMaterialSlot::Beret),    false},
    {BW_CHAR_ATTACH_NVG,      &CharRigManifestEntry::attachNvgPath,      static_cast<uint32_t>(BwCharMaterialSlot::Nvg),      false},
    {BW_CHAR_ATTACH_LONGHAIR, &CharRigManifestEntry::attachLonghairPath, static_cast<uint32_t>(BwCharMaterialSlot::LongHair), true},
    {BW_CHAR_ATTACH_BEARD,    &CharRigManifestEntry::attachBeardPath,    static_cast<uint32_t>(BwCharMaterialSlot::Beard),    true},
    {BW_CHAR_ATTACH_COWL,     &CharRigManifestEntry::attachCowlPath,     static_cast<uint32_t>(BwCharMaterialSlot::Cowl),     true},
    {BW_CHAR_ATTACH_COAT,     &CharRigManifestEntry::attachCoatPath,     static_cast<uint32_t>(BwCharMaterialSlot::Coat),     true},
    {BW_CHAR_ATTACH_GLASSES,  &CharRigManifestEntry::attachGlassesPath,  static_cast<uint32_t>(BwCharMaterialSlot::Glasses),  false},
};

} // namespace

double ComputeUpper3x3Det(const D3DMATRIX& m) noexcept {
    const double a00 = static_cast<double>(m.m[0][0]);
    const double a01 = static_cast<double>(m.m[0][1]);
    const double a02 = static_cast<double>(m.m[0][2]);

    const double a10 = static_cast<double>(m.m[1][0]);
    const double a11 = static_cast<double>(m.m[1][1]);
    const double a12 = static_cast<double>(m.m[1][2]);

    const double a20 = static_cast<double>(m.m[2][0]);
    const double a21 = static_cast<double>(m.m[2][1]);
    const double a22 = static_cast<double>(m.m[2][2]);

    return a00 * (a11 * a22 - a12 * a21)
         - a01 * (a10 * a22 - a12 * a20)
         + a02 * (a10 * a21 - a11 * a20);
}

bool ShouldUseFrontCounterClockwiseForChar(
    const D3DMATRIX& charWorld,
    const D3DMATRIX& viewProj
) noexcept {
    const bool useViewProjCcw = ShouldUseFrontCounterClockwiseForGlb(viewProj);
    const double worldDet = ComputeUpper3x3Det(charWorld);
    const bool worldMirrored = std::isfinite(worldDet) && (worldDet < 0.0);
    return worldMirrored ? !useViewProjCcw : useViewProjCcw;
}

// ---------------------------------------------------------------------------
// CachedSkinnedGpuMesh
// ---------------------------------------------------------------------------

void Dx7SkinnedCharPass::CachedSkinnedGpuMesh::ReleaseGpu() noexcept {
    SafeReleaseChar(ib);
    SafeReleaseChar(vb);
    cpuMesh = BwSkinnedMesh{};
}

// ---------------------------------------------------------------------------
// Lifecycle
// ---------------------------------------------------------------------------

bool Dx7SkinnedCharPass::Initialize(ID3D11Device* device, D3D_FEATURE_LEVEL featureLevel) {
    ReleaseGpuResources();
    if (!device) {
        return false;
    }

    static constexpr D3D_SHADER_MACRO kMainVsDefines[] = {
        {"BW_SKINNED_CHAR_SHADER", "1"},
        {nullptr, nullptr},
    };
    static constexpr D3D_SHADER_MACRO kShadowVsDefines[] = {
        {"BW_SKINNED_CHAR_SHADER", "1"},
        {"BW_SKINNED_CHAR_SHADOW", "1"},
        {nullptr, nullptr},
    };
    static constexpr D3D_SHADER_MACRO kShadowPsDefines[] = {
        {"BW_SKINNED_CHAR_SHADER", "1"},
        {"BW_SKINNED_CHAR_SHADOW", "1"},
        {"BW_SKINNED_CHAR_PS", "1"},
        {nullptr, nullptr},
    };
    static constexpr D3D_SHADER_MACRO kMainPs101Defines[] = {
        {"BW_SKINNED_CHAR_SHADER", "1"},
        {"BW_SKINNED_CHAR_PS", "1"},
        {nullptr, nullptr},
    };
    static constexpr D3D_SHADER_MACRO kMainPs100Defines[] = {
        {"BW_SKINNED_CHAR_SHADER", "1"},
        {"BW_SKINNED_CHAR_PS", "1"},
        {"BW_NO_TEX2DARRAY_CMP", "1"},
        {nullptr, nullptr},
    };

    const bool supportsPs41 = (featureLevel >= D3D_FEATURE_LEVEL_10_1);

    std::vector<uint8_t> mainVsBytes;
    std::vector<uint8_t> shadowVsBytes;
    std::vector<uint8_t> shadowPsBytes;
    std::vector<uint8_t> mainPsBytes;

    if (!CompileSkinnedCharShaderBytecode("SkinnedCharVSMain", "vs_4_0", kMainVsDefines, mainVsBytes) ||
        !CompileSkinnedCharShaderBytecode("SkinnedCharShadowVSMain", "vs_4_0", kShadowVsDefines, shadowVsBytes) ||
        !CompileSkinnedCharShaderBytecode("SkinnedCharShadowPSMain", "ps_4_0", kShadowPsDefines, shadowPsBytes) ||
        !CompileSkinnedCharShaderBytecode(
            "SkinnedCharPSMain",
            supportsPs41 ? "ps_4_1" : "ps_4_0",
            supportsPs41 ? kMainPs101Defines : kMainPs100Defines,
            mainPsBytes)) {
        return false;
    }

    HRESULT hr = device->CreateVertexShader(
        mainVsBytes.data(), mainVsBytes.size(), nullptr, &mainVs_);
    if (FAILED(hr) || !mainVs_) {
        BW_LOG_ERROR("Dx7SkinnedCharPass CreateVertexShader(Main) failed (hr=0x%08X)", static_cast<unsigned>(hr));
        ReleaseGpuResources();
        return false;
    }

    hr = device->CreateInputLayout(
        kSkinnedCharInputElements,
        kSkinnedCharInputElementCount,
        mainVsBytes.data(),
        mainVsBytes.size(),
        &mainInputLayout_
    );
    if (FAILED(hr) || !mainInputLayout_) {
        BW_LOG_ERROR("Dx7SkinnedCharPass CreateInputLayout(Main) failed (hr=0x%08X)", static_cast<unsigned>(hr));
        ReleaseGpuResources();
        return false;
    }

    hr = device->CreatePixelShader(
        mainPsBytes.data(), mainPsBytes.size(), nullptr, &mainPs_);
    if (FAILED(hr) || !mainPs_) {
        BW_LOG_ERROR("Dx7SkinnedCharPass CreatePixelShader(Main) failed (hr=0x%08X)", static_cast<unsigned>(hr));
        ReleaseGpuResources();
        return false;
    }

    hr = device->CreateVertexShader(
        shadowVsBytes.data(), shadowVsBytes.size(), nullptr, &shadowVs_);
    if (FAILED(hr) || !shadowVs_) {
        BW_LOG_ERROR("Dx7SkinnedCharPass CreateVertexShader(Shadow) failed (hr=0x%08X)", static_cast<unsigned>(hr));
        ReleaseGpuResources();
        return false;
    }

    hr = device->CreatePixelShader(
        shadowPsBytes.data(), shadowPsBytes.size(), nullptr, &shadowPs_);
    if (FAILED(hr) || !shadowPs_) {
        BW_LOG_ERROR("Dx7SkinnedCharPass CreatePixelShader(Shadow) failed (hr=0x%08X)", static_cast<unsigned>(hr));
        ReleaseGpuResources();
        return false;
    }

    hr = device->CreateInputLayout(
        kSkinnedCharInputElements,
        kSkinnedCharInputElementCount,
        shadowVsBytes.data(),
        shadowVsBytes.size(),
        &shadowInputLayout_
    );
    if (FAILED(hr) || !shadowInputLayout_) {
        BW_LOG_ERROR("Dx7SkinnedCharPass CreateInputLayout(Shadow) failed (hr=0x%08X)", static_cast<unsigned>(hr));
        ReleaseGpuResources();
        return false;
    }

    D3D11_BUFFER_DESC cbDesc{};
    cbDesc.Usage = D3D11_USAGE_DYNAMIC;
    cbDesc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    cbDesc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;

    cbDesc.ByteWidth = sizeof(SkinnedCharFrameConstants);
    hr = device->CreateBuffer(&cbDesc, nullptr, &frameCb_);
    if (FAILED(hr) || !frameCb_) {
        ReleaseGpuResources();
        return false;
    }

    cbDesc.ByteWidth = sizeof(SkinnedCharShadowConstants);
    hr = device->CreateBuffer(&cbDesc, nullptr, &shadowCb_);
    if (FAILED(hr) || !shadowCb_) {
        ReleaseGpuResources();
        return false;
    }

    cbDesc.ByteWidth = sizeof(SkinnedCharBonePaletteConstants);
    hr = device->CreateBuffer(&cbDesc, nullptr, &bonePaletteCb_);
    if (FAILED(hr) || !bonePaletteCb_) {
        ReleaseGpuResources();
        return false;
    }

    cbDesc.ByteWidth = sizeof(SkinnedCharObjectConstants);
    hr = device->CreateBuffer(&cbDesc, nullptr, &objectCb_);
    if (FAILED(hr) || !objectCb_) {
        ReleaseGpuResources();
        return false;
    }

    cbDesc.ByteWidth = sizeof(SkinnedCharMatConstants);
    hr = device->CreateBuffer(&cbDesc, nullptr, &matCb_);
    if (FAILED(hr) || !matCb_) {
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
        ReleaseGpuResources();
        return false;
    }

    rsDesc.FrontCounterClockwise = TRUE;
    hr = device->CreateRasterizerState(&rsDesc, &rsOpaqueCcw_);
    if (FAILED(hr) || !rsOpaqueCcw_) {
        ReleaseGpuResources();
        return false;
    }

    rsDesc.CullMode = D3D11_CULL_NONE;
    rsDesc.FrontCounterClockwise = FALSE;
    hr = device->CreateRasterizerState(&rsDesc, &rsTwoSided_);
    if (FAILED(hr) || !rsTwoSided_) {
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
        ReleaseGpuResources();
        return false;
    }

    D3D11_BLEND_DESC opaqueBsDesc{};
    opaqueBsDesc.RenderTarget[0].BlendEnable = FALSE;
    opaqueBsDesc.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    hr = device->CreateBlendState(&opaqueBsDesc, &opaqueBs_);
    if (FAILED(hr) || !opaqueBs_) {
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
        ReleaseGpuResources();
        return false;
    }

    ownerDevice_ = device;
    return true;
}

void Dx7SkinnedCharPass::ReleaseCachedMeshesAndAnims() noexcept {
    for (auto& [_, entry] : meshCache_) {
        entry.ReleaseGpu();
    }
    meshCache_.clear();
    missingMeshProbes_.clear();
    animBankCache_.clear();
    missingAnimProbes_.clear();
}

void Dx7SkinnedCharPass::ReleaseGpuResources() noexcept {
    ClearAssetCache();

    SafeReleaseChar(anisoSampler_);
    SafeReleaseChar(opaqueBs_);
    SafeReleaseChar(dss_);
    SafeReleaseChar(rsTwoSided_);
    SafeReleaseChar(rsOpaqueCcw_);
    SafeReleaseChar(rsOpaqueCw_);
    SafeReleaseChar(matCb_);
    SafeReleaseChar(objectCb_);
    SafeReleaseChar(bonePaletteCb_);
    SafeReleaseChar(shadowCb_);
    SafeReleaseChar(frameCb_);
    SafeReleaseChar(shadowInputLayout_);
    SafeReleaseChar(mainInputLayout_);
    SafeReleaseChar(shadowPs_);
    SafeReleaseChar(shadowVs_);
    SafeReleaseChar(mainPs_);
    SafeReleaseChar(mainVs_);

    ownerDevice_ = nullptr;
    queuedChars_.clear();
    queuedChars_.shrink_to_fit();
}

void Dx7SkinnedCharPass::Shutdown() noexcept {
    ReleaseGpuResources();
    manifest_.Reset();
    manifestBaseDir_.clear();
}

void Dx7SkinnedCharPass::ResetRegistry() noexcept {
    ClearAssetCache();
    manifest_.Reset();
    manifestBaseDir_.clear();
}

void Dx7SkinnedCharPass::ClearAssetCache() noexcept {
    ClearFrameQueue();
    ReleaseCachedMeshesAndAnims();
    poseEvaluator_.Reset();
    evalClockSec_ = 0.0;
    frameClockAdvanced_ = false;
}

void Dx7SkinnedCharPass::BeginFrame() noexcept {
    queuedChars_.clear();
    frameClockAdvanced_ = false;
}

void Dx7SkinnedCharPass::ClearFrameQueue() noexcept {
    queuedChars_.clear();
    frameClockAdvanced_ = false;
}

// ---------------------------------------------------------------------------
// Manifest & Lazy GPU Mesh / Animation Bank Caching
// ---------------------------------------------------------------------------

bool Dx7SkinnedCharPass::EnsureManifestLoaded(const std::wstring& baseDir) {
    if (baseDir.empty()) {
        return false;
    }
    if (manifestBaseDir_ != baseDir) {
        ReleaseCachedMeshesAndAnims();
        poseEvaluator_.Reset();
        manifestBaseDir_ = baseDir;
        (void)manifest_.LoadFromBaseDir(baseDir);
    } else {
        (void)manifest_.ReloadIfChangedThrottled(GetTickCount64());
    }
    return manifest_.IsEnabled();
}

bool Dx7SkinnedCharPass::IsManifestEnabledOrQueued(const std::wstring& baseDir) {
    if (!queuedChars_.empty()) {
        return true;
    }
    return EnsureManifestLoaded(baseDir);
}

const Dx7SkinnedCharPass::CachedSkinnedGpuMesh* Dx7SkinnedCharPass::GetOrLoadGpuMesh(
    ID3D11Device* device,
    const std::wstring& baseDir,
    const std::string& relPath
) {
    if (!device || baseDir.empty() || relPath.empty()) {
        return nullptr;
    }

    if (ownerDevice_ != nullptr && ownerDevice_ != device) {
        ReleaseCachedMeshesAndAnims();
        ownerDevice_ = device;
    }

    const uint64_t nowTick = GetTickCount64();
    const AssetCacheKey key{baseDir, relPath};

    std::wstring resolvedPath;
    FILETIME writeTime{};
    uint64_t fileSize = 0u;

    auto it = meshCache_.find(key);
    if (it != meshCache_.end()) {
        CachedSkinnedGpuMesh& existing = it->second;
        if (nowTick >= existing.lastProbeTickMs &&
            (nowTick - existing.lastProbeTickMs) < kCharManifestHotReloadIntervalMs) {
            return existing.failed ? nullptr : &existing;
        }
        existing.lastProbeTickMs = nowTick;

        resolvedPath = ResolveAssetPath(baseDir, relPath);
        if (resolvedPath.empty() || !QueryFileMetaChar(resolvedPath, writeTime, fileSize)) {
            existing.ReleaseGpu();
            existing.lastWriteTime = {};
            existing.fileSize = 0u;
            existing.failed = true;
            return nullptr;
        }
        if (SameFileTimeChar(existing.lastWriteTime, writeTime) &&
            existing.fileSize == fileSize) {
            if (!existing.failed && existing.vb != nullptr && existing.ib != nullptr) {
                return &existing;
            }
            if (existing.failed) {
                return nullptr;
            }
        }
        existing.ReleaseGpu();
    } else {
        const auto missIt = missingMeshProbes_.find(key);
        if (missIt != missingMeshProbes_.end() &&
            nowTick >= missIt->second &&
            (nowTick - missIt->second) < kCharManifestHotReloadIntervalMs) {
            return nullptr;
        }

        resolvedPath = ResolveAssetPath(baseDir, relPath);
        if (resolvedPath.empty() || !QueryFileMetaChar(resolvedPath, writeTime, fileSize)) {
            missingMeshProbes_[key] = nowTick;
            return nullptr;
        }
        if (missIt != missingMeshProbes_.end()) {
            missingMeshProbes_.erase(missIt);
        }
    }

    CachedSkinnedGpuMesh& slot = meshCache_[key];
    slot.ReleaseGpu();
    slot.lastProbeTickMs = nowTick;
    slot.lastWriteTime = writeTime;
    slot.fileSize = fileSize;
    slot.failed = true;

    BwSkinnedMesh parsed{};
    std::string err;
    if (!LoadBwSkinnedMeshFromFile(resolvedPath, parsed, &err) ||
        parsed.vertices.empty() ||
        parsed.indices.empty() ||
        parsed.submeshes.empty() ||
        parsed.bones.empty()) {
        BW_LOG_WARN(
            "Dx7SkinnedCharPass: failed to load '%s': %s",
            relPath.c_str(),
            err.empty() ? "invalid bwmesh data" : err.c_str()
        );
        return nullptr;
    }

    D3D11_BUFFER_DESC vbDesc{};
    vbDesc.ByteWidth = static_cast<UINT>(parsed.vertices.size() * sizeof(BwSkinnedVertex));
    vbDesc.Usage = D3D11_USAGE_IMMUTABLE;
    vbDesc.BindFlags = D3D11_BIND_VERTEX_BUFFER;
    D3D11_SUBRESOURCE_DATA vbInit{};
    vbInit.pSysMem = parsed.vertices.data();
    HRESULT hr = device->CreateBuffer(&vbDesc, &vbInit, &slot.vb);
    if (FAILED(hr) || !slot.vb) {
        slot.ReleaseGpu();
        return nullptr;
    }

    D3D11_BUFFER_DESC ibDesc{};
    ibDesc.ByteWidth = static_cast<UINT>(parsed.indices.size() * sizeof(uint32_t));
    ibDesc.Usage = D3D11_USAGE_IMMUTABLE;
    ibDesc.BindFlags = D3D11_BIND_INDEX_BUFFER;
    D3D11_SUBRESOURCE_DATA ibInit{};
    ibInit.pSysMem = parsed.indices.data();
    hr = device->CreateBuffer(&ibDesc, &ibInit, &slot.ib);
    if (FAILED(hr) || !slot.ib) {
        slot.ReleaseGpu();
        return nullptr;
    }

    const size_t vertCount = parsed.vertices.size();
    const size_t idxCount = parsed.indices.size();

    // Retain skeleton bones, sockets, and submesh ranges on CPU; drop raw vertex/index arrays
    // after GPU upload to keep 32-bit VAS lean.
    parsed.vertices.clear();
    parsed.vertices.shrink_to_fit();
    parsed.indices.clear();
    parsed.indices.shrink_to_fit();
    slot.cpuMesh = std::move(parsed);
    slot.failed = false;

    BW_LOG_INFO(
        "Dx7SkinnedCharPass: cached '%s' (%u verts, %u indices, %u submeshes, %u bones)",
        relPath.c_str(),
        static_cast<unsigned>(vertCount),
        static_cast<unsigned>(idxCount),
        static_cast<unsigned>(slot.cpuMesh.submeshes.size()),
        static_cast<unsigned>(slot.cpuMesh.bones.size())
    );
    return &slot;
}

const BwAnimBank* Dx7SkinnedCharPass::GetOrLoadAnimBank(
    const std::wstring& baseDir,
    const std::string& relPath
) {
    if (baseDir.empty() || relPath.empty()) {
        return nullptr;
    }

    const uint64_t nowTick = GetTickCount64();
    const AssetCacheKey key{baseDir, relPath};

    std::wstring resolvedPath;
    FILETIME writeTime{};
    uint64_t fileSize = 0u;

    auto it = animBankCache_.find(key);
    if (it != animBankCache_.end()) {
        CachedAnimBank& existing = it->second;
        if (nowTick >= existing.lastProbeTickMs &&
            (nowTick - existing.lastProbeTickMs) < kCharManifestHotReloadIntervalMs) {
            return existing.failed ? nullptr : &existing.bank;
        }
        existing.lastProbeTickMs = nowTick;

        resolvedPath = ResolveAssetPath(baseDir, relPath);
        if (resolvedPath.empty() || !QueryFileMetaChar(resolvedPath, writeTime, fileSize)) {
            existing.bank = BwAnimBank{};
            existing.lastWriteTime = {};
            existing.fileSize = 0u;
            existing.failed = true;
            return nullptr;
        }
        if (SameFileTimeChar(existing.lastWriteTime, writeTime) &&
            existing.fileSize == fileSize) {
            if (!existing.failed && existing.bank.boneCount > 0u) {
                return &existing.bank;
            }
            if (existing.failed) {
                return nullptr;
            }
        }
    } else {
        const auto missIt = missingAnimProbes_.find(key);
        if (missIt != missingAnimProbes_.end() &&
            nowTick >= missIt->second &&
            (nowTick - missIt->second) < kCharManifestHotReloadIntervalMs) {
            return nullptr;
        }

        resolvedPath = ResolveAssetPath(baseDir, relPath);
        if (resolvedPath.empty() || !QueryFileMetaChar(resolvedPath, writeTime, fileSize)) {
            missingAnimProbes_[key] = nowTick;
            return nullptr;
        }
        if (missIt != missingAnimProbes_.end()) {
            missingAnimProbes_.erase(missIt);
        }
    }

    CachedAnimBank& slot = animBankCache_[key];
    slot.bank = BwAnimBank{};
    slot.lastProbeTickMs = nowTick;
    slot.lastWriteTime = writeTime;
    slot.fileSize = fileSize;
    slot.failed = true;

    std::string err;
    if (!LoadBwAnimBankFromFile(resolvedPath, slot.bank, &err) || slot.bank.boneCount == 0u) {
        BW_LOG_WARN(
            "Dx7SkinnedCharPass: failed to load anim bank '%s': %s",
            relPath.c_str(),
            err.empty() ? "invalid bwanim data" : err.c_str()
        );
        return nullptr;
    }

    slot.failed = false;
    return &slot.bank;
}

// ---------------------------------------------------------------------------
// Bridge Submission & Hand-Socket Query
// ---------------------------------------------------------------------------

bool Dx7SkinnedCharPass::SubmitCharacter(
    ID3D11Device* device,
    const std::wstring& baseDir,
    const BwSkinnedCharDrawDesc& desc
) {
    if (!IsReady() || !device || desc.structSize != sizeof(BwSkinnedCharDrawDesc)) {
        return false;
    }
    if (desc.rigId >= kBwCharRigCount || !std::isfinite(desc.floatFrame) ||
        !AllFiniteMatrix16(desc.worldMatrix)) {
        return false;
    }
    if (queuedChars_.size() >= kMaxQueuedSkinnedChars) {
        return false;
    }
    if (!EnsureManifestLoaded(baseDir)) {
        return false;
    }

    CharRigManifestEntry rig{};
    if (!manifest_.FindRig(desc.rigId, rig) || rig.meshPath.empty()) {
        return false;
    }

    const CachedSkinnedGpuMesh* baseMesh = GetOrLoadGpuMesh(device, baseDir, rig.meshPath);
    if (!baseMesh || !baseMesh->vb || !baseMesh->ib || baseMesh->cpuMesh.submeshes.empty()) {
        return false;
    }

    const BwAnimBank* animBank = !rig.animBankPath.empty()
        ? GetOrLoadAnimBank(baseDir, rig.animBankPath)
        : nullptr;

    // Advance the shared monotonic pose clock once per frame (or when the same entityKey
    // submits again without an intervening BeginFrame).
    if (std::isfinite(desc.deltaSec) && desc.deltaSec > 0.0f) {
        bool entityAlreadyQueued = false;
        if (desc.entityKey != 0u) {
            for (const QueuedCharacter& existing : queuedChars_) {
                if (existing.desc.entityKey == desc.entityKey) {
                    entityAlreadyQueued = true;
                    break;
                }
            }
        }
        if (!frameClockAdvanced_ || entityAlreadyQueued) {
            evalClockSec_ += std::clamp(static_cast<double>(desc.deltaSec), 0.0, 0.25);
            frameClockAdvanced_ = true;
        }
    }

    BwCharPoseRequest poseReq{};
    poseReq.entityKey = desc.entityKey;
    poseReq.animStemHash = desc.animStemHash;
    poseReq.floatFrame = desc.floatFrame;
    poseReq.loop = false;
    poseReq.evalTimeSec = evalClockSec_;

    BwCharPoseResult poseResult{};
    if (!poseEvaluator_.EvaluatePose(baseMesh->cpuMesh, animBank, poseReq, poseResult) ||
        poseResult.boneCount == 0u) {
        return false;
    }

    D3DMATRIX rawWorld{};
    std::memcpy(&rawWorld, desc.worldMatrix, sizeof(D3DMATRIX));
    D3DMATRIX finalWorld = rawWorld;
    if (std::fabs(rig.scale - 1.0f) > 1.0e-5f) {
        D3DMATRIX s = MakeIdentityD3DMatrix();
        s.m[0][0] = rig.scale;
        s.m[1][1] = rig.scale;
        s.m[2][2] = rig.scale;
        finalWorld = MultiplyD3DMatrix(s, rawWorld);
    }

    const double worldDet = ComputeUpper3x3Det(finalWorld);
    const float worldDetSign = (std::isfinite(worldDet) && worldDet < 0.0) ? -1.0f : 1.0f;

    QueuedCharacter qc{};
    qc.desc = desc;
    qc.desc.attachFlags &= dx7_bridge::kCharAttachAllMask;
    qc.rig = rig;
    qc.baseMeshPath = rig.meshPath;
    qc.pose = poseResult;
    qc.world = finalWorld;
    qc.worldInvTranspose = ComputeWorldInverseTranspose(finalWorld);
    qc.worldDetSign = worldDetSign;

    UnpackTintRgb(desc.tintRgb, qc.tintFade);
    const float safeAlpha = std::isfinite(desc.fadeAlpha) ? std::clamp(desc.fadeAlpha, 0.0f, 1.0f) : 1.0f;
    qc.tintFade[3] = safeAlpha;
    qc.fowParams[0] = 1.0f;
    qc.fowParams[1] = 1.0f;
    qc.fowParams[2] = 1.0f;
    qc.fowParams[3] = worldDetSign;

    queuedChars_.push_back(std::move(qc));
    return true;
}

bool Dx7SkinnedCharPass::EvalCharSocket(
    ID3D11Device* device,
    const std::wstring& baseDir,
    uint64_t entityKey,
    uint32_t rigId,
    uint32_t animStemHash,
    float floatFrame,
    uint32_t socketId,
    float outMatrix16[16]
) {
    if (!IsReady() || !device || !outMatrix16 || !std::isfinite(floatFrame) || rigId >= kBwCharRigCount) {
        return false;
    }
    if (!EnsureManifestLoaded(baseDir)) {
        return false;
    }

    CharRigManifestEntry rig{};
    if (!manifest_.FindRig(rigId, rig) || rig.meshPath.empty()) {
        return false;
    }

    const CachedSkinnedGpuMesh* baseMesh = GetOrLoadGpuMesh(device, baseDir, rig.meshPath);
    if (!baseMesh || baseMesh->cpuMesh.bones.empty()) {
        return false;
    }

    const BwAnimBank* animBank = !rig.animBankPath.empty()
        ? GetOrLoadAnimBank(baseDir, rig.animBankPath)
        : nullptr;

    BwCharPoseRequest poseReq{};
    poseReq.entityKey = entityKey;
    poseReq.animStemHash = animStemHash;
    poseReq.floatFrame = floatFrame;
    poseReq.loop = false;
    poseReq.evalTimeSec = evalClockSec_;

    BwMat4 socketMat{};
    if (!poseEvaluator_.EvaluateSocket(baseMesh->cpuMesh, animBank, poseReq, socketId, socketMat)) {
        return false;
    }

    if (std::fabs(rig.scale - 1.0f) > 1.0e-5f) {
        socketMat.m[12] *= rig.scale;
        socketMat.m[13] *= rig.scale;
        socketMat.m[14] *= rig.scale;
    }

    std::memcpy(outMatrix16, socketMat.m, sizeof(socketMat.m));
    return true;
}

// ---------------------------------------------------------------------------
// Constant Buffer & Material Resolution Helpers
// ---------------------------------------------------------------------------

bool Dx7SkinnedCharPass::UploadBonePalette(
    ID3D11DeviceContext* context,
    const BwCharPoseResult& pose
) {
    if (!context || !bonePaletteCb_) {
        return false;
    }

    SkinnedCharBonePaletteConstants cb{};
    const D3DMATRIX id = MakeIdentityD3DMatrix();
    const uint32_t count = std::min<uint32_t>(pose.boneCount, kBwCharMaxBones);
    for (uint32_t b = 0u; b < count; ++b) {
        std::memcpy(&cb.bones[b], pose.skinMatrices[b].m, sizeof(D3DMATRIX));
    }
    for (uint32_t b = count; b < kBwCharMaxBones; ++b) {
        cb.bones[b] = id;
    }

    D3D11_MAPPED_SUBRESOURCE mapped{};
    const HRESULT hr = context->Map(bonePaletteCb_, 0u, D3D11_MAP_WRITE_DISCARD, 0u, &mapped);
    if (FAILED(hr) || !mapped.pData) {
        return false;
    }
    std::memcpy(mapped.pData, &cb, sizeof(cb));
    context->Unmap(bonePaletteCb_, 0u);
    return true;
}

bool Dx7SkinnedCharPass::UploadObjectConstants(
    ID3D11DeviceContext* context,
    const QueuedCharacter& qc
) {
    if (!context || !objectCb_) {
        return false;
    }

    SkinnedCharObjectConstants cb{};
    cb.world = qc.world;
    cb.worldInvTranspose = qc.worldInvTranspose;
    std::memcpy(cb.tintFade, qc.tintFade, sizeof(cb.tintFade));
    std::memcpy(cb.fowParams, qc.fowParams, sizeof(cb.fowParams));

    D3D11_MAPPED_SUBRESOURCE mapped{};
    const HRESULT hr = context->Map(objectCb_, 0u, D3D11_MAP_WRITE_DISCARD, 0u, &mapped);
    if (FAILED(hr) || !mapped.pData) {
        return false;
    }
    std::memcpy(mapped.pData, &cb, sizeof(cb));
    context->Unmap(objectCb_, 0u);
    return true;
}

bool Dx7SkinnedCharPass::ResolveMaterialForSlot(
    ID3D11Device* device,
    Dx7AssetManager* assetManager,
    const std::wstring& baseDir,
    const QueuedCharacter& qc,
    uint32_t materialSlot,
    uint32_t fallbackSlot,
    ResolvedCharMaterialViews& outViews
) const {
    outViews = ResolvedCharMaterialViews{};

    const uint8_t rigId = (qc.desc.rigId < kBwCharRigCount)
        ? static_cast<uint8_t>(qc.desc.rigId)
        : kCharMatAnyRig;

    auto lookupKeyForSlot = [&](uint32_t slot, CharMaterialManifestEntry& outMat) -> bool {
        const uint8_t slotId = (slot < kBwCharMaxMaterialSlots)
            ? static_cast<uint8_t>(slot)
            : kCharMatAnySlot;
        uint32_t primaryHash = 0u;
        uint32_t fallbackHash = 0u;
        uint32_t altFallbackHash = 0u;
        switch (static_cast<BwCharMaterialSlot>(slot)) {
            case BwCharMaterialSlot::Body:
                primaryHash = qc.desc.bodyTexHash;
                fallbackHash = qc.rig.defaultBodyMatHash;
                break;
            case BwCharMaterialSlot::Head:
                primaryHash = qc.desc.headTexHash;
                fallbackHash = qc.rig.defaultHeadMatHash;
                break;
            case BwCharMaterialSlot::Beret:
                primaryHash = qc.desc.beretTexHash;
                fallbackHash = CharKeyHash("beret");
                altFallbackHash = CharKeyHash("berret");
                break;
            case BwCharMaterialSlot::Nvg:
                primaryHash = CharKeyHash("nachtsicht");
                fallbackHash = CharKeyHash("nvg");
                break;
            case BwCharMaterialSlot::LongHair:
                primaryHash = qc.desc.hairTexHash;
                fallbackHash = CharKeyHash("longhair");
                break;
            case BwCharMaterialSlot::Beard:
                primaryHash = qc.desc.beardTexHash;
                fallbackHash = CharKeyHash("beard");
                break;
            case BwCharMaterialSlot::Coat:
                primaryHash = qc.desc.bodyTexHash;
                fallbackHash = CharKeyHash("coat");
                altFallbackHash = qc.rig.defaultBodyMatHash;
                break;
            case BwCharMaterialSlot::Cowl:
                primaryHash = qc.desc.bodyTexHash;
                fallbackHash = CharKeyHash("cowl");
                altFallbackHash = qc.rig.defaultBodyMatHash;
                break;
            case BwCharMaterialSlot::Glasses:
                primaryHash = CharKeyHash("glasses");
                break;
            case BwCharMaterialSlot::WeaponBuiltin:
                primaryHash = CharKeyHash("unborn_weapon");
                fallbackHash = qc.desc.bodyTexHash;
                break;
            default:
                primaryHash = qc.desc.bodyTexHash;
                fallbackHash = qc.rig.defaultBodyMatHash;
                break;
        }
        if (primaryHash != 0u && manifest_.FindMaterial(rigId, slotId, primaryHash, outMat)) {
            return true;
        }
        if (fallbackHash != 0u && manifest_.FindMaterial(rigId, slotId, fallbackHash, outMat)) {
            return true;
        }
        if (altFallbackHash != 0u && manifest_.FindMaterial(rigId, slotId, altFallbackHash, outMat)) {
            return true;
        }
        return false;
    };

    CharMaterialManifestEntry mat{};
    bool found = lookupKeyForSlot(materialSlot, mat);
    if (!found && fallbackSlot != materialSlot) {
        found = lookupKeyForSlot(fallbackSlot, mat);
    }
    if (!found) {
        return false;
    }

    outViews.roughness = mat.roughness;
    outViews.metallic = mat.metallic;
    outViews.emissiveScale = mat.emissiveScale;

    if (assetManager != nullptr && !baseDir.empty()) {
        if (!mat.albedoPath.empty()) {
            TextureLoadOptions opts{};
            opts.srgb = true;
            opts.generateMips = true;
            opts.preserveAlphaCoverage = false;
            outViews.albedoSrv = assetManager->GetOrLoadTexture(device, baseDir, mat.albedoPath, opts);
        }
        if (!mat.normalPath.empty()) {
            TextureLoadOptions opts{};
            opts.srgb = false;
            opts.generateMips = true;
            opts.preserveAlphaCoverage = false;
            opts.weightMipsByAlpha = false;
            outViews.normalSrv = assetManager->GetOrLoadTexture(device, baseDir, mat.normalPath, opts);
            if (outViews.normalSrv != nullptr) {
                uint32_t nw = 0u, nh = 0u, nMips = 0u;
                DXGI_FORMAT nFmt = DXGI_FORMAT_UNKNOWN;
                if (assetManager->TryGetTextureInfo(baseDir, mat.normalPath, opts, nw, nh, nMips, nFmt)) {
                    outViews.normalIsBc5 = (nFmt == DXGI_FORMAT_BC5_UNORM || nFmt == DXGI_FORMAT_BC5_SNORM);
                }
            }
        }
        if (!mat.ormPath.empty()) {
            TextureLoadOptions opts{};
            opts.srgb = false;
            opts.generateMips = true;
            opts.preserveAlphaCoverage = false;
            opts.weightMipsByAlpha = false;
            outViews.ormSrv = assetManager->GetOrLoadTexture(device, baseDir, mat.ormPath, opts);
        }
    }

    return true;
}

// ---------------------------------------------------------------------------
// CSM Shadow Pass (SkinnedCharShadowVSMain + Optional SkinnedCharShadowPSMain)
// ---------------------------------------------------------------------------

void Dx7SkinnedCharPass::UnbindShadowPass(ID3D11DeviceContext* context) noexcept {
    if (!context) {
        return;
    }
    ID3D11Buffer* nullVb = nullptr;
    const UINT zeroStride = 0u;
    const UINT zeroOffset = 0u;
    ID3D11Buffer* nullVsCbs[5] = {nullptr, nullptr, nullptr, nullptr, nullptr};
    ID3D11Buffer* nullPsCb = nullptr;

    context->IASetVertexBuffers(0u, 1u, &nullVb, &zeroStride, &zeroOffset);
    context->IASetIndexBuffer(nullptr, DXGI_FORMAT_R32_UINT, 0u);
    context->IASetInputLayout(nullptr);
    context->VSSetConstantBuffers(0u, 5u, nullVsCbs);
    context->PSSetConstantBuffers(4u, 1u, &nullPsCb);
    context->VSSetShader(nullptr, nullptr, 0u);
    context->PSSetShader(nullptr, nullptr, 0u);
}

bool Dx7SkinnedCharPass::DrawMeshSubmeshesShadow(
    ID3D11DeviceContext* context,
    const CachedSkinnedGpuMesh& mesh,
    SkinnedCharStats* ioStats
) {
    if (!context || !mesh.vb || !mesh.ib || mesh.cpuMesh.submeshes.empty()) {
        return true;
    }
    const UINT stride = static_cast<UINT>(sizeof(BwSkinnedVertex));
    const UINT offset = 0u;
    context->IASetVertexBuffers(0u, 1u, &mesh.vb, &stride, &offset);
    context->IASetIndexBuffer(mesh.ib, DXGI_FORMAT_R32_UINT, 0u);

    for (const BwSkinnedSubmesh& sub : mesh.cpuMesh.submeshes) {
        if (sub.indexCount < 3u) {
            continue;
        }
        context->DrawIndexed(sub.indexCount, sub.indexOffset, 0);
        if (ioStats != nullptr) {
            ++ioStats->csmDraws;
        }
    }
    return true;
}

bool Dx7SkinnedCharPass::RenderCsmPass(
    ID3D11Device* device,
    ID3D11DeviceContext* context,
    const std::wstring& baseDir,
    const D3DMATRIX& cascadeLightViewProj,
    SkinnedCharStats* ioStats
) {
    if (!IsReady() || !device || !context || queuedChars_.empty()) {
        return true;
    }

    SkinnedCharShadowConstants shadowCbData{};
    shadowCbData.lightViewProj = cascadeLightViewProj;
    {
        D3D11_MAPPED_SUBRESOURCE mapped{};
        const HRESULT hr = context->Map(shadowCb_, 0u, D3D11_MAP_WRITE_DISCARD, 0u, &mapped);
        if (FAILED(hr) || !mapped.pData) {
            return false;
        }
        std::memcpy(mapped.pData, &shadowCbData, sizeof(shadowCbData));
        context->Unmap(shadowCb_, 0u);
    }

    context->IASetInputLayout(shadowInputLayout_);
    context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context->VSSetShader(shadowVs_, nullptr, 0u);
    context->PSSetShader(nullptr, nullptr, 0u);

    ID3D11Buffer* vsCbs01[2] = {shadowCb_, bonePaletteCb_};
    context->VSSetConstantBuffers(0u, 2u, vsCbs01);
    context->VSSetConstantBuffers(4u, 1u, &objectCb_);
    context->PSSetConstantBuffers(4u, 1u, &objectCb_);

    ID3D11PixelShader* boundShadowPs = nullptr;
    for (const QueuedCharacter& qc : queuedChars_) {
        if (qc.tintFade[3] <= 0.02f) {
            continue;
        }
        const CachedSkinnedGpuMesh* baseMesh = GetOrLoadGpuMesh(device, baseDir, qc.baseMeshPath);
        if (!baseMesh || !baseMesh->vb || !baseMesh->ib) {
            continue;
        }

        if (!UploadBonePalette(context, qc.pose) || !UploadObjectConstants(context, qc)) {
            UnbindShadowPass(context);
            return false;
        }

        ID3D11PixelShader* desiredPs = (qc.tintFade[3] < kSkinnedCharFadeThreshold) ? shadowPs_ : nullptr;
        if (desiredPs != boundShadowPs) {
            context->PSSetShader(desiredPs, nullptr, 0u);
            boundShadowPs = desiredPs;
        }

        (void)DrawMeshSubmeshesShadow(context, *baseMesh, ioStats);

        // Modular attachments share the exact same bone palette and world transform.
        for (const AttachmentSlotBinding& att : kAttachmentBindings) {
            if ((qc.desc.attachFlags & att.flagBit) == 0u) {
                continue;
            }
            const std::string& attPath = qc.rig.*(att.pathMember);
            if (attPath.empty()) {
                continue;
            }
            const CachedSkinnedGpuMesh* attMesh = GetOrLoadGpuMesh(device, baseDir, attPath);
            if (attMesh && attMesh->vb && attMesh->ib) {
                (void)DrawMeshSubmeshesShadow(context, *attMesh, ioStats);
            }
        }
    }

    UnbindShadowPass(context);
    return true;
}

// ---------------------------------------------------------------------------
// Main 3D Pass (SkinnedCharVSMain + SkinnedCharPSMain)
// ---------------------------------------------------------------------------

void Dx7SkinnedCharPass::UnbindMainPass(ID3D11DeviceContext* context) noexcept {
    if (!context) {
        return;
    }
    ID3D11Buffer* nullVb = nullptr;
    const UINT zeroStride = 0u;
    const UINT zeroOffset = 0u;
    ID3D11Buffer* nullCbs7[7] = {nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr};
    ID3D11ShaderResourceView* nullSrvs[5] = {nullptr, nullptr, nullptr, nullptr, nullptr};
    ID3D11SamplerState* nullSamps[3] = {nullptr, nullptr, nullptr};

    context->IASetVertexBuffers(0u, 1u, &nullVb, &zeroStride, &zeroOffset);
    context->IASetIndexBuffer(nullptr, DXGI_FORMAT_R32_UINT, 0u);
    context->IASetInputLayout(nullptr);
    context->VSSetConstantBuffers(0u, 5u, nullCbs7);
    context->PSSetConstantBuffers(0u, 7u, nullCbs7);
    context->PSSetShaderResources(0u, 5u, nullSrvs);
    context->PSSetSamplers(0u, 3u, nullSamps);
    context->VSSetShader(nullptr, nullptr, 0u);
    context->PSSetShader(nullptr, nullptr, 0u);
    context->OMSetBlendState(nullptr, nullptr, 0xFFFFFFFFu);
    context->OMSetDepthStencilState(nullptr, 0u);
    context->RSSetState(nullptr);
}

bool Dx7SkinnedCharPass::DrawMeshSubmeshesMain(
    ID3D11Device* device,
    ID3D11DeviceContext* context,
    Dx7AssetManager* assetManager,
    const std::wstring& baseDir,
    const QueuedCharacter& qc,
    const CachedSkinnedGpuMesh& mesh,
    uint32_t fallbackSlot,
    bool useTwoSided,
    bool useCcw,
    SkinnedCharStats* ioStats
) {
    if (!context || !mesh.vb || !mesh.ib || mesh.cpuMesh.submeshes.empty()) {
        return true;
    }

    context->RSSetState(useTwoSided ? rsTwoSided_ : (useCcw ? rsOpaqueCcw_ : rsOpaqueCw_));

    const UINT stride = static_cast<UINT>(sizeof(BwSkinnedVertex));
    const UINT offset = 0u;
    context->IASetVertexBuffers(0u, 1u, &mesh.vb, &stride, &offset);
    context->IASetIndexBuffer(mesh.ib, DXGI_FORMAT_R32_UINT, 0u);

    for (const BwSkinnedSubmesh& sub : mesh.cpuMesh.submeshes) {
        if (sub.indexCount < 3u) {
            continue;
        }

        ResolvedCharMaterialViews views{};
        (void)ResolveMaterialForSlot(
            device,
            assetManager,
            baseDir,
            qc,
            sub.materialSlot,
            fallbackSlot,
            views
        );

        SkinnedCharMatConstants matCbData{};
        matCbData.matParams[0] = 1.0f;
        matCbData.matParams[1] = views.roughness;
        matCbData.matParams[2] = views.metallic;
        matCbData.matParams[3] = 1.0f;
        matCbData.matExtra[0] = views.emissiveScale;
        matCbData.matExtra[1] = 0.72f;
        matCbData.matExtra[2] = views.metallic;
        matCbData.matExtra[3] = 0.0f;

        uint32_t matFlags = 0u;
        if (views.albedoSrv != nullptr) matFlags |= kSkinnedMatFlagHasAlbedo;
        if (views.normalSrv != nullptr) matFlags |= kSkinnedMatFlagHasNormal;
        if (views.ormSrv != nullptr)    matFlags |= kSkinnedMatFlagHasOrm;
        if (views.normalIsBc5)          matFlags |= kSkinnedMatFlagBc5Normal;
        matCbData.matFlags[0] = matFlags;

        D3D11_MAPPED_SUBRESOURCE mapped{};
        const HRESULT hr = context->Map(matCb_, 0u, D3D11_MAP_WRITE_DISCARD, 0u, &mapped);
        if (FAILED(hr) || !mapped.pData) {
            return false;
        }
        std::memcpy(mapped.pData, &matCbData, sizeof(matCbData));
        context->Unmap(matCb_, 0u);

        context->PSSetShaderResources(0u, 1u, &views.albedoSrv);
        ID3D11ShaderResourceView* pbrSrvs[2] = {views.normalSrv, views.ormSrv};
        context->PSSetShaderResources(3u, 2u, pbrSrvs);

        context->DrawIndexed(sub.indexCount, sub.indexOffset, 0);
        if (ioStats != nullptr) {
            ++ioStats->mainDraws;
        }
    }

    return true;
}

bool Dx7SkinnedCharPass::RenderMainPass(
    ID3D11Device* device,
    ID3D11DeviceContext* context,
    const SkinnedCharMainFrameParams& params,
    ID3D11Buffer* csmCb,
    ID3D11ShaderResourceView* csmSrv,
    ID3D11SamplerState* csmCmpSampler,
    ID3D11Buffer* dynLightsCb,
    SkinnedCharStats* ioStats,
    ID3D11Buffer* rotorShadowCb
) {
    if (!IsReady() || !device || !context || !params.targetRtv || queuedChars_.empty()) {
        return false;
    }

    const SkinnedCharFrameConstants frameCbData = BuildSkinnedFrameConstants(params);
    {
        D3D11_MAPPED_SUBRESOURCE mapped{};
        const HRESULT hr = context->Map(frameCb_, 0u, D3D11_MAP_WRITE_DISCARD, 0u, &mapped);
        if (FAILED(hr) || !mapped.pData) {
            return false;
        }
        std::memcpy(mapped.pData, &frameCbData, sizeof(frameCbData));
        context->Unmap(frameCb_, 0u);
    }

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

    ID3D11Buffer* vsCbs01[2] = {frameCb_, bonePaletteCb_};
    context->VSSetConstantBuffers(0u, 2u, vsCbs01);
    context->VSSetConstantBuffers(4u, 1u, &objectCb_);

    ID3D11Buffer* psCbs[7] = {frameCb_, nullptr, csmCb, dynLightsCb, objectCb_, matCb_, rotorShadowCb};
    context->PSSetConstantBuffers(0u, 7u, psCbs);

    context->PSSetSamplers(0u, 1u, &anisoSampler_);
    if (params.csmActive && csmSrv != nullptr && csmCmpSampler != nullptr) {
        context->PSSetShaderResources(2u, 1u, &csmSrv);
        context->PSSetSamplers(2u, 1u, &csmCmpSampler);
    }

    const bool useViewProjCcw = ShouldUseFrontCounterClockwiseForGlb(frameCbData.viewProj);
    const float blendFactor[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    context->OMSetBlendState(opaqueBs_, blendFactor, 0xFFFFFFFFu);

    bool anyRendered = false;
    for (const QueuedCharacter& qc : queuedChars_) {
        if (qc.tintFade[3] <= 0.004f) {
            continue;
        }
        const CachedSkinnedGpuMesh* baseMesh = GetOrLoadGpuMesh(device, params.baseDir, qc.baseMeshPath);
        if (!baseMesh || !baseMesh->vb || !baseMesh->ib) {
            continue;
        }

        if (!UploadBonePalette(context, qc.pose) || !UploadObjectConstants(context, qc)) {
            UnbindMainPass(context);
            return anyRendered;
        }

        const bool charUseCcw = (qc.worldDetSign < 0.0f) ? !useViewProjCcw : useViewProjCcw;

        if (!DrawMeshSubmeshesMain(
                device,
                context,
                params.assetManager,
                params.baseDir,
                qc,
                *baseMesh,
                static_cast<uint32_t>(BwCharMaterialSlot::Body),
                /*useTwoSided=*/false,
                charUseCcw,
                ioStats)) {
            UnbindMainPass(context);
            return anyRendered;
        }

        // Draw active modular 3D attachments skinned to the exact same bone palette.
        for (const AttachmentSlotBinding& att : kAttachmentBindings) {
            if ((qc.desc.attachFlags & att.flagBit) == 0u) {
                continue;
            }
            const std::string& attPath = qc.rig.*(att.pathMember);
            if (attPath.empty()) {
                continue;
            }
            const CachedSkinnedGpuMesh* attMesh = GetOrLoadGpuMesh(device, params.baseDir, attPath);
            if (!attMesh || !attMesh->vb || !attMesh->ib) {
                continue;
            }
            if (!DrawMeshSubmeshesMain(
                    device,
                    context,
                    params.assetManager,
                    params.baseDir,
                    qc,
                    *attMesh,
                    att.materialSlot,
                    att.twoSided,
                    charUseCcw,
                    ioStats)) {
                UnbindMainPass(context);
                return anyRendered;
            }
        }

        anyRendered = true;
        if (ioStats != nullptr) {
            ++ioStats->charactersRendered;
        }
    }

    UnbindMainPass(context);
    return anyRendered;
}

} // namespace bw::dx7
