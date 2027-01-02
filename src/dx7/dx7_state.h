#pragma once

#include "dx7/dx7_abi.h"

#include <d3d11.h>

#include <cstddef>
#include <cstdint>
#include <type_traits>
#include <unordered_map>
#include <vector>

namespace bw::dx7 {

// ---------------------------------------------------------------------------
// Direct3D 7 Fixed-Function Pipeline State (Flat POD)
// ---------------------------------------------------------------------------

constexpr uint32_t kMaxTextureStages = 2u;
constexpr uint32_t kMaxLights = 8u;
constexpr uint32_t kMaxRenderStateIndex = 160u;

struct TextureStageState {
    DWORD colorOp;
    DWORD colorArg1;
    DWORD colorArg2;
    DWORD alphaOp;
    DWORD alphaArg1;
    DWORD alphaArg2;
    DWORD texCoordIndex;
    DWORD addressU;
    DWORD addressV;
    DWORD borderColor;
    DWORD magFilter;
    DWORD minFilter;
    DWORD mipFilter;
    DWORD mipMapLodBias;
    DWORD maxMipLevel;
    DWORD maxAnisotropy;
    DWORD textureTransformFlags;
};
static_assert(std::is_trivially_copyable_v<TextureStageState>, "TextureStageState must be POD");

// Flat POD snapshot of live Direct3D 7 fixed-function device state.
// Note: textures[] hold COM references managed explicitly via SetLiveTexture /
// ReleaseLiveTextures so the struct itself remains trivially copyable POD.
struct FfpState {
    DWORD renderStates[kMaxRenderStateIndex];
    TextureStageState stages[kMaxTextureStages];

    D3DMATRIX world;
    D3DMATRIX view;
    D3DMATRIX projection;
    D3DMATRIX textureTransforms[kMaxTextureStages];

    D3DMATERIAL7 material;
    D3DLIGHT7 lights[kMaxLights];
    uint8_t lightSetMask;
    uint8_t lightEnabledMask;
    uint8_t reservedPad[2];

    D3DVIEWPORT7 viewport;

    IDirectDrawSurface7* textures[kMaxTextureStages];
};
static_assert(std::is_trivially_copyable_v<FfpState>, "FfpState must be flat POD");
static_assert(std::is_standard_layout_v<FfpState>, "FfpState must have standard layout");

// ---------------------------------------------------------------------------
// Matrix & FfpState Live Manipulation Helpers
// ---------------------------------------------------------------------------

D3DMATRIX MakeIdentityD3DMatrix() noexcept;
D3DMATRIX MultiplyD3DMatrix(const D3DMATRIX& lhs, const D3DMATRIX& rhs) noexcept;
DWORD FloatToDwordBits(float v) noexcept;
float DwordBitsToFloat(DWORD bits) noexcept;

// Initializes an FfpState with Direct3D 7 spec defaults (and null textures).
FfpState MakeDefaultFfpState(
    uint32_t viewportWidth = 800u,
    uint32_t viewportHeight = 600u,
    bool hasZBuffer = true
) noexcept;

// Resets live FfpState to defaults after releasing any COM-refcounted bound textures.
void ResetLiveFfpState(
    FfpState& state,
    uint32_t viewportWidth = 800u,
    uint32_t viewportHeight = 600u,
    bool hasZBuffer = true
) noexcept;

// Releases and nulls all COM-refcounted texture bindings in state.
void ReleaseLiveTextures(FfpState& state) noexcept;

// Direct live-state setters/getters (manage COM refcounts on textures).
HRESULT SetLiveRenderState(FfpState& state, DWORD stateType, DWORD value) noexcept;
HRESULT GetLiveRenderState(const FfpState& state, DWORD stateType, DWORD* outValue) noexcept;

HRESULT SetLiveTextureStageState(FfpState& state, DWORD stage, DWORD stateType, DWORD value) noexcept;
HRESULT GetLiveTextureStageState(const FfpState& state, DWORD stage, DWORD stateType, DWORD* outValue) noexcept;

HRESULT SetLiveTexture(
    FfpState& state,
    DWORD stage,
    IDirectDrawSurface7* texture,
    IDirectDrawSurface7** outReplaced = nullptr
) noexcept;
HRESULT GetLiveTexture(const FfpState& state, DWORD stage, IDirectDrawSurface7** outTexture) noexcept;

HRESULT SetLiveTransform(FfpState& state, DWORD transformType, const D3DMATRIX& matrix) noexcept;
HRESULT GetLiveTransform(const FfpState& state, DWORD transformType, D3DMATRIX* outMatrix) noexcept;
HRESULT MultiplyLiveTransform(FfpState& state, DWORD transformType, const D3DMATRIX& matrix) noexcept;

HRESULT SetLiveMaterial(FfpState& state, const D3DMATERIAL7& material) noexcept;
HRESULT GetLiveMaterial(const FfpState& state, D3DMATERIAL7* outMaterial) noexcept;

HRESULT SetLiveLight(FfpState& state, DWORD lightIndex, const D3DLIGHT7& light) noexcept;
HRESULT GetLiveLight(const FfpState& state, DWORD lightIndex, D3DLIGHT7* outLight) noexcept;
HRESULT SetLiveLightEnable(FfpState& state, DWORD lightIndex, BOOL enable) noexcept;
HRESULT GetLiveLightEnable(const FfpState& state, DWORD lightIndex, BOOL* outEnable) noexcept;

HRESULT SetLiveViewport(FfpState& state, const D3DVIEWPORT7& viewport) noexcept;
HRESULT GetLiveViewport(const FfpState& state, D3DVIEWPORT7* outViewport) noexcept;

// Validates the current 2-stage texture cascade state per Direct3D 7 semantics.
HRESULT ValidateFfpDevice(const FfpState& state, DWORD* outNumPasses) noexcept;

// ---------------------------------------------------------------------------
// Direct3D 7 StateBlock Manager (Sparse Delta Recording, Capture, Apply)
// ---------------------------------------------------------------------------

struct StateBlockRecord {
    struct RenderStateEntry {
        DWORD state = 0;
        DWORD value = 0;
    };
    struct TssEntry {
        DWORD stage = 0;
        DWORD state = 0;
        DWORD value = 0;
    };
    struct TextureEntry {
        DWORD stage = 0;
        IDirectDrawSurface7* texture = nullptr; // AddRef'd while stored
    };
    struct TransformEntry {
        DWORD type = 0;
        D3DMATRIX matrix{};
    };
    struct LightEntry {
        DWORD index = 0;
        D3DLIGHT7 light{};
    };
    struct LightEnableEntry {
        DWORD index = 0;
        BOOL enabled = FALSE;
    };

