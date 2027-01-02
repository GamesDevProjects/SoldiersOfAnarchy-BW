#pragma once

#include "common/bw_dx7_bridge_abi.h"
#include "dx7/dx7_abi.h"
#include "dx7/dx7_assets.h"
#include "dx7/dx7_glb.h"
#include "dx7/dx7_grass.h"
#include "dx7/dx7_mesh_override.h"
#include "dx7/dx7_shaders.h"

#include <d3d11.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace bw::dx7 {

inline constexpr uint32_t kInstancedMeshInitialInstanceCapacity = 256u;
inline constexpr float kInstancedMeshAlphaCutoutRef = 0.45f;
inline constexpr float kInstancedMeshFadeThreshold = 0.995f;
inline constexpr float kInstancedMeshDedupRadiusM = 0.15f;

// Returns true when standard right-handed glTF 2.0 CCW front faces map to CCW on screen
// under the given row-vector viewProj transform (det4x4(viewProj) < 0), requiring
// D3D11_RASTERIZER_DESC::FrontCounterClockwise = TRUE for correct culling and SV_IsFrontFace.
bool ShouldUseFrontCounterClockwiseForGlb(const D3DMATRIX& viewProj) noexcept;

// Returns true when the upper-3x3 linear block of the row-vector world matrix has a finite
// negative determinant (mirrored / reflection transform, e.g. CY2KKIChar weapon sockets).
bool IsMirroredWorldMatrix(const D3DMATRIX& world) noexcept;

enum class InstancedMeshSubmeshFilter : uint8_t {
    All = 0u,
    OpaqueOnly = 1u,
    FoliageOnly = 2u,
};

struct InstancedMeshMainFrameParams {
    ID3D11RenderTargetView* targetRtv = nullptr;
    ID3D11DepthStencilView* targetDsv = nullptr;
    D3DVIEWPORT7 viewport{};
    D3DMATRIX view{};
    D3DMATRIX proj{};
    float cameraWorldPos[3]{0.0f, 0.0f, 0.0f};
    float sunDir[3]{-0.35f, -0.45f, -0.82f};
    float sunDiffuse[3]{0.72f, 0.70f, 0.66f};
    bool hasDirSun = false;
    float sunAmbient[3]{0.42f, 0.44f, 0.42f};
    bool fogEnable = false;
    bool rangeFog = false;
    uint32_t fogMode = 0u;
    float fogColor[3]{0.0f, 0.0f, 0.0f};
    float fogStart = 0.0f;
    float fogEnd = 0.0f;
    float fogDensity = 0.0f;
    float simTimeSec = 0.0f;
    float windScale = 1.0f;
    bool csmActive = false;
    bool dynamicLightsActive = false;
    const std::vector<BwDx7GrassBender>* submittedBenders = nullptr;
    bool interactiveBenders = true;
    Dx7AssetManager* assetManager = nullptr;
    std::wstring baseDir;
    InstancedMeshSubmeshFilter submeshFilter = InstancedMeshSubmeshFilter::All;
};

struct InstancedMeshStats {
    uint64_t csmBatchesRendered = 0u;
    uint64_t mainBatchesRendered = 0u;
    uint64_t instancesRendered = 0u;
    uint64_t drawsHidden = 0u;
};

// Self-contained D3D11 GPU-instanced static .glb mesh and 3D foliage renderer owned by
// D3D11Backend. Internal D3D11 resources never touch D3D11Backend::g_liveGpuResourceCount
// (matching Dx7GrassPass / Dx7BlastMask / Dx7AssetManager).
class Dx7InstancedMeshPass final {
public:
    using SubmeshFilter = InstancedMeshSubmeshFilter;

    Dx7InstancedMeshPass() = default;
    ~Dx7InstancedMeshPass() { Shutdown(); }

    Dx7InstancedMeshPass(const Dx7InstancedMeshPass&) = delete;
    Dx7InstancedMeshPass& operator=(const Dx7InstancedMeshPass&) = delete;

    bool Initialize(ID3D11Device* device, D3D_FEATURE_LEVEL featureLevel);

    // Releases all GPU buffers, shaders, input layouts, states, and cached .glb GPU meshes
    // while keeping the override manifest registry intact so meshes reload after device reset.
    void ReleaseGpuResources() noexcept;

    // Full teardown: releases all GPU resources and resets the manifest registry.
    void Shutdown() noexcept;

    // Resets manifest registry and cached GPU meshes (used when asset baseDir changes).
    void ResetRegistry() noexcept;

