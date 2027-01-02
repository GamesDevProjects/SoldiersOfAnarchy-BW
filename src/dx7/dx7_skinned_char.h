#pragma once

#include "common/bw_char_pose.h"
#include "common/bw_dx7_bridge_abi.h"
#include "dx7/dx7_abi.h"
#include "dx7/dx7_assets.h"
#include "dx7/dx7_char_manifest.h"
#include "dx7/dx7_shaders.h"

#include <d3d11.h>

#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace bw::dx7 {

inline constexpr uint32_t kMaxQueuedSkinnedChars = 512u;
inline constexpr float kSkinnedCharFadeThreshold = 0.995f;

// Computes the determinant of the upper 3x3 linear block of a row-vector D3DMATRIX in double precision.
double ComputeUpper3x3Det(const D3DMATRIX& m) noexcept;

// Returns true when outward RH CCW character geometry must be rasterized with
// D3D11_RASTERIZER_DESC::FrontCounterClockwise = TRUE for the combined charWorld * viewProj transform.
bool ShouldUseFrontCounterClockwiseForChar(
    const D3DMATRIX& charWorld,
    const D3DMATRIX& viewProj
) noexcept;

struct SkinnedCharMainFrameParams {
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
    bool csmActive = false;
    bool dynamicLightsActive = false;
    Dx7AssetManager* assetManager = nullptr;
    std::wstring baseDir;
};

struct SkinnedCharStats {
    uint64_t csmDraws = 0u;
    uint64_t mainDraws = 0u;
    uint64_t charactersRendered = 0u;
};

// Stage 8 GPU-skinned PBR combat character renderer owned by D3D11Backend.
// Uses 4-bone LBS vertex skinning (vs_4_0) and Cook-Torrance GGX PBR (ps_4_0 on FL 10_0,
// ps_4_1 on FL 10_1+) across both the 3-cascade CSM shadow pass and the Main 3D pass.
// Internal D3D11 resources never touch D3D11Backend::g_liveGpuResourceCount.
class Dx7SkinnedCharPass final {
public:
    Dx7SkinnedCharPass() = default;
    ~Dx7SkinnedCharPass() { Shutdown(); }

    Dx7SkinnedCharPass(const Dx7SkinnedCharPass&) = delete;
    Dx7SkinnedCharPass& operator=(const Dx7SkinnedCharPass&) = delete;

    bool Initialize(ID3D11Device* device, D3D_FEATURE_LEVEL featureLevel);

    // Releases GPU shaders, buffers, states, and cached GPU meshes/banks while keeping
    // the manifest registry intact for device-reset recovery.
    void ReleaseGpuResources() noexcept;

    // Full teardown: releases all GPU resources and resets the manifest registry.
    void Shutdown() noexcept;

    // Resets manifest registry and cached GPU meshes/banks (used when asset baseDir changes).
    void ResetRegistry() noexcept;

    // Clears queued frame characters, cached GPU/CPU character meshes, cached animation banks,
    // and transient pose crossfade state while keeping shaders, input layouts, CBs, states,
    // and manifest metadata warm (invoked by D3D11Backend::ClearAssetCaches()).
    void ClearAssetCache() noexcept;

    bool IsReady() const noexcept {
        return mainVs_ != nullptr && mainPs_ != nullptr &&
               shadowVs_ != nullptr && shadowPs_ != nullptr &&
               mainInputLayout_ != nullptr && shadowInputLayout_ != nullptr &&
               frameCb_ != nullptr && shadowCb_ != nullptr &&
               bonePaletteCb_ != nullptr && objectCb_ != nullptr && matCb_ != nullptr &&
               rsOpaqueCw_ != nullptr && rsOpaqueCcw_ != nullptr && rsTwoSided_ != nullptr &&
               dss_ != nullptr && opaqueBs_ != nullptr &&
               anisoSampler_ != nullptr;
    }