    std::vector<RenderStateEntry> renderStates;
    std::vector<TssEntry> tss;
    std::vector<TextureEntry> textures;
    std::vector<TransformEntry> transforms;
    bool hasMaterial = false;
    D3DMATERIAL7 material{};
    std::vector<LightEntry> lights;
    std::vector<LightEnableEntry> lightEnables;
    bool hasViewport = false;
    D3DVIEWPORT7 viewport{};

    StateBlockRecord() = default;
    ~StateBlockRecord() noexcept;
    StateBlockRecord(const StateBlockRecord&) = delete;
    StateBlockRecord& operator=(const StateBlockRecord&) = delete;
    StateBlockRecord(StateBlockRecord&& other) noexcept;
    StateBlockRecord& operator=(StateBlockRecord&& other) noexcept;

    void ReleaseTextures() noexcept;
    void Clear() noexcept;
};

// Manages Direct3D 7 state blocks: CreateStateBlock (ALL / PIXELSTATE / VERTEXSTATE),
// BeginStateBlock / EndStateBlock sparse delta recording, ApplyStateBlock,
// CaptureStateBlock, and DeleteStateBlock, with strict COM refcounting on bound textures.
class StateBlockManager final {
public:
    StateBlockManager() = default;
    ~StateBlockManager();

    StateBlockManager(const StateBlockManager&) = delete;
    StateBlockManager& operator=(const StateBlockManager&) = delete;

    void Reset() noexcept;

    bool IsRecording() const noexcept { return recording_; }
    size_t GetBlockCount() const noexcept { return blocks_.size(); }

    HRESULT CreateStateBlock(DWORD blockType, const FfpState& liveState, DWORD* outHandle);
    HRESULT BeginStateBlock(StateBlockRecord* outDiscarded = nullptr);
    HRESULT EndStateBlock(DWORD* outHandle);
    HRESULT ApplyStateBlock(
        DWORD handle,
        FfpState& liveState,
        IDirectDrawSurface7** outReplacedTextures = nullptr,
        size_t replacedCapacity = 0u,
        size_t* outReplacedCount = nullptr
    );
    HRESULT CaptureStateBlock(
        DWORD handle,
        const FfpState& liveState,
        IDirectDrawSurface7** outReplacedTextures = nullptr,
        size_t replacedCapacity = 0u,
        size_t* outReplacedCount = nullptr
    );
    HRESULT DeleteStateBlock(DWORD handle, StateBlockRecord* outDeleted = nullptr);