    // Clears queued frame batches, cached .glb GPU meshes, and missing-mesh negative probes
    // while keeping shaders, input layouts, CBs, instanceVb_, states, and overrides registry intact.
    void ClearMeshCache() noexcept;

    bool IsReady() const noexcept {
        return mainVs_ != nullptr && mainPs_ != nullptr &&
               csmVs_ != nullptr && csmPs_ != nullptr &&
               mainInputLayout_ != nullptr && csmInputLayout_ != nullptr &&
               frameCb_ != nullptr && csmCb_ != nullptr && matCb_ != nullptr &&
               bendersCb_ != nullptr && instanceVb_ != nullptr &&
               rsOpaqueCw_ != nullptr && rsOpaqueCcw_ != nullptr &&
               rsFoliageCw_ != nullptr && rsFoliageCcw_ != nullptr &&
               dss_ != nullptr && opaqueBs_ != nullptr &&
               anisoSampler_ != nullptr;
    }

    bool HasOverrides(const std::wstring& baseDir);

    // Recorded-frame batch lifecycle (stores skipDraw mask internally so dx7_device.h stays clean).
    void BeginFrameBatches(size_t recordedDrawCount);
    void ClearFrameBatches() noexcept;
    bool IsDrawSkipped(size_t drawIndex) const noexcept {
        return (drawIndex < skipDrawMask_.size()) && (skipDrawMask_[drawIndex] != 0u);
    }
    bool HasQueuedInstances() const noexcept { return totalQueuedInstances_ > 0u; }
    bool HasQueuedSubmeshesForFilter(InstancedMeshSubmeshFilter filter) const noexcept;
    uint32_t GetQueuedInstanceCount() const noexcept { return totalQueuedInstances_; }
    uint64_t GetInstanceBufferUploadCount() const noexcept { return instanceBufferUploadCount_; }
    size_t GetQueuedBatchCount() const noexcept { return queuedBatches_.size(); }
    bool TryGetQueuedBatchMeshKey(size_t batchIndex, std::string& outMeshKey) const {
        if (batchIndex >= queuedBatches_.size()) {
            return false;
        }
        outMeshKey = queuedBatches_[batchIndex].meshKey;
        return true;
    }
    bool TryGetQueuedBatchMirrored(size_t batchIndex, bool& outMirrored) const noexcept {
        if (batchIndex >= queuedBatches_.size()) {
            return false;
        }
        outMirrored = queuedBatches_[batchIndex].mirrored;
        return true;
    }
    bool TryGetQueuedBatchHasFadedInstance(size_t batchIndex, bool& outHasFaded) const noexcept {
        if (batchIndex >= queuedBatches_.size()) {
            return false;
        }
        outHasFaded = queuedBatches_[batchIndex].hasFadedInstance;
        return true;
    }
    bool TryGetQueuedInstance(
        size_t batchIndex,
        size_t instanceIndex,
        InstancedMeshInstance& outInstance
    ) const noexcept {
        if (batchIndex >= queuedBatches_.size() ||
            instanceIndex >= queuedBatches_[batchIndex].instances.size()) {
            return false;
        }
        outInstance = queuedBatches_[batchIndex].instances[instanceIndex];
        return true;
    }
    size_t GetCachedMeshCount() const noexcept { return meshCache_.size(); }

    // Matches (modelTagHash, textureKey, biome) against overrides.ini.
    // Sets outShouldSkip = true for both Action=hide and successful Action=replace, and marks
    // skipDrawMask_[drawIndex] when drawIndex is in range. Fails open (outShouldSkip = false)
    // if a Replace rule's .glb asset cannot be loaded so vanilla geometry still renders.
    bool TryInterceptDraw(
        ID3D11Device* device,
        Dx7AssetManager& assetManager,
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
        InstancedMeshStats* ioStats = nullptr
    );

    // Renders all queued batches into the currently bound CSM cascade DSV using DrawIndexedInstanced.
    bool RenderCsmPass(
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
        InstancedMeshStats* ioStats = nullptr
    );

    // Renders queued batches into params.targetRtv / params.targetDsv using DrawIndexedInstanced.
    // Honors params.submeshFilter (defaults to All).
    bool RenderMainPass(
        ID3D11Device* device,
        ID3D11DeviceContext* context,
        const InstancedMeshMainFrameParams& params,
        ID3D11Buffer* csmCb,
        ID3D11ShaderResourceView* csmSrv,
        ID3D11SamplerState* csmCmpSampler,
        ID3D11Buffer* dynLightsCb,
        InstancedMeshStats* ioStats = nullptr,
        ID3D11Buffer* rotorShadowCb = nullptr
    );