    // Per-frame queue lifecycle.
    void BeginFrame() noexcept;
    void ClearFrameQueue() noexcept;
    bool HasQueuedCharacters() const noexcept { return !queuedChars_.empty(); }
    size_t GetQueuedCharacterCount() const noexcept { return queuedChars_.size(); }

    // Manifest & cache telemetry queries.
    bool IsManifestEnabledOrQueued(const std::wstring& baseDir);
    bool IsManifestEnabled() const noexcept { return manifest_.IsEnabled(); }
    size_t GetCachedMeshCount() const noexcept { return meshCache_.size(); }
    size_t GetCachedAnimBankCount() const noexcept { return animBankCache_.size(); }
    size_t GetPoseCacheEntityCount() const noexcept { return poseEvaluator_.GetCachedEntityCount(); }

    // Validates, lazily loads rig .bwmesh/.bwanim, evaluates skeletal pose (with crossfade),
    // and queues the character for the current frame's CSM + Main 3D passes.
    // Returns true ONLY when the rig's .bwmesh is loaded and the draw was queued.
    bool SubmitCharacter(
        ID3D11Device* device,
        const std::wstring& baseDir,
        const BwSkinnedCharDrawDesc& desc
    );

    // Evaluates a character-local 4x4 row-major socket matrix (e.g. dmyw_001 / dmyw_002)
    // using the exact same loaded rig/bank and live BwCharPoseEvaluator crossfade state.
    bool EvalCharSocket(
        ID3D11Device* device,
        const std::wstring& baseDir,
        uint64_t entityKey,
        uint32_t rigId,
        uint32_t animStemHash,
        float floatFrame,
        uint32_t socketId,
        float outMatrix16[16]
    );

    // Renders all queued characters (and active modular attachments) into the currently bound
    // CSM cascade DSV using SkinnedCharShadowVSMain (depth-only for opaque characters,
    // and SkinnedCharShadowPSMain Bayer screen-door dither when fadeAlpha < 0.995).
    bool RenderCsmPass(
        ID3D11Device* device,
        ID3D11DeviceContext* context,
        const std::wstring& baseDir,
        const D3DMATRIX& cascadeLightViewProj,
        SkinnedCharStats* ioStats = nullptr
    );

    // Renders all queued characters (and active modular attachments) into params.targetRtv /
    // params.targetDsv using SkinnedCharVSMain + SkinnedCharPSMain.
    bool RenderMainPass(
        ID3D11Device* device,
        ID3D11DeviceContext* context,
        const SkinnedCharMainFrameParams& params,
        ID3D11Buffer* csmCb,
        ID3D11ShaderResourceView* csmSrv,
        ID3D11SamplerState* csmCmpSampler,
        ID3D11Buffer* dynLightsCb,
        SkinnedCharStats* ioStats = nullptr,
        ID3D11Buffer* rotorShadowCb = nullptr
    );

private:
    struct AssetCacheKey {
        std::wstring baseDir;
        std::string relPath;

        bool operator<(const AssetCacheKey& rhs) const noexcept {
            if (baseDir != rhs.baseDir) return baseDir < rhs.baseDir;
            return relPath < rhs.relPath;
        }
    };

    struct CachedSkinnedGpuMesh {
        ID3D11Buffer* vb = nullptr;
        ID3D11Buffer* ib = nullptr;
        BwSkinnedMesh cpuMesh{}; // bones, sockets, submeshes kept; vertices/indices cleared after GPU upload
        FILETIME lastWriteTime{};
        uint64_t fileSize = 0u;
        uint64_t lastProbeTickMs = 0u;
        bool failed = false;

        void ReleaseGpu() noexcept;
    };

    struct CachedAnimBank {
        BwAnimBank bank{};
        FILETIME lastWriteTime{};
        uint64_t fileSize = 0u;
        uint64_t lastProbeTickMs = 0u;
        bool failed = false;
    };