    // Sparse delta recorders (must be called only while IsRecording() is true).
    HRESULT RecordRenderState(DWORD stateType, DWORD value);
    HRESULT RecordTextureStageState(DWORD stage, DWORD stateType, DWORD value);
    HRESULT RecordTexture(
        DWORD stage,
        IDirectDrawSurface7* texture,
        IDirectDrawSurface7** outReplaced = nullptr
    );
    HRESULT RecordTransform(DWORD transformType, const D3DMATRIX& matrix);
    HRESULT RecordMaterial(const D3DMATERIAL7& material);
    HRESULT RecordLight(DWORD lightIndex, const D3DLIGHT7& light);
    HRESULT RecordLightEnable(DWORD lightIndex, BOOL enable);
    HRESULT RecordViewport(const D3DVIEWPORT7& viewport);

private:
    DWORD AllocateHandle() noexcept;

    bool recording_ = false;
    StateBlockRecord recordingBlock_;
    DWORD nextHandle_ = 1u;
    std::unordered_map<DWORD, StateBlockRecord> blocks_;
};

// Convenience dispatch helpers: record into StateBlockManager when recording,
// otherwise mutate live FfpState directly.
HRESULT DispatchSetRenderState(FfpState& live, StateBlockManager& sb, DWORD stateType, DWORD value);
HRESULT DispatchSetTextureStageState(FfpState& live, StateBlockManager& sb, DWORD stage, DWORD stateType, DWORD value);
HRESULT DispatchSetTexture(
    FfpState& live,
    StateBlockManager& sb,
    DWORD stage,
    IDirectDrawSurface7* texture,
    IDirectDrawSurface7** outReplaced = nullptr
);
HRESULT DispatchSetTransform(FfpState& live, StateBlockManager& sb, DWORD transformType, const D3DMATRIX& matrix);
HRESULT DispatchSetMaterial(FfpState& live, StateBlockManager& sb, const D3DMATERIAL7& material);
HRESULT DispatchSetLight(FfpState& live, StateBlockManager& sb, DWORD lightIndex, const D3DLIGHT7& light);
HRESULT DispatchSetLightEnable(FfpState& live, StateBlockManager& sb, DWORD lightIndex, BOOL enable);
HRESULT DispatchSetViewport(FfpState& live, StateBlockManager& sb, const D3DVIEWPORT7& viewport);

// ---------------------------------------------------------------------------
// Hashed D3D11 State-Object Caches (Blend, DepthStencil, Rasterizer, Sampler)
// ---------------------------------------------------------------------------

struct BlendStateKey {
    uint8_t blendEnable = 0;
    uint8_t srcBlend = static_cast<uint8_t>(kD3DBLEND_ONE);
    uint8_t dstBlend = static_cast<uint8_t>(kD3DBLEND_ZERO);
    uint8_t pad = 0;

    bool operator==(const BlendStateKey& o) const noexcept {
        return blendEnable == o.blendEnable && srcBlend == o.srcBlend && dstBlend == o.dstBlend;
    }
};
static_assert(sizeof(BlendStateKey) == 4, "BlendStateKey must be 4 bytes");

struct DepthStencilStateKey {
    uint8_t depthEnable = 1;
    uint8_t depthWriteEnable = 1;
    uint8_t depthFunc = static_cast<uint8_t>(kD3DCMP_LESSEQUAL);
    uint8_t pad = 0;

    bool operator==(const DepthStencilStateKey& o) const noexcept {
        return depthEnable == o.depthEnable &&
               depthWriteEnable == o.depthWriteEnable &&
               depthFunc == o.depthFunc;
    }
};
static_assert(sizeof(DepthStencilStateKey) == 4, "DepthStencilStateKey must be 4 bytes");

struct RasterizerStateKey {
    uint8_t fillMode = static_cast<uint8_t>(kD3DFILL_SOLID);
    uint8_t cullMode = static_cast<uint8_t>(kD3DCULL_CCW);
    uint8_t depthClipEnable = 1;
    int8_t depthBias = 0;

    bool operator==(const RasterizerStateKey& o) const noexcept {
        return fillMode == o.fillMode &&
               cullMode == o.cullMode &&
               depthClipEnable == o.depthClipEnable &&
               depthBias == o.depthBias;
    }
};
static_assert(sizeof(RasterizerStateKey) == 4, "RasterizerStateKey must be 4 bytes");

struct SamplerStateKey {
    uint8_t magFilter = static_cast<uint8_t>(kD3DTFG_POINT);
    uint8_t minFilter = static_cast<uint8_t>(kD3DTFN_POINT);
    uint8_t mipFilter = static_cast<uint8_t>(kD3DTFP_NONE);
    uint8_t addressU = static_cast<uint8_t>(kD3DTADDRESS_WRAP);
    uint8_t addressV = static_cast<uint8_t>(kD3DTADDRESS_WRAP);
    uint8_t maxAnisotropy = 16;
    uint16_t maxMipLevel = 0;
    uint32_t borderColor = 0;
    uint32_t lodBiasBits = 0;