    // Explicit SubmeshFilter overload (reuses already-uploaded instanceVb_ across split passes).
    bool RenderMainPass(
        ID3D11Device* device,
        ID3D11DeviceContext* context,
        const InstancedMeshMainFrameParams& params,
        ID3D11Buffer* csmCb,
        ID3D11ShaderResourceView* csmSrv,
        ID3D11SamplerState* csmCmpSampler,
        ID3D11Buffer* dynLightsCb,
        InstancedMeshStats* ioStats,
        InstancedMeshSubmeshFilter filter,
        ID3D11Buffer* rotorShadowCb = nullptr
    );

    // Single-instance immediate-mode fallback (used when !ShouldRecordCurrentPass, e.g. Shadows=0).
    // Handles both Action=hide (outShouldSkip=true, no draw) and Action=replace (draws 1 instance).
    // Never mutates recorded-frame skipDrawMask_ or queuedBatches_.
    bool RenderSingleImmediate(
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
        InstancedMeshStats* ioStats = nullptr,
        ID3D11Buffer* rotorShadowCb = nullptr
    );

private:
    struct MeshCacheKey {
        std::wstring baseDir;
        std::string meshKey;
        GlbUpAxis upAxis = GlbUpAxis::GltfY;
        uint8_t alphaCutoutMask = 0u;

        bool operator<(const MeshCacheKey& rhs) const noexcept {
            if (baseDir != rhs.baseDir) return baseDir < rhs.baseDir;
            if (meshKey != rhs.meshKey) return meshKey < rhs.meshKey;
            if (upAxis != rhs.upAxis) {
                return static_cast<uint8_t>(upAxis) < static_cast<uint8_t>(rhs.upAxis);
            }
            return alphaCutoutMask < rhs.alphaCutoutMask;
        }
    };

    struct MissingMeshProbeKey {
        std::wstring baseDir;
        std::string meshKey;

        bool operator<(const MissingMeshProbeKey& rhs) const noexcept {
            if (baseDir != rhs.baseDir) return baseDir < rhs.baseDir;
            return meshKey < rhs.meshKey;
        }
    };

    struct EmbeddedGpuTexture {
        ID3D11Texture2D* tex = nullptr;
        ID3D11ShaderResourceView* srv = nullptr;
    };

    struct CachedGpuMesh {
        ID3D11Buffer* vb = nullptr;
        ID3D11Buffer* ib = nullptr;
        std::vector<GlbSubmesh> submeshes;
        std::array<int32_t, kGlbMaxMaterials> materialBaseColorImageIndex{-1, -1, -1, -1};
        std::vector<EmbeddedGpuTexture> embeddedTextures;
        FILETIME lastWriteTime{};
        uint64_t fileSize = 0u;
        uint64_t lastProbeTickMs = 0u;
        bool failed = false;

        void ReleaseGpu() noexcept;
    };

    struct QueuedBatchKey {
        std::string specId;
        std::string meshKey;
        bool mirrored = false;

        bool operator<(const QueuedBatchKey& rhs) const noexcept {
            if (specId != rhs.specId) return specId < rhs.specId;
            if (meshKey != rhs.meshKey) return meshKey < rhs.meshKey;
            return mirrored < rhs.mirrored;
        }
    };

    struct QueuedBatch {
        MeshOverrideSpec spec;
        std::string meshKey; // resolved logical mesh key (primary or variant)
        bool mirrored = false; // true when det3x3(inst.worldMatrix) < 0
        const CachedGpuMesh* mesh = nullptr;
        std::vector<InstancedMeshInstance> instances;
        std::vector<size_t> dedupEntryIds; // parallel to instances when spec.dedup is true; empty when dedup is false
        uint32_t flatStartInstance = 0u;
        uint32_t fadedInstanceCount = 0u;
        bool hasFadedInstance = false;
        bool mainStatsCounted = false;
    };

    struct DedupEntryRef {
        size_t batchIdx = 0u;
        size_t instIdx = 0u;
    };

    struct SpecDedupTable {
        std::unordered_map<uint64_t, std::vector<size_t>> xySpatialBuckets;
        std::vector<DedupEntryRef> entries;
    };

    struct ResolvedSubmeshViews {
        ID3D11ShaderResourceView* albedoSrv = nullptr;
        ID3D11ShaderResourceView* normalSrv = nullptr;
        ID3D11ShaderResourceView* ormSrv = nullptr;
        bool normalIsBc5 = false;
    };

