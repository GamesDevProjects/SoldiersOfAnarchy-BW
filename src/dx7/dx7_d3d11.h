#pragma once

#include "dx7/dx7_abi.h"
#include "dx7/dx7_assets.h"
#include "dx7/dx7_blast_mask.h"
#include "dx7/dx7_config.h"
#ifdef BW_ENABLE_CAPTURE_AB
#include "dx7/dx7_capture.h"
#endif
#include "dx7/dx7_grass.h"
#include "dx7/dx7_instanced_mesh.h"
#include "dx7/dx7_pbr.h"
#include "dx7/dx7_shaders.h"
#include "dx7/dx7_skinned_char.h"
#include "dx7/dx7_state.h"
#include "dx7/dx7_surface.h"
#include "dx7/dx7_vfx.h"

#include <d3d11.h>
#include <dxgi.h>

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace bw::dx7 {

class Dx7Surface;

struct D3D11BackendOptions {
    bool forceWarp = false;
    bool debugLayer = false;
    bool overrideVSync = false;
    bool vsyncValue = true;
    bool forceFeatureLevel100 = false;
    bool forceInitFailureForTest = false;
    bool forceInitBadAllocForTest = false;
    bool forceLateInitBadAllocForTest = false;
};

struct D3D11SurfaceSyncStats {
    uint64_t textureAllocations = 0;
    uint64_t mipUploads = 0;
    uint64_t syncCalls = 0;
    uint64_t presentCalls = 0;
    uint64_t resizeCalls = 0;
    uint64_t gpuReadbacks = 0;
    uint64_t backgroundThreadReadbacks = 0;
    uint64_t csmPassesRendered = 0;
    uint64_t csmCasterDraws = 0;
    uint64_t ssaoPassesRendered = 0;
    uint64_t fxaaPassesRendered = 0;
    uint64_t lootOverlayPassesRendered = 0;
    uint64_t lootMarkersRendered = 0;
    uint64_t pauseOverlayPassesRendered = 0;
    uint64_t pauseSegmentsRendered = 0;
    uint64_t pauseMarkersRendered = 0;
    uint64_t pauseBannersRendered = 0;
    uint64_t achievementToastsRendered = 0;
    uint64_t grassPassesRendered = 0;
    uint64_t grassDrawCalls = 0;
    uint64_t grassTuftsSubmitted = 0;
    uint64_t pbrDrawsRendered = 0;
    uint64_t instancedMeshCsmBatches = 0;
    uint64_t instancedMeshMainBatches = 0;
    uint64_t instancedMeshInstances = 0;
    uint64_t instancedMeshHidden = 0;
    uint64_t skinnedCharCsmDraws = 0;
    uint64_t skinnedCharMainDraws = 0;
    uint64_t skinnedCharsRendered = 0;
    uint64_t vfxPassesRendered = 0;
    uint64_t vfxParticlesRendered = 0;
    uint64_t vfxBloomPassesRendered = 0;
    uint64_t vfxDistortionPassesRendered = 0;
    uint64_t vfxWeatherQuadsRendered = 0;
    uint64_t assetCacheClears = 0;
};

struct DynamicRingStats {
    uint32_t capacity = 0;
    uint32_t writeOffset = 0;
    uint64_t uploads = 0;
    uint64_t discards = 0;
    uint64_t noOverwrites = 0;
    uint64_t grows = 0;
};

// Pure QPC frame-pacing step computed for MaxFPS throttling (unit-testable).
struct FramePacerStep {
    int64_t nextTargetTick = 0;
    int64_t remainingTicks = 0;
    uint32_t sleepMs = 0u;
    bool shouldWait = false;
};

// Computes the next QPC target tick and coarse Sleep duration for a MaxFPS frame cap.
// Returns a no-op step when maxFps <= 0 or qpcFreq <= 0; clamps drift after stalls/hitches.
FramePacerStep ComputeFramePacerStep(
    int64_t nowTick,
    int64_t lastTargetTick,
    int64_t qpcFreq,
    int maxFps,
    int64_t coarseMarginMs = 2
) noexcept;

// Dynamic D3D11 ring upload buffer using D3D11_USAGE_DYNAMIC with DISCARD on wrap/grow
// and NO_OVERWRITE on append. Internal backend resource (does not touch g_liveGpuResourceCount).
class DynamicUploadRing final {
public:
    DynamicUploadRing() = default;
    ~DynamicUploadRing() { Release(); }

    DynamicUploadRing(const DynamicUploadRing&) = delete;
    DynamicUploadRing& operator=(const DynamicUploadRing&) = delete;

    bool Initialize(ID3D11Device* device, UINT bindFlags, uint32_t initialCapacity);
    void Release() noexcept;

    bool IsValid() const noexcept { return buffer_ != nullptr && capacity_ > 0u; }
    DynamicRingStats GetStats() const noexcept;

    bool Upload(
        ID3D11Device* device,
        ID3D11DeviceContext* context,
        const void* data,
        uint32_t byteSize,
        uint32_t alignment,
        ID3D11Buffer*& outBuffer,
        uint32_t& outByteOffset
    );

private:
    bool AllocateBuffer(ID3D11Device* device, uint32_t byteCapacity);

    ID3D11Buffer* buffer_ = nullptr;
    UINT bindFlags_ = 0;
    uint32_t capacity_ = 0;
    uint32_t writeOffset_ = 0;
    bool needsDiscard_ = true;

    uint64_t uploads_ = 0;
    uint64_t discards_ = 0;
    uint64_t noOverwrites_ = 0;
    uint64_t grows_ = 0;
};

// Manages the D3D11 device, immediate context, DXGI swapchain, fullscreen present quad
// pipeline (compiled via d3dcompiler_47), and lazy surface GPU synchronization.
//
// Threading contract:
// - All methods touching ID3D11DeviceContext, scratch buffers, dynamic rings, constant
//   buffers, stateCache_, or stats_ are serialized under contextMutex_ (and
//   ID3D10Multithread::SetMultithreadProtected(TRUE) is enabled as defense-in-depth).
// - Strict lock order: Dx7Direct3DDevice::deviceMutex_ -> Dx7DirectDraw::backendMutex_ ->
//   D3D11Backend::contextMutex_ -> Dx7Surface::gpuMutex_ -> Dx7Surface::mutex_.
// - Surface GPU COM objects (ID3D11Texture2D / SRV / RTV / DSV) are owned by Dx7Surface
//   and released deterministically before ID3D11Device teardown.
class D3D11Backend final {
public:
    // Scoped active-operation lease keeping all local ComRef<T> handles, capture enqueues,
    // and blast-mask syncs strictly bounded before RestoreAllSurfaces() / Shutdown() tears
    // down the D3D11 device (without ever acquiring deviceMutex_ under backendMutex_).
    class ScopedOperation final {
    public:
        ScopedOperation() noexcept = default;
        ~ScopedOperation() noexcept { Reset(); }

        ScopedOperation(const ScopedOperation&) = delete;
        ScopedOperation& operator=(const ScopedOperation&) = delete;

        ScopedOperation(ScopedOperation&& other) noexcept
            : backend_(std::move(other.backend_)) {}

        ScopedOperation& operator=(ScopedOperation&& other) noexcept {
            if (this != &other) {
                Reset();
                backend_ = std::move(other.backend_);
            }
            return *this;
        }

        explicit operator bool() const noexcept { return backend_ != nullptr; }
        D3D11Backend* Get() const noexcept { return backend_.get(); }
        D3D11Backend* operator->() const noexcept { return backend_.get(); }
        const std::shared_ptr<D3D11Backend>& Shared() const noexcept { return backend_; }

        void Reset() noexcept {
            if (backend_) {
                D3D11Backend* raw = backend_.get();
                raw->ExitOperation();
                backend_.reset();
            }
        }

    private:
        friend class D3D11Backend;
        explicit ScopedOperation(std::shared_ptr<D3D11Backend> backend) noexcept
            : backend_(std::move(backend)) {}

        std::shared_ptr<D3D11Backend> backend_;
    };

    static ScopedOperation TryEnterOperation(std::shared_ptr<D3D11Backend> backend) noexcept;
    void DrainActiveOperationsForShutdown() noexcept;

    D3D11Backend() = default;
    ~D3D11Backend();

    D3D11Backend(const D3D11Backend&) = delete;
    D3D11Backend& operator=(const D3D11Backend&) = delete;

    // Initializes ID3D11Device, immediate context, DXGI factory, and present quad shaders.
    // Safe to call repeatedly when already initialized.
    // When initialBlastMask is provided and valid, adopts it strictly before registering
    // bridge persistence callbacks (and leaves it untouched if initialization fails).
    bool Initialize(
        const D3D11BackendOptions& options,
        BlastMaskCpuSnapshot* initialBlastMask = nullptr
    );

    // Deterministically releases swapchain, shaders, pipeline states, context, and device.
    // Callers should release all live surface GPU resources prior to calling Shutdown().
    void Shutdown();

    bool IsInitialized() const noexcept {
        std::lock_guard<std::recursive_mutex> lock(contextMutex_);
        return device_ != nullptr && context_ != nullptr;
    }
    bool IsDeviceLost() const noexcept;
    void SimulateDeviceLostForTest() noexcept;
    void SetForceDepthSrvFailureForTest(bool force) noexcept;
    bool IsMultithreadProtected() const noexcept {
        std::lock_guard<std::recursive_mutex> lock(contextMutex_);
        return multithreadProtected_;
    }
    std::unique_lock<std::recursive_mutex> AcquireContextLock() const {
        return std::unique_lock<std::recursive_mutex>(contextMutex_);
    }
    DWORD GetRenderThreadId() const noexcept { return renderThreadId_.load(std::memory_order_acquire); }
    bool IsOnRenderThread() const noexcept {
        const DWORD rtid = renderThreadId_.load(std::memory_order_acquire);
        return rtid != 0u && rtid == GetCurrentThreadId();
    }

    ID3D11Device* GetDevice() const noexcept { return device_; }
    ID3D11DeviceContext* GetContext() const noexcept { return context_; }
    IDXGISwapChain* GetSwapChain() const noexcept { return swapChain_; }
    ID3D11RenderTargetView* GetBackBufferRtv() const noexcept { return backBufferRtv_; }

    D3D_DRIVER_TYPE GetDriverType() const noexcept { return driverType_; }
    D3D_FEATURE_LEVEL GetFeatureLevel() const noexcept { return featureLevel_; }
    bool IsDebugLayerActive() const noexcept { return debugLayerActive_; }
    bool ArePresentShadersReady() const noexcept {
        std::lock_guard<std::recursive_mutex> lock(contextMutex_);
        return presentVs_ != nullptr && presentPs_ != nullptr;
    }
    bool AreFfpShadersReady() const noexcept {
        std::lock_guard<std::recursive_mutex> lock(contextMutex_);
        return ffpVs_ != nullptr && ffpPs_ != nullptr && ffpInputLayout_ != nullptr &&
               ffpVsCb_ != nullptr && ffpPsCb_ != nullptr && dynamicLightsCb_ != nullptr &&
               rotorShadowCb_ != nullptr;
    }
    bool ArePbrShadersReady() const noexcept {
        std::lock_guard<std::recursive_mutex> lock(contextMutex_);
        return AreFfpShadersReady() && pbrPs_ != nullptr && pbrMatCb_ != nullptr;
    }
    bool AreShadowShadersReady() const noexcept {
        std::lock_guard<std::recursive_mutex> lock(contextMutex_);
        return featureLevel_ >= D3D_FEATURE_LEVEL_10_1 &&
               shadowVs_ != nullptr && shadowPs_ != nullptr && shadowPassCb_ != nullptr &&
               csmTerrainCb_ != nullptr && csmCmpSampler_ != nullptr &&
               shadowRs_ != nullptr && shadowDss_ != nullptr;
    }
    bool ArePostProcessShadersReady() const noexcept {
        std::lock_guard<std::recursive_mutex> lock(contextMutex_);
        return postVs_ != nullptr && ssaoPs_ != nullptr && ssaoBlurPs_ != nullptr &&
               ssaoCompositePs_ != nullptr && fxaaPs_ != nullptr &&
               ssaoCb_ != nullptr && fxaaCb_ != nullptr && ssaoMultiplyBs_ != nullptr;
    }
    bool AreGrassShadersReady() const noexcept {
        std::lock_guard<std::recursive_mutex> lock(contextMutex_);
        return grassPass_.IsReady();
    }
    bool AreInstancedMeshShadersReady() const noexcept {
        std::lock_guard<std::recursive_mutex> lock(contextMutex_);
        return instancedMeshPass_.IsReady();
    }
    bool AreSkinnedCharShadersReady() const noexcept {
        std::lock_guard<std::recursive_mutex> lock(contextMutex_);
        return skinnedCharPass_.IsReady();
    }
    bool AreVfxShadersReady() const noexcept {
        std::lock_guard<std::recursive_mutex> lock(contextMutex_);
        return vfxPass_.IsReady();
    }
    bool IsVfxAssetsAvailable() const noexcept {
        std::lock_guard<std::recursive_mutex> lock(contextMutex_);
        if (!vfxPass_.IsReady()) {
            return false;
        }
        if (vfxPass_.HasLoadedAssets()) {
            return true;
        }
        const GraphicsConfig effGraphics = overrideGraphicsConfig_
            ? graphicsConfigOverride_
            : GetDx7Config().graphics;
        return effGraphics.vfxWeather && vfxPass_.HasWeatherPresets();
    }
    bool AreLootOverlayShadersReady() const noexcept {
        std::lock_guard<std::recursive_mutex> lock(contextMutex_);
        return lootOverlayVs_ != nullptr && lootOverlayPs_ != nullptr &&
               lootOverlayInputLayout_ != nullptr && lootOverlayBs_ != nullptr &&
               vertexRing_.IsValid();
    }
#ifdef BW_ENABLE_CAPTURE_AB
    bool AreCaptureDownsampleShadersReady() const noexcept {
        std::lock_guard<std::recursive_mutex> lock(contextMutex_);
        return captureDownVs_ != nullptr && captureDownPs_ != nullptr &&
               captureDownCb_ != nullptr && linearSampler_ != nullptr &&
               presentRs_ != nullptr && presentDss_ != nullptr && presentBs_ != nullptr;
    }
#endif
    uint32_t GetSsaoTargetWidth() const noexcept { return ssaoWidth_; }
    uint32_t GetSsaoTargetHeight() const noexcept { return ssaoHeight_; }
    uint32_t GetFxaaScratchWidth() const noexcept { return fxaaWidth_; }
    uint32_t GetFxaaScratchHeight() const noexcept { return fxaaHeight_; }
#ifdef BW_ENABLE_CAPTURE_AB
    uint32_t GetCaptureScratchWidth() const noexcept { return captureScratchWidth_; }
    uint32_t GetCaptureScratchHeight() const noexcept { return captureScratchHeight_; }
    uint32_t GetCaptureRingWidth() const noexcept { return captureRingWidth_; }
    uint32_t GetCaptureRingHeight() const noexcept { return captureRingHeight_; }
    ID3D11Texture2D* GetCaptureScratchColorTexture() const noexcept { return captureScratchColorTex_; }
    ID3D11RenderTargetView* GetCaptureScratchRtv() const noexcept { return captureScratchRtv_; }
    ID3D11DepthStencilView* GetCaptureScratchDsv() const noexcept { return captureScratchDsv_; }
    ComRef<ID3D11Texture2D> AcquireCaptureScratchColorTexture() const noexcept {
        std::lock_guard<std::recursive_mutex> lock(contextMutex_);
        return ComRef<ID3D11Texture2D>::CopyFrom(captureScratchColorTex_);
    }
    ComRef<ID3D11RenderTargetView> AcquireCaptureScratchRtv() const noexcept {
        std::lock_guard<std::recursive_mutex> lock(contextMutex_);
        return ComRef<ID3D11RenderTargetView>::CopyFrom(captureScratchRtv_);
    }
    ComRef<ID3D11DepthStencilView> AcquireCaptureScratchDsv() const noexcept {
        std::lock_guard<std::recursive_mutex> lock(contextMutex_);
        return ComRef<ID3D11DepthStencilView>::CopyFrom(captureScratchDsv_);
    }
#endif
    uint32_t GetCsmResolution() const noexcept { return csmResolution_; }
    ID3D11ShaderResourceView* GetCsmSrv() const noexcept { return csmSrv_; }
    const std::string& GetAdapterName() const noexcept { return adapterName_; }

#ifdef BW_ENABLE_CAPTURE_AB
    Dx7CaptureController& GetCaptureController() noexcept { return captureController_; }
    const Dx7CaptureController& GetCaptureController() const noexcept { return captureController_; }
#endif

    ID3D11VertexShader* GetFfpVertexShader() const noexcept { return ffpVs_; }
    ID3D11PixelShader* GetFfpPixelShader() const noexcept { return ffpPs_; }
    ID3D11InputLayout* GetFfpInputLayout() const noexcept { return ffpInputLayout_; }
    ID3D11Buffer* GetFfpVsConstantBuffer() const noexcept { return ffpVsCb_; }
    ID3D11Buffer* GetFfpPsConstantBuffer() const noexcept { return ffpPsCb_; }

    D3D11StateCache& GetStateCache() noexcept { return stateCache_; }
    const D3D11StateCache& GetStateCache() const noexcept { return stateCache_; }
    Dx7AssetManager& GetAssetManager() noexcept { return assetManager_; }
    const Dx7AssetManager& GetAssetManager() const noexcept { return assetManager_; }
    Dx7PbrRegistry& GetPbrRegistry() noexcept { return pbrRegistry_; }
    const Dx7PbrRegistry& GetPbrRegistry() const noexcept { return pbrRegistry_; }
    Dx7InstancedMeshPass& GetInstancedMeshPass() noexcept { return instancedMeshPass_; }
    const Dx7InstancedMeshPass& GetInstancedMeshPass() const noexcept { return instancedMeshPass_; }
    Dx7SkinnedCharPass& GetSkinnedCharPass() noexcept { return skinnedCharPass_; }
    const Dx7SkinnedCharPass& GetSkinnedCharPass() const noexcept { return skinnedCharPass_; }
    Dx7VfxPass& GetVfxPass() noexcept { return vfxPass_; }
    const Dx7VfxPass& GetVfxPass() const noexcept { return vfxPass_; }
    Dx7BlastMask& GetBlastMask() noexcept { return blastMask_; }
    const Dx7BlastMask& GetBlastMask() const noexcept { return blastMask_; }
    DynamicRingStats GetVertexRingStats() const noexcept {
        std::lock_guard<std::recursive_mutex> lock(contextMutex_);
        return vertexRing_.GetStats();
    }
    DynamicRingStats GetIndexRingStats() const noexcept {
        std::lock_guard<std::recursive_mutex> lock(contextMutex_);
        return indexRing_.GetStats();
    }

    // Dynamic vertex/index ring upload helpers (D3D11_USAGE_DYNAMIC DISCARD / NO_OVERWRITE).
    bool UploadDynamicVertices(
        const void* data,
        uint32_t byteSize,
        uint32_t alignment,
        ID3D11Buffer*& outBuffer,
        uint32_t& outByteOffset
    );
    bool UploadDynamicIndices(
        const void* data,
        uint32_t byteSize,
        uint32_t alignment,
        ID3D11Buffer*& outBuffer,
        uint32_t& outByteOffset
    );

    // Updates FFP VS/PS constant buffers via Map(WRITE_DISCARD).
    bool UpdateFfpConstants(const FfpVsConstants& vsCb, const FfpPsConstants& psCb);

    // Updates CsmTerrainCB (b2) via Map(WRITE_DISCARD).
    bool UpdateCsmTerrainConstants(const CsmTerrainConstants& csmCb);

    // Updates DynamicLightsCB (b3) via Map(WRITE_DISCARD).
    bool UpdateDynamicLightsConstants(const DynamicLightsConstants& dynCb);

    // Updates RotorShadowCB (b6) via Map(WRITE_DISCARD) and clears it when inactive.
    bool UpdateRotorShadowConstants(const RotorShadowConstants& cb);
    void ClearRotorShadowConstantsIfActive() noexcept;

    // Stage 5.6 world-space blast/fire burn mask sync & BlastMaskCB (b5) upload helpers.
    bool DrainAndSyncBlastMask();
    bool QueryBlastMaskState(float& outMapW, float& outMapH, bool& outHasAnyBurn) const noexcept;
    bool DetachAndTakeBlastMaskSnapshot(BlastMaskCpuSnapshot& outSnapshot) noexcept;
    using BlastTestHook = void(*)(void* userData);
    void SetBlastLoadEnterHookForTest(BlastTestHook hook, void* userData) noexcept;
    void SetBlastSnapshotBeforeDetachHookForTest(BlastTestHook hook, void* userData) noexcept;
    bool UpdateBlastMaskConstants(const BlastMaskConstants& cb);
    void ClearBlastMaskConstantsIfActive() noexcept;

    // Lazily allocates (or reallocates on resolution change) the 3-slice D32_FLOAT CSM
    // Texture2DArray, per-cascade DSVs, and R32_FLOAT Texture2DArray SRV.
    bool EnsureCsmResources(uint32_t resolution);

    // Shadow pass execution helpers (3 cascades rendered during EndScene before main color replay).
    bool BeginCsmCascadePass(uint32_t cascadeIndex, uint32_t resolution);
    bool DrawCsmCaster(
        const FfpState& state,
        const D3DMATRIX& lightViewProj,
        D3D11_PRIMITIVE_TOPOLOGY topology,
        const NormalizedFfpVertex* vertices,
        uint32_t vertexCount,
        const uint16_t* indices,
        uint32_t indexCount,
        ID3D11ShaderResourceView* tex0 = nullptr
    );
    void EndCsmCascadePass() noexcept;

    // Resolves a Stage 6 PBR material for a tagged Stage-0 surface if HdContent is enabled.
    bool ResolvePbrMaterialForSurface(
        const Dx7Surface* tex0Surface,
        uint32_t modelTagHash,
        bool alphaTestActive,
        ResolvedPbrMaterial& outMaterial
    );

    // Binds the full FFP (or Stage 6 PBR when pbrMat != nullptr) pipeline state.
    bool BindFfpPipeline(
        const FfpState& state,
        DWORD fvf,
        ID3D11RenderTargetView* targetRtv,
        ID3D11DepthStencilView* targetDsv,
        ID3D11ShaderResourceView* tex0,
        ID3D11ShaderResourceView* tex1,
        uint32_t anisotropyOverride = 0u,
        const CsmTerrainConstants* csmCb = nullptr,
        float fogDensityOverride = -1.0f,
        const ResolvedPbrMaterial* pbrMat = nullptr
    );

    // Uploads normalized FFP vertices (and optional 16-bit indices) through the dynamic ring
    // buffers, binds FfpState via hashed state caches + FFP/PBR shaders, and submits one draw call.
    bool DrawFfpPrimitives(
        const FfpState& state,
        DWORD fvf,
        D3D11_PRIMITIVE_TOPOLOGY topology,
        const NormalizedFfpVertex* vertices,
        uint32_t vertexCount,
        const uint16_t* indices,
        uint32_t indexCount,
        ID3D11RenderTargetView* targetRtv,
        ID3D11DepthStencilView* targetDsv,
        ID3D11ShaderResourceView* tex0 = nullptr,
        ID3D11ShaderResourceView* tex1 = nullptr,
        uint32_t anisotropyOverride = 0u,
        const CsmTerrainConstants* csmCb = nullptr,
        float fogDensityOverride = -1.0f,
        const ResolvedPbrMaterial* pbrMat = nullptr
    );

    HWND GetSwapChainHwnd() const noexcept { return swapChainHwnd_; }
    uint32_t GetSwapChainWidth() const noexcept { return swapChainWidth_; }
    uint32_t GetSwapChainHeight() const noexcept { return swapChainHeight_; }
    bool IsSwapChainExclusiveFullscreen() const noexcept { return swapChainExclusive_; }

    uint32_t GetLastPresentSyncInterval() const noexcept {
        std::lock_guard<std::recursive_mutex> lock(contextMutex_);
        return lastPresentSyncInterval_;
    }
    int GetLastPresentMaxFps() const noexcept {
        std::lock_guard<std::recursive_mutex> lock(contextMutex_);
        return lastPresentMaxFps_;
    }
    ULONG GetLastShutdownDeviceRefCount() const noexcept { return lastShutdownDeviceRefCount_; }
    D3D11SurfaceSyncStats GetStats() const noexcept {
        std::lock_guard<std::recursive_mutex> lock(contextMutex_);
        return stats_;
    }

    void SetVSyncOverride(bool enabled, bool vsyncValue) noexcept;
    bool GetEffectiveVSync() const noexcept;

    void SetShadowsConfigOverride(bool enabled, const ShadowsConfig& cfg) noexcept;
    ShadowsConfig GetEffectiveShadowsConfig() const noexcept;

    void SetTerrainConfigOverride(bool enabled, const TerrainConfig& cfg) noexcept;
    TerrainConfig GetEffectiveTerrainConfig() const noexcept;
    void MaybeReloadGrassConfig() noexcept;

    void SetGraphicsConfigOverride(bool enabled, const GraphicsConfig& cfg) noexcept;
    GraphicsConfig GetEffectiveGraphicsConfig() const noexcept;

    void SetAssetBaseDirOverride(bool enabled, const std::wstring& baseDir = L"");
    std::wstring GetEffectiveAssetBaseDir() const;

#ifdef BW_ENABLE_CAPTURE_AB
    void SetCaptureConfigOverride(bool enabled, const Dx7CaptureConfig& cfg) noexcept;
    Dx7CaptureConfig GetEffectiveCaptureConfig() const noexcept;

    // Samples live 32-bit VAS, process RAM, local GPU VRAM (transient DXGIAdapter3 query),
    // and D3D11 PBR/mesh cache counters for the F1-hold Capture help overlay.
    void SampleCaptureHelpTelemetry(CaptureHelpTelemetry& out) const noexcept;

    // Lazily allocates (or resizes) reusable scratch R8G8B8A8_UNORM color + D32_FLOAT depth
    // targets used by Pass A (Vanilla) during dual-pass WorldEnd capture.
    bool EnsureCaptureScratchTargets(uint32_t width, uint32_t height);

    // Prepares capture scratch targets with the same initial color/depth state as mainBackbuffer
    // before recorded commands replay (copies initial color if no full clear; clears depth to 1.0).
    bool PrepareCaptureScratchFromBackbuffer(
        Dx7Surface* mainBackbuffer,
        bool hasFullColorClear,
        bool hasFullDepthClear
    );

    void ReleaseCaptureScratchTargets() noexcept;

    // 3-slot async D3D11 staging ring buffer for zero-stall dual-pass video capture.
    static constexpr uint32_t kCaptureAsyncRingSize = 3u;

    // Lazily allocates (or reallocates on dimension change) the GPU downsample RTs and
    // 3-slot paired D3D11_USAGE_STAGING textures (R8G8B8A8_UNORM, captureW x captureH).
    bool EnsureCaptureAsyncRing(uint32_t captureW, uint32_t captureH);
    void ReleaseCaptureAsyncRing() noexcept;

    // GPU-downsamples vanillaTex -> downA and bwTex -> downB, copies into the active staging
    // ring slot, and once the 2-frame prime completes, reads back the oldest ready slot
    // (written 2 frames earlier) into compact RGBA8 buffers outVanillaRgba / outBwRgba.
    // Preserves caller vector capacities so recycled buffer pools incur zero heap churn.
    bool SubmitCaptureVideoRingPair(
        ID3D11Texture2D* vanillaTex,
        ID3D11Texture2D* bwTex,
        uint32_t captureW,
        uint32_t captureH,
        std::vector<uint8_t>& outVanillaRgba,
        std::vector<uint8_t>& outBwRgba,
        bool& outHasReadback
    );

    // Drains the oldest remaining in-flight slot from the 3-slot async staging ring in exact
    // FIFO order. Returns false once the ring is empty (or if device lost).
    bool DrainNextCaptureVideoRingPair(
        std::vector<uint8_t>& outVanillaRgba,
        std::vector<uint8_t>& outBwRgba,
        uint32_t& outWidth,
        uint32_t& outHeight
    );
#endif

    // Creates or resizes the DXGI swapchain for the given HWND and target dimensions.
    bool EnsureSwapChain(HWND hwnd, uint32_t width, uint32_t height, bool exclusiveFullscreen);

    // Exits DXGI exclusive fullscreen state if active (used by FlipToGDISurface / RestoreDisplayMode / Shutdown).
    void ExitFullscreenIfActive();

    // Render-thread lazy CPU -> GPU synchronization for color surfaces (including mipmap chains
    // and root DDCKEY_SRCBLT colorkey inheritance). Acquire* variants return AddRef'd ComRef<T>
    // views captured atomically under Dx7Surface::gpuMutex_ so concurrent Surface::Restore() cannot
    // release the underlying COM objects while in use; raw wrappers are preserved for single-threaded tests.
    ComRef<ID3D11ShaderResourceView> AcquireSurfaceTextureSrv(Dx7Surface* surface, bool wantRenderTarget = false);
    ComRef<ID3D11RenderTargetView> AcquireSurfaceRtv(Dx7Surface* surface);
    ComRef<ID3D11DepthStencilView> AcquireSurfaceDsv(Dx7Surface* surface, bool shaderReadable = false);
    ComRef<ID3D11ShaderResourceView> AcquireSurfaceDepthSrv(Dx7Surface* surface);

    ID3D11ShaderResourceView* SyncSurfaceTexture(Dx7Surface* surface, bool wantRenderTarget = false);

    // Render-thread RTV allocation/sync for render-target capable color surfaces.
    ID3D11RenderTargetView* EnsureSurfaceRtv(Dx7Surface* surface);

    // Render-thread DSV allocation for depth-stencil (DDSCAPS_ZBUFFER) surfaces.
    // When shaderReadable is true (primary main backbuffer depth), allocates R32_TYPELESS
    // with D32_FLOAT DSV + R32_FLOAT SRV so post-processing (SSAO) can sample scene depth.
    ID3D11DepthStencilView* EnsureSurfaceDsv(Dx7Surface* surface, bool shaderReadable = false);

    // Ensures shader-readable R32_TYPELESS backing for a depth surface and returns its R32_FLOAT SRV.
    ID3D11ShaderResourceView* EnsureSurfaceDepthSrv(Dx7Surface* surface);

    // Executes half-res rotated-hemisphere SSAO + depth-aware separable bilateral blur +
    // multiplicative composite onto targetSurface at WorldGeometryEnd. Unbinds depth SRV before return.
    bool ExecuteSsaoPass(
        Dx7Surface* targetSurface,
        Dx7Surface* depthSurface,
        const D3DMATRIX& proj,
        const D3DVIEWPORT7& viewport,
        float ssaoStrength
    );

    // Executes Stage 5 procedural 3D GPU grass pass onto the main scene target/depth at
    // WorldGeometryEnd immediately after SSAO and strictly before particles/weather/FXAA/HUD.
    bool ExecuteGrassPass(const GrassFrameInput& input);

    // Stage 7 GPU-instanced static .glb mesh & 3D foliage pass helpers (serialized under contextMutex_).
    bool HasInstancedMeshOverrides();
    void BeginInstancedMeshFrameBatches(size_t drawCount);
    void ClearInstancedMeshFrameBatches() noexcept;
    bool HasQueuedInstancedMeshes() const noexcept;
    bool HasQueuedInstancedSubmeshesForFilter(InstancedMeshSubmeshFilter filter) const noexcept;
    bool IsInstancedMeshDrawSkipped(size_t drawIndex) const noexcept;
    bool TryInterceptInstancedMeshDraw(
        size_t drawIndex,
        uint32_t modelTagHash,
        std::string_view textureKey,
        std::string_view biome,
        const D3DMATRIX& stateWorld,
        const float fowRgb[3],
        float fadeAlpha,
        const NormalizedFfpVertex* recordedVerts,
        uint32_t recordedVertCount,
        bool& outShouldSkip
    );
    bool ExecuteInstancedMeshCsmPass(
        const D3DMATRIX& cascadeLightViewProj,
        const float csmCameraPos[3],
        float simTimeSec,
        float windScale,
        const std::vector<BwDx7GrassBender>* submittedBenders,
        bool interactiveBenders
    );
    bool ExecuteInstancedMeshMainPass(
        const InstancedMeshMainFrameParams& params,
        const CsmFrameData* csmFrame,
        const TerrainConfig* terrainCfg
    );
    bool TryExecuteInstancedMeshImmediate(
        const InstancedMeshMainFrameParams& params,
        uint32_t modelTagHash,
        std::string_view textureKey,
        std::string_view biome,
        const D3DMATRIX& stateWorld,
        const float fowRgb[3],
        float fadeAlpha,
        const NormalizedFfpVertex* recordedVerts,
        uint32_t recordedVertCount,
        bool& outShouldSkip
    );

    // Stage 8 GPU-skinned PBR combat character pass helpers & Bridge ABI v7/v8 targets.
    void BeginSkinnedCharFrame() noexcept;
    void ClearQueuedSkinnedChars() noexcept;
    bool HasQueuedSkinnedChars() const noexcept;
    bool IsSkinnedCharFastPathAllowed() const noexcept;
    bool IsSkinnedCharActiveOrQueued() noexcept;
    bool SubmitSkinnedChar(const BwSkinnedCharDrawDesc* desc);
    bool EvalCharSocket(
        uint64_t entityKey,
        uint32_t rigId,
        uint32_t animStemHash,
        float floatFrame,
        uint32_t socketId,
        float outMatrix16[16]
    );
    bool ExecuteSkinnedCharCsmPass(const D3DMATRIX& cascadeLightViewProj);
    bool ExecuteSkinnedCharMainPass(
        const SkinnedCharMainFrameParams& params,
        const CsmFrameData* csmFrame,
        const TerrainConfig* terrainCfg
    );

    // Stage 9 Tier-3 VFX simulation & Post-Grass / Pre-FXAA pass helpers (serialized under contextMutex_).
    bool HasActiveVfxVisuals() const noexcept;
    uint32_t GetActiveVfxWeatherType() const noexcept;
    void PrepareVfxFrame(
        float simTimeSec,
        const std::vector<BwDx7VfxEvent>& events,
        const std::vector<BwDx7VfxEmitter>& emitters,
        std::vector<BwDx7DynamicLight>& outDynamicLights,
        float windStrength = 0.35f,
        const BwDx7WeatherState* weatherState = nullptr
    );
    void SetVfxWeatherState(const BwDx7WeatherState* weatherState) noexcept;
    bool ExecuteVfxPass(
        Dx7Surface* targetSurface,
        Dx7Surface* depthSurface,
        const D3DMATRIX& view,
        const D3DMATRIX& proj,
        const D3DVIEWPORT7& viewport,
        const float cameraWorldPos[3],
        const float sunDir[3],
        const float sunDiffuse[3],
        const float sunAmbient[3],
        const DynamicLightsConstants* dynLightsCb = nullptr
    );
    void ResetVfxSimulation() noexcept;

    // Copies targetSurface mip 0 to a lazy scratch texture and runs single-pass FXAA back
    // into targetSurface strictly over the 3D world viewport at WorldEnd (before 2D GUI/HUD).
    bool ExecuteFxaaPass(
        Dx7Surface* targetSurface,
        const D3DVIEWPORT7& viewport
    );

    // Renders crisp resolution-scaled high-contrast diamond and corner-bracket indicators for
    // projected Mission loot markers in a single batched draw call directly onto targetSurface.
    // Must run strictly AFTER optional FXAA at WorldEnd and strictly BEFORE 2D GUI/HUD draws.
    bool ExecuteLootOverlayPass(
        Dx7Surface* targetSurface,
        const D3DVIEWPORT7& viewport,
        const ProjectedLootMarker* markers,
        uint32_t markerCount
    );

    // Renders crisp tactical active-pause route polylines, destination reticles (visually
    // distinguishing selected units from unselected allies), and failed-route X markers
    // directly onto targetSurface at WorldEnd (strictly AFTER FXAA, BEFORE 2D GUI/HUD).
    bool ExecutePauseOverlayPass(
        Dx7Surface* targetSurface,
        const D3DVIEWPORT7& viewport,
        const ProjectedPauseSegment* segments,
        uint32_t segmentCount,
        const ProjectedPauseMarker* markers,
        uint32_t markerCount
    );

    // Renders the pulsing PAUSE / ПАУЗА TopCenter banner directly onto targetRtv (called in
    // PresentSurface after blitting the game frame, and exposed for headless WARP tests).
    bool RenderPauseBannerToTarget(
        ID3D11RenderTargetView* targetRtv,
        uint32_t targetWidth,
        uint32_t targetHeight,
        const BwDx7PauseBannerState& bannerState,
        float alphaOverride = -1.0f
    );

    // Pure animation envelope for bottom-right achievement toasts:
    // 0..0.35s cubic ease-out slide-in, 0.35..3.85s hold, 3.85..4.30s fade-out.
    // Returns false once the toast lifetime has expired (>= 4.30s).
    static bool ComputeAchievementToastAnim(
        double elapsedSec,
        float& outAlpha,
        float& outSlideFrac
    ) noexcept;

    // Renders active bottom-right achievement unlock toast onto targetRtv (called in
    // PresentSurface after PauseBanner, and exposed for headless WARP tests).
    // When elapsedOverrideSec >= 0, uses that deterministic time without advancing QPC.
    bool RenderAchievementToastToTarget(
        ID3D11RenderTargetView* targetRtv,
        uint32_t targetWidth,
        uint32_t targetHeight,
        double elapsedOverrideSec = -1.0
    );

    // Unbinds PS shader resources (0..2), shaders, and OM render targets to avoid
    // SRV/RTV/DSV hazards and prevent stale bindings between 2D present, Clear, CSM, and 3D FFP draws.
    void UnbindPipelineViews() noexcept;

    // Clears cached external PBR/grass textures (assetManager_) and cached .glb GPU meshes
    // (instancedMeshPass_) between levels while keeping shaders, state caches, CPU manifests
    // (pbrRegistry_ / overrides registry), and retail Dx7Surface caches intact.
    void ClearAssetCaches() noexcept;

    // Clears color and/or depth/stencil on the target RTV/DSV over one or more clipped rects.
    // Uses native ClearRenderTargetView/ClearDepthStencilView when clearing the entire target,
    // and a clipped fullscreen-triangle quad per sub-rect on base D3D11.0 otherwise.
    bool ClearSurfaceRects(
        ID3D11RenderTargetView* targetRtv,
        ID3D11DepthStencilView* targetDsv,
        uint32_t targetWidth,
        uint32_t targetHeight,
        const RECT* rects,
        uint32_t rectCount,
        bool clearColor,
        const float colorRgba[4],
        bool clearDepth,
        float clearDepthValue,
        bool clearStencil,
        uint8_t clearStencilValue
    );

    // Renders a source Dx7Surface (lazily synced to GPU SRV) into an arbitrary RTV using the
    // fullscreen-quad HLSL pipeline. Shared by swapchain presentation and headless offscreen tests.
    bool RenderSurfaceToTarget(
        Dx7Surface* srcSurface,
        ID3D11RenderTargetView* targetRtv,
        uint32_t targetWidth,
        uint32_t targetHeight,
        const RECT* srcRect,
        const RECT* dstRect
    );

    // Renders srcSurface into dstSurface's RTV and marks dstSurface mip 0 GPU-authoritative.
    bool RenderSurfaceToSurface(
        Dx7Surface* srcSurface,
        Dx7Surface* dstSurface,
        const RECT* srcRect,
        const RECT* dstRect
    );

    // Serialized GPU -> CPU mip 0 readback for GPU-authoritative surfaces before readable CPU
    // access (Lock / GetDC / software Blt). Enforces strict lock ordering
    // (contextMutex_ -> gpuMutex_ -> mutex_). Safe from any thread (including LoadThread).
    bool ReadbackSurfaceMip0ToCpu(Dx7Surface* surface);

    // Syncs srcSurface, renders srcRect -> dstRect on the swapchain backbuffer, and calls Present().
    HRESULT PresentSurface(
        Dx7Surface* srcSurface,
        const RECT* srcRect,
        const RECT* dstRect
    );

    // Diagnostic / unit-test GPU readback helpers (staging texture copy to tightly packed RGBA8).
    bool ReadbackTexture2D(
        ID3D11Texture2D* srcTex,
        uint32_t mipLevel,
        std::vector<uint8_t>& outRgba8,
        uint32_t& outWidth,
        uint32_t& outHeight
    );
    bool ReadbackSwapChainBackBuffer(
        std::vector<uint8_t>& outRgba8,
        uint32_t& outWidth,
        uint32_t& outHeight
    );

    static int64_t GetLiveGpuResourceCount() noexcept;
    static void TrackGpuResourceCreated(int64_t count = 1) noexcept;
    static void TrackGpuResourceReleased(int64_t count = 1) noexcept;

private:
    void ExitOperation() noexcept;
    bool CreateDeviceAndContext(const D3D11BackendOptions& options);
    bool CreatePresentPipeline();
    bool CreateFfpPipeline();
    bool CreatePostProcessPipeline();
    void ReleaseSwapChain();
    void ReleasePresentPipeline();
    void ReleaseFfpPipeline();
    void ReleasePostProcessTargets() noexcept;
    void ReleasePostProcessPipeline();
    void ReleaseCsmResources() noexcept;
#ifdef BW_ENABLE_CAPTURE_AB
    void DrawCaptureStatusDotIfNeeded() noexcept;
    bool EnsureCaptureHelpOverlayTexture(
        const Dx7CaptureConfig& cfg,
        uint32_t targetHeight,
        const CaptureHelpTelemetry* telemetry
    );
    void ReleaseCaptureHelpOverlayTexture() noexcept;
    void DrawCaptureHelpOverlayIfNeeded() noexcept;
    bool DownsampleTextureToRtvLocked(
        ID3D11Texture2D* srcTex,
        ID3D11RenderTargetView* dstRtv,
        uint32_t dstW,
        uint32_t dstH
    );
    bool MapCaptureRingSlotLocked(
        uint32_t slotIndex,
        std::vector<uint8_t>& outVanillaRgba,
        std::vector<uint8_t>& outBwRgba
    );
#endif
    bool EnsureSsaoTargets(uint32_t vpWidth, uint32_t vpHeight);
    bool EnsureFxaaScratch(uint32_t width, uint32_t height);
    bool EnsurePauseBannerTexture(uint32_t language, uint32_t targetHeight);
    void ReleasePauseBannerTexture() noexcept;
    void EnsureAchievementAtlasLoaded();
    bool BuildAchievementToastTexture(const BwDx7AchievementToast& toast, uint32_t targetHeight);
    void ReleaseAchievementToastTexture() noexcept;
    void PlayAchievementChimeAsync() const noexcept;
    bool SyncSurfaceTextureLocked(
        Dx7Surface* surface,
        bool wantRenderTarget,
        ComRef<ID3D11ShaderResourceView>* outSrv,
        ComRef<ID3D11RenderTargetView>* outRtv,
        ComRef<ID3D11Texture2D>* outTex
    );
    bool EnsureSurfaceDepthLocked(
        Dx7Surface* surface,
        bool shaderReadable,
        ComRef<ID3D11DepthStencilView>* outDsv,
        ComRef<ID3D11ShaderResourceView>* outDepthSrv,
        ComRef<ID3D11Texture2D>* outDepthTex
    );
    bool CreateBackBufferRtv();
    void CheckDeviceRemoved(HRESULT hr) noexcept;
    void PacePresentFrame(int maxFps) noexcept;
    void RefreshSkinnedCharFastFlagsLocked() noexcept;
    static bool OnBridgeBlastSave(void* ctx, const wchar_t* path);
    static bool OnBridgeBlastLoad(void* ctx, const wchar_t* path);
    static bool OnBridgeSubmitSkinnedChar(void* ctx, const BwSkinnedCharDrawDesc* desc);
    static bool OnBridgeEvalCharSocket(
        void* ctx,
        uint64_t entityKey,
        uint32_t rigId,
        uint32_t animStemHash,
        float floatFrame,
        uint32_t socketId,
        float outMatrix16[16]
    );
    static VfxResolveDecision OnBridgeResolveVfxClass(
        void* ctx,
        uint32_t classIdHash,
        float scale,
        uint64_t key,
        bool isSustained,
        const uint64_t* pendingEventKeys,
        size_t pendingEventCount,
        const uint64_t* pendingEmitterKeys,
        size_t pendingEmitterCount
    );
    static bool OnBridgeResolveVfxWeather(void* ctx, uint32_t weatherType);

    D3D11BackendOptions options_{};

    ID3D11Device* device_ = nullptr;
    ID3D11DeviceContext* context_ = nullptr;
    IDXGIFactory* dxgiFactory_ = nullptr;

    D3D_DRIVER_TYPE driverType_ = D3D_DRIVER_TYPE_UNKNOWN;
    D3D_FEATURE_LEVEL featureLevel_ = D3D_FEATURE_LEVEL_11_0;
    bool debugLayerActive_ = false;
    std::string adapterName_;

    IDXGISwapChain* swapChain_ = nullptr;
    ID3D11RenderTargetView* backBufferRtv_ = nullptr;
    HWND swapChainHwnd_ = nullptr;
    uint32_t swapChainWidth_ = 0;
    uint32_t swapChainHeight_ = 0;
    bool swapChainExclusive_ = false;
    UINT swapChainFlags_ = DXGI_SWAP_CHAIN_FLAG_ALLOW_MODE_SWITCH;

    ID3D11VertexShader* presentVs_ = nullptr;
    ID3D11PixelShader* presentPs_ = nullptr;
    ID3D11Buffer* presentCb_ = nullptr;
    ID3D11SamplerState* pointSampler_ = nullptr;
    ID3D11SamplerState* linearSampler_ = nullptr;
    ID3D11RasterizerState* presentRs_ = nullptr;
    ID3D11DepthStencilState* presentDss_ = nullptr;
    ID3D11BlendState* presentBs_ = nullptr;

    // Pulsing PAUSE / ПАУЗА TopCenter banner resources (internal; never touch g_liveGpuResourceCount).
    ID3D11PixelShader* pauseBannerPs_ = nullptr;
    ID3D11Buffer* pauseBannerCb_ = nullptr;
    ID3D11BlendState* pauseBannerBs_ = nullptr;
    ID3D11Texture2D* pauseBannerTex_ = nullptr;
    ID3D11ShaderResourceView* pauseBannerSrv_ = nullptr;
    uint32_t pauseBannerLang_ = 0xFFFFFFFFu;
    uint32_t pauseBannerTargetHeight_ = 0u;
    uint32_t pauseBannerTexW_ = 0u;
    uint32_t pauseBannerTexH_ = 0u;
    bool pauseBannerWasActive_ = false;
    int64_t pauseBannerStartTick_ = 0;

    // Achievement unlock toast overlay resources (bottom-right FIFO queue, ABI v11).
    ID3D11Texture2D* achToastTex_ = nullptr;
    ID3D11ShaderResourceView* achToastSrv_ = nullptr;
    uint32_t achToastTargetHeight_ = 0u;
    uint32_t achToastTexW_ = 0u;
    uint32_t achToastTexH_ = 0u;
    bool achToastActive_ = false;
    BwDx7AchievementToast achToastCurrent_{};
    int64_t achToastStartTick_ = 0;
    bool achAtlasAttempted_ = false;
    std::vector<uint8_t> achAtlasRgba_;
    int achAtlasW_ = 0;
    int achAtlasH_ = 0;

    // Sub-rect Clear pipeline objects (base D3D11.0; never touch g_liveGpuResourceCount).
    ID3D11VertexShader* clearVs_ = nullptr;
    ID3D11PixelShader* clearPs_ = nullptr;
    ID3D11Buffer* clearCb_ = nullptr;
    ID3D11BlendState* clearNoColorBs_ = nullptr;
    ID3D11DepthStencilState* clearDepthDss_ = nullptr;

    // FFP 3D/2D pipeline objects (internal; never touch g_liveGpuResourceCount).
    ID3D11VertexShader* ffpVs_ = nullptr;
    ID3D11PixelShader* ffpPs_ = nullptr;
    ID3D11PixelShader* pbrPs_ = nullptr;
    ID3D11InputLayout* ffpInputLayout_ = nullptr;
    ID3D11Buffer* ffpVsCb_ = nullptr;
    ID3D11Buffer* ffpPsCb_ = nullptr;
    ID3D11Buffer* pbrMatCb_ = nullptr;
    ID3D11Buffer* dynamicLightsCb_ = nullptr;
    ID3D11Buffer* rotorShadowCb_ = nullptr;
    bool rotorShadowCbActive_ = false;
    DynamicUploadRing vertexRing_;
    DynamicUploadRing indexRing_;
    D3D11StateCache stateCache_;

    // 3-Cascade CSM shadow pipeline & lazy Texture2DArray (internal; never touch g_liveGpuResourceCount).
    ID3D11VertexShader* shadowVs_ = nullptr;
    ID3D11PixelShader* shadowPs_ = nullptr;
    ID3D11Buffer* shadowPassCb_ = nullptr;
    ID3D11Buffer* csmTerrainCb_ = nullptr;
    ID3D11SamplerState* csmCmpSampler_ = nullptr;
    ID3D11RasterizerState* shadowRs_ = nullptr;
    ID3D11DepthStencilState* shadowDss_ = nullptr;

    uint32_t csmResolution_ = 0u;
    ID3D11Texture2D* csmTextureArray_ = nullptr;
    ID3D11DepthStencilView* csmDsv_[kCsmCascadeCount]{};
    ID3D11ShaderResourceView* csmSrv_ = nullptr;

    // Stage 4 SSAO & 3D-only FXAA pipeline and lazy targets (internal; never touch g_liveGpuResourceCount).
    ID3D11VertexShader* postVs_ = nullptr;
    ID3D11PixelShader* ssaoPs_ = nullptr;
    ID3D11PixelShader* ssaoBlurPs_ = nullptr;
    ID3D11PixelShader* ssaoCompositePs_ = nullptr;
    ID3D11PixelShader* fxaaPs_ = nullptr;
    ID3D11Buffer* ssaoCb_ = nullptr;
    ID3D11Buffer* fxaaCb_ = nullptr;
    ID3D11BlendState* ssaoMultiplyBs_ = nullptr;

    // Stage 5 procedural 3D GPU grass renderer (internal; never touches g_liveGpuResourceCount).
    Dx7GrassPass grassPass_;

    // Stage 7 GPU-instanced static .glb mesh & 3D foliage renderer (internal; never touches g_liveGpuResourceCount).
    Dx7InstancedMeshPass instancedMeshPass_;

    // Stage 8 GPU-skinned PBR combat character renderer (internal; never touches g_liveGpuResourceCount).
    Dx7SkinnedCharPass skinnedCharPass_;

    // Stage 9 Tier-3 D3D11 VFX renderer (internal; never touches g_liveGpuResourceCount).
    Dx7VfxPass vfxPass_;

    // Stage 5.6 world-space 1024x1024 blast/fire burn mask (internal; never touches g_liveGpuResourceCount).
    Dx7BlastMask blastMask_;
    bool blastMaskCbActive_ = false;

    // Stage 5.5 reusable external texture/asset manager (internal; never touches g_liveGpuResourceCount).
    Dx7AssetManager assetManager_;
    Dx7PbrRegistry pbrRegistry_;

    // Stage 4 batched screen-space loot highlight overlay (internal; never touches g_liveGpuResourceCount).
    ID3D11VertexShader* lootOverlayVs_ = nullptr;
    ID3D11PixelShader* lootOverlayPs_ = nullptr;
    ID3D11InputLayout* lootOverlayInputLayout_ = nullptr;
    ID3D11BlendState* lootOverlayBs_ = nullptr;
    std::vector<LootOverlayVertex> lootOverlayVerts_;

    uint32_t ssaoWidth_ = 0u;
    uint32_t ssaoHeight_ = 0u;
    ID3D11Texture2D* ssaoRawTex_ = nullptr;
    ID3D11RenderTargetView* ssaoRawRtv_ = nullptr;
    ID3D11ShaderResourceView* ssaoRawSrv_ = nullptr;
    ID3D11Texture2D* ssaoBlurTex_ = nullptr;
    ID3D11RenderTargetView* ssaoBlurRtv_ = nullptr;
    ID3D11ShaderResourceView* ssaoBlurSrv_ = nullptr;

    uint32_t fxaaWidth_ = 0u;
    uint32_t fxaaHeight_ = 0u;
    ID3D11Texture2D* fxaaScratchTex_ = nullptr;
    ID3D11ShaderResourceView* fxaaScratchSrv_ = nullptr;

#ifdef BW_ENABLE_CAPTURE_AB
    // Dual-pass capture scratch targets for Pass A (Vanilla replay) (internal; never touch g_liveGpuResourceCount).
    uint32_t captureScratchWidth_ = 0u;
    uint32_t captureScratchHeight_ = 0u;
    ID3D11Texture2D* captureScratchColorTex_ = nullptr;
    ID3D11RenderTargetView* captureScratchRtv_ = nullptr;
    ID3D11ShaderResourceView* captureScratchSrv_ = nullptr;
    ID3D11Texture2D* captureScratchDepthTex_ = nullptr;
    ID3D11DepthStencilView* captureScratchDsv_ = nullptr;

    // Dual-pass video capture GPU downsample pass & 3-slot async staging ring (internal).
    ID3D11VertexShader* captureDownVs_ = nullptr;
    ID3D11PixelShader* captureDownPs_ = nullptr;
    ID3D11Buffer* captureDownCb_ = nullptr;
    uint32_t captureRingWidth_ = 0u;
    uint32_t captureRingHeight_ = 0u;
    ID3D11Texture2D* captureDownTexA_ = nullptr;
    ID3D11RenderTargetView* captureDownRtvA_ = nullptr;
    ID3D11Texture2D* captureDownTexB_ = nullptr;
    ID3D11RenderTargetView* captureDownRtvB_ = nullptr;
    ID3D11Texture2D* captureRingStagingA_[kCaptureAsyncRingSize]{};
    ID3D11Texture2D* captureRingStagingB_[kCaptureAsyncRingSize]{};
    bool captureRingHasData_[kCaptureAsyncRingSize]{};
    uint32_t captureRingWriteSlot_ = 0u;

    // Capture-mode F1-hold hotkey help overlay texture cache (internal; never touches g_liveGpuResourceCount).
    ID3D11Texture2D* captureHelpOverlayTex_ = nullptr;
    ID3D11ShaderResourceView* captureHelpOverlaySrv_ = nullptr;
    uint32_t captureHelpOverlayTargetHeight_ = 0u;
    uint64_t captureHelpOverlayContentHash_ = 0u;
    uint32_t captureHelpOverlayTexW_ = 0u;
    uint32_t captureHelpOverlayTexH_ = 0u;
    bool captureHelpOverlayWasVisible_ = false;
    uint64_t captureHelpOverlayLastSampleMs_ = 0u;
    CaptureHelpTelemetry captureHelpTelemetry_{};
#endif

    bool overrideShadowsConfig_ = false;
    ShadowsConfig shadowsConfigOverride_{};
    bool overrideTerrainConfig_ = false;
    TerrainConfig terrainConfigOverride_{};
    bool overrideGraphicsConfig_ = false;
    GraphicsConfig graphicsConfigOverride_{};
    bool overrideAssetBaseDir_ = false;
    std::wstring assetBaseDirOverride_;
#ifdef BW_ENABLE_CAPTURE_AB
    bool overrideCaptureConfig_ = false;
    Dx7CaptureConfig captureConfigOverride_{};

    Dx7CaptureController captureController_;
#endif

    mutable std::recursive_mutex contextMutex_;
    mutable std::mutex opDrainMutex_;
    std::condition_variable opDrainCv_;
    uint32_t activeOpCount_ = 0u;
    bool closingForShutdown_ = false;
    std::mutex pacerMutex_;
    int64_t pacerQpcFreq_ = 0;
    int64_t pacerLastTargetTick_ = 0;

    std::vector<uint8_t> uploadScratch_;
    std::vector<uint8_t> readbackScratch_;

    mutable std::atomic<bool> deviceLost_{false};
    std::atomic<bool> needsShutdown_{false};
    std::atomic<bool> forceDepthSrvFailureForTest_{false};
    std::atomic<BlastTestHook> blastLoadEnterHookForTest_{nullptr};
    std::atomic<void*> blastLoadEnterHookUserDataForTest_{nullptr};
    std::atomic<BlastTestHook> blastSnapshotBeforeDetachHookForTest_{nullptr};
    std::atomic<void*> blastSnapshotBeforeDetachHookUserDataForTest_{nullptr};
    std::atomic<bool> skinnedCharReadyFast_{false};
    std::atomic<bool> hdContentEnabledFast_{true};
#ifdef BW_ENABLE_CAPTURE_AB
    std::atomic<bool> captureEnabledFast_{false};
#endif
    std::atomic<DWORD> renderThreadId_{0u};
    bool multithreadProtected_ = false;
    uint32_t lastPresentSyncInterval_ = 0;
    int lastPresentMaxFps_ = 0;
    ULONG lastShutdownDeviceRefCount_ = 0;
    D3D11SurfaceSyncStats stats_{};
};

} // namespace bw::dx7