    bool operator==(const SamplerStateKey& o) const noexcept {
        return magFilter == o.magFilter &&
               minFilter == o.minFilter &&
               mipFilter == o.mipFilter &&
               addressU == o.addressU &&
               addressV == o.addressV &&
               maxAnisotropy == o.maxAnisotropy &&
               maxMipLevel == o.maxMipLevel &&
               borderColor == o.borderColor &&
               lodBiasBits == o.lodBiasBits;
    }
};
static_assert(sizeof(SamplerStateKey) == 16, "SamplerStateKey must be 16 bytes");

// Extract compact state-cache keys from live FfpState.
BlendStateKey BuildBlendStateKey(const FfpState& state) noexcept;
DepthStencilStateKey BuildDepthStencilStateKey(const FfpState& state, bool hasDepthBuffer = true) noexcept;
RasterizerStateKey BuildRasterizerStateKey(const FfpState& state, bool isTransformed = false) noexcept;
SamplerStateKey BuildSamplerStateKey(
    const TextureStageState& tss,
    uint32_t configuredAnisotropy = 16u
) noexcept;

// Build D3D11 descriptors from compact keys (also exposed for direct unit testing).
D3D11_BLEND_DESC BuildD3D11BlendDesc(const BlendStateKey& key) noexcept;
D3D11_DEPTH_STENCIL_DESC BuildD3D11DepthStencilDesc(const DepthStencilStateKey& key) noexcept;
D3D11_RASTERIZER_DESC BuildD3D11RasterizerDesc(const RasterizerStateKey& key) noexcept;
D3D11_SAMPLER_DESC BuildD3D11SamplerDesc(const SamplerStateKey& key) noexcept;

struct D3D11StateCacheStats {
    size_t blendCount = 0;
    size_t depthStencilCount = 0;
    size_t rasterizerCount = 0;
    size_t samplerCount = 0;
    uint64_t hits = 0;
    uint64_t misses = 0;
    uint64_t resets = 0;
};

// Render-thread hashed cache of D3D11 Blend, DepthStencil, Rasterizer, and Sampler objects.
// Automatically resets when bound to a different ID3D11Device (device recreation).
// Never touches D3D11Backend::g_liveGpuResourceCount (internal pipeline objects).
class D3D11StateCache final {
public:
    D3D11StateCache() = default;
    ~D3D11StateCache();

    D3D11StateCache(const D3D11StateCache&) = delete;
    D3D11StateCache& operator=(const D3D11StateCache&) = delete;

    void Reset() noexcept;

    ID3D11BlendState* GetBlendState(ID3D11Device* device, const BlendStateKey& key);
    ID3D11DepthStencilState* GetDepthStencilState(ID3D11Device* device, const DepthStencilStateKey& key);
    ID3D11RasterizerState* GetRasterizerState(ID3D11Device* device, const RasterizerStateKey& key);
    ID3D11SamplerState* GetSamplerState(ID3D11Device* device, const SamplerStateKey& key);

    D3D11StateCacheStats GetStats() const noexcept;

private:
    struct KeyHasher {
        size_t operator()(const BlendStateKey& k) const noexcept;
        size_t operator()(const DepthStencilStateKey& k) const noexcept;
        size_t operator()(const RasterizerStateKey& k) const noexcept;
        size_t operator()(const SamplerStateKey& k) const noexcept;
    };

    void EnsureDeviceTag(ID3D11Device* device) noexcept;

    ID3D11Device* deviceTag_ = nullptr;
    std::unordered_map<BlendStateKey, ID3D11BlendState*, KeyHasher> blendCache_;
    std::unordered_map<DepthStencilStateKey, ID3D11DepthStencilState*, KeyHasher> depthStencilCache_;
    std::unordered_map<RasterizerStateKey, ID3D11RasterizerState*, KeyHasher> rasterizerCache_;
    std::unordered_map<SamplerStateKey, ID3D11SamplerState*, KeyHasher> samplerCache_;

    uint64_t hits_ = 0;
    uint64_t misses_ = 0;
    uint64_t resets_ = 0;
};

} // namespace bw::dx7