    const CachedGpuMesh* GetOrLoadGpuMesh(
        ID3D11Device* device,
        const std::wstring& baseDir,
        const std::string& meshKey,
        GlbUpAxis upAxis,
        uint8_t alphaCutoutMask
    );
    const CachedGpuMesh* ResolveVariantGpuMesh(
        ID3D11Device* device,
        const std::wstring& baseDir,
        const MeshOverrideSpec& spec,
        uint32_t requestedVariantIdx,
        uint8_t alphaCutoutMask,
        std::string& outResolvedMeshKey
    );
    void ReleaseMeshCache() noexcept;

    bool EnsureInstanceBuffer(ID3D11Device* device, uint32_t requiredInstances);
    bool UploadQueuedInstances(ID3D11Device* device, ID3D11DeviceContext* context);
    bool UploadGrassBenders(
        ID3D11DeviceContext* context,
        const float cameraWorldPos[3],
        const std::vector<BwDx7GrassBender>* submittedBenders,
        bool interactiveEnabled
    );

    static InstancedMeshInstance BuildInstanceData(
        const MeshOverrideSpec& spec,
        const D3DMATRIX& stateWorld,
        const float fowRgb[3],
        float fadeAlpha,
        const NormalizedFfpVertex* recordedVerts,
        uint32_t recordedVertCount,
        float baseZCm,
        const InstanceVariation& variation
    ) noexcept;

    static ResolvedSubmeshViews ResolveSubmeshViews(
        ID3D11Device* device,
        Dx7AssetManager* assetManager,
        const std::wstring& baseDir,
        const MeshOverrideSpec& spec,
        const CachedGpuMesh& mesh,
        uint32_t matIdx
    );

    bool DrawBatchMainPass(
        ID3D11Device* device,
        ID3D11DeviceContext* context,
        const InstancedMeshMainFrameParams& params,
        const MeshOverrideSpec& spec,
        const CachedGpuMesh& mesh,
        uint32_t startInstance,
        uint32_t instanceCount,
        bool mirrored,
        const InstMeshFrameConstants& baseFrameCb,
        InstancedMeshSubmeshFilter filter = InstancedMeshSubmeshFilter::All
    );

    void UnbindMainPass(ID3D11DeviceContext* context) noexcept;
    void UnbindCsmPass(ID3D11DeviceContext* context) noexcept;

    Dx7MeshOverrideRegistry registry_;
    ID3D11Device* ownerDevice_ = nullptr;

    ID3D11VertexShader* mainVs_ = nullptr;
    ID3D11PixelShader* mainPs_ = nullptr;
    ID3D11VertexShader* csmVs_ = nullptr;
    ID3D11PixelShader* csmPs_ = nullptr;
    ID3D11InputLayout* mainInputLayout_ = nullptr;
    ID3D11InputLayout* csmInputLayout_ = nullptr;

    ID3D11Buffer* frameCb_ = nullptr;
    ID3D11Buffer* csmCb_ = nullptr;
    ID3D11Buffer* matCb_ = nullptr;
    ID3D11Buffer* bendersCb_ = nullptr;

    ID3D11Buffer* instanceVb_ = nullptr;
    uint32_t instanceCapacity_ = 0u;

    ID3D11RasterizerState* rsOpaqueCw_ = nullptr;
    ID3D11RasterizerState* rsOpaqueCcw_ = nullptr;
    ID3D11RasterizerState* rsFoliageCw_ = nullptr;
    ID3D11RasterizerState* rsFoliageCcw_ = nullptr;
    ID3D11DepthStencilState* dss_ = nullptr;
    ID3D11BlendState* opaqueBs_ = nullptr;
    ID3D11SamplerState* anisoSampler_ = nullptr;

    std::map<MeshCacheKey, CachedGpuMesh> meshCache_;
    std::map<MissingMeshProbeKey, uint64_t> missingMeshProbes_;

    // Active recorded-frame state (cleared cleanly at end of FlushRecordedFrame).
    std::vector<uint8_t> skipDrawMask_;
    std::vector<QueuedBatch> queuedBatches_;
    std::map<QueuedBatchKey, size_t> batchIndexByKey_;
    std::unordered_map<std::string, SpecDedupTable> dedupBySpecId_;
    std::vector<InstancedMeshInstance> flatInstances_;
    uint32_t totalQueuedInstances_ = 0u;
    bool instancesUploaded_ = false;
    uint64_t instanceBufferUploadCount_ = 0u;
};

} // namespace bw::dx7