    struct QueuedCharacter {
        BwSkinnedCharDrawDesc desc{};
        CharRigManifestEntry rig{};
        std::string baseMeshPath;
        BwCharPoseResult pose{};
        D3DMATRIX world{};
        D3DMATRIX worldInvTranspose{};
        float worldDetSign = 1.0f;
        float tintFade[4]{1.0f, 1.0f, 1.0f, 1.0f};
        float fowParams[4]{1.0f, 1.0f, 1.0f, 1.0f};
    };

    struct ResolvedCharMaterialViews {
        ID3D11ShaderResourceView* albedoSrv = nullptr;
        ID3D11ShaderResourceView* normalSrv = nullptr;
        ID3D11ShaderResourceView* ormSrv = nullptr;
        bool normalIsBc5 = false;
        float roughness = 1.0f;
        float metallic = 0.0f;
        float emissiveScale = 0.0f;
    };

    bool EnsureManifestLoaded(const std::wstring& baseDir);
    const CachedSkinnedGpuMesh* GetOrLoadGpuMesh(
        ID3D11Device* device,
        const std::wstring& baseDir,
        const std::string& relPath
    );
    const BwAnimBank* GetOrLoadAnimBank(
        const std::wstring& baseDir,
        const std::string& relPath
    );
    void ReleaseCachedMeshesAndAnims() noexcept;

    bool UploadBonePalette(ID3D11DeviceContext* context, const BwCharPoseResult& pose);
    bool UploadObjectConstants(ID3D11DeviceContext* context, const QueuedCharacter& qc);

    bool ResolveMaterialForSlot(
        ID3D11Device* device,
        Dx7AssetManager* assetManager,
        const std::wstring& baseDir,
        const QueuedCharacter& qc,
        uint32_t materialSlot,
        uint32_t fallbackSlot,
        ResolvedCharMaterialViews& outViews
    ) const;

    bool DrawMeshSubmeshesMain(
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
    );

    bool DrawMeshSubmeshesShadow(
        ID3D11DeviceContext* context,
        const CachedSkinnedGpuMesh& mesh,
        SkinnedCharStats* ioStats
    );

    void UnbindMainPass(ID3D11DeviceContext* context) noexcept;
    void UnbindShadowPass(ID3D11DeviceContext* context) noexcept;

    Dx7CharManifest manifest_;
    std::wstring manifestBaseDir_;
    BwCharPoseEvaluator poseEvaluator_;
    double evalClockSec_ = 0.0;
    bool frameClockAdvanced_ = false;

    ID3D11Device* ownerDevice_ = nullptr;

    ID3D11VertexShader* mainVs_ = nullptr;
    ID3D11PixelShader* mainPs_ = nullptr;
    ID3D11VertexShader* shadowVs_ = nullptr;
    ID3D11PixelShader* shadowPs_ = nullptr;
    ID3D11InputLayout* mainInputLayout_ = nullptr;
    ID3D11InputLayout* shadowInputLayout_ = nullptr;

    ID3D11Buffer* frameCb_ = nullptr;
    ID3D11Buffer* shadowCb_ = nullptr;
    ID3D11Buffer* bonePaletteCb_ = nullptr;
    ID3D11Buffer* objectCb_ = nullptr;
    ID3D11Buffer* matCb_ = nullptr;

    ID3D11RasterizerState* rsOpaqueCw_ = nullptr;
    ID3D11RasterizerState* rsOpaqueCcw_ = nullptr;
    ID3D11RasterizerState* rsTwoSided_ = nullptr;
    ID3D11DepthStencilState* dss_ = nullptr;
    ID3D11BlendState* opaqueBs_ = nullptr;
    ID3D11SamplerState* anisoSampler_ = nullptr;

    std::map<AssetCacheKey, CachedSkinnedGpuMesh> meshCache_;
    std::map<AssetCacheKey, uint64_t> missingMeshProbes_;
    std::map<AssetCacheKey, CachedAnimBank> animBankCache_;
    std::map<AssetCacheKey, uint64_t> missingAnimProbes_;

    std::vector<QueuedCharacter> queuedChars_;
};

} // namespace bw::dx7
