#pragma once

#include "dx7/dx7_abi.h"
#include "dx7/dx7_shaders.h"
#include "dx7/dx7_state.h"

#include <d3d11.h>
#include <dxgi.h>

#include <atomic>
#include <cstdint>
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
};

struct D3D11SurfaceSyncStats {
    uint64_t textureAllocations = 0;
    uint64_t mipUploads = 0;
    uint64_t syncCalls = 0;
    uint64_t presentCalls = 0;
    uint64_t resizeCalls = 0;
    uint64_t gpuReadbacks = 0;
};

struct DynamicRingStats {
    uint32_t capacity = 0;
    uint32_t writeOffset = 0;
    uint64_t uploads = 0;
    uint64_t discards = 0;
    uint64_t noOverwrites = 0;
    uint64_t grows = 0;
};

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
// pipeline (compiled via d3dcompiler_47), and render-thread lazy surface GPU synchronization.
//
// Threading contract:
// - All methods touching ID3D11DeviceContext MUST be called on the render thread only.
// - Surface GPU COM objects (ID3D11Texture2D / SRV / RTV / DSV) are owned by Dx7Surface
//   and released deterministically before ID3D11Device teardown.
class D3D11Backend final {
public:
    D3D11Backend() = default;
    ~D3D11Backend();

    D3D11Backend(const D3D11Backend&) = delete;
    D3D11Backend& operator=(const D3D11Backend&) = delete;

    // Initializes ID3D11Device, immediate context, DXGI factory, and present quad shaders.
    // Safe to call repeatedly when already initialized.
    bool Initialize(const D3D11BackendOptions& options);

    // Deterministically releases swapchain, shaders, pipeline states, context, and device.
    // Callers should release all live surface GPU resources prior to calling Shutdown().
    void Shutdown();

    bool IsInitialized() const noexcept { return device_ != nullptr && context_ != nullptr; }
    bool IsDeviceLost() const noexcept;
    void SimulateDeviceLostForTest() noexcept { deviceLost_.store(true, std::memory_order_release); }

    ID3D11Device* GetDevice() const noexcept { return device_; }
    ID3D11DeviceContext* GetContext() const noexcept { return context_; }
    IDXGISwapChain* GetSwapChain() const noexcept { return swapChain_; }
    ID3D11RenderTargetView* GetBackBufferRtv() const noexcept { return backBufferRtv_; }

    D3D_DRIVER_TYPE GetDriverType() const noexcept { return driverType_; }
    D3D_FEATURE_LEVEL GetFeatureLevel() const noexcept { return featureLevel_; }
    bool IsDebugLayerActive() const noexcept { return debugLayerActive_; }
    bool ArePresentShadersReady() const noexcept { return presentVs_ != nullptr && presentPs_ != nullptr; }
    bool AreFfpShadersReady() const noexcept {
        return ffpVs_ != nullptr && ffpPs_ != nullptr && ffpInputLayout_ != nullptr &&
               ffpVsCb_ != nullptr && ffpPsCb_ != nullptr;
    }
    const std::string& GetAdapterName() const noexcept { return adapterName_; }

    ID3D11VertexShader* GetFfpVertexShader() const noexcept { return ffpVs_; }
    ID3D11PixelShader* GetFfpPixelShader() const noexcept { return ffpPs_; }
    ID3D11InputLayout* GetFfpInputLayout() const noexcept { return ffpInputLayout_; }
    ID3D11Buffer* GetFfpVsConstantBuffer() const noexcept { return ffpVsCb_; }
    ID3D11Buffer* GetFfpPsConstantBuffer() const noexcept { return ffpPsCb_; }

    D3D11StateCache& GetStateCache() noexcept { return stateCache_; }
    const D3D11StateCache& GetStateCache() const noexcept { return stateCache_; }
    DynamicRingStats GetVertexRingStats() const noexcept { return vertexRing_.GetStats(); }
    DynamicRingStats GetIndexRingStats() const noexcept { return indexRing_.GetStats(); }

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

    // Binds the full FFP pipeline state (shaders, input layout, constant buffers, viewport,
    // hashed Blend/DepthStencil/Rasterizer/Sampler states, SRVs, and RTV/DSV).
    bool BindFfpPipeline(
        const FfpState& state,
        DWORD fvf,
        ID3D11RenderTargetView* targetRtv,
        ID3D11DepthStencilView* targetDsv,
        ID3D11ShaderResourceView* tex0,
        ID3D11ShaderResourceView* tex1,
        uint32_t anisotropyOverride = 0u
    );

    // Uploads normalized FFP vertices (and optional 16-bit indices) through the dynamic ring
    // buffers, binds FfpState via hashed state caches + FFP shaders, and submits one draw call.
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
        uint32_t anisotropyOverride = 0u
    );

    HWND GetSwapChainHwnd() const noexcept { return swapChainHwnd_; }
    uint32_t GetSwapChainWidth() const noexcept { return swapChainWidth_; }
    uint32_t GetSwapChainHeight() const noexcept { return swapChainHeight_; }
    bool IsSwapChainExclusiveFullscreen() const noexcept { return swapChainExclusive_; }

    uint32_t GetLastPresentSyncInterval() const noexcept { return lastPresentSyncInterval_; }
    ULONG GetLastShutdownDeviceRefCount() const noexcept { return lastShutdownDeviceRefCount_; }
    D3D11SurfaceSyncStats GetStats() const noexcept { return stats_; }

    void SetVSyncOverride(bool enabled, bool vsyncValue) noexcept;
    bool GetEffectiveVSync() const noexcept;

    // Creates or resizes the DXGI swapchain for the given HWND and target dimensions.
    bool EnsureSwapChain(HWND hwnd, uint32_t width, uint32_t height, bool exclusiveFullscreen);

    // Exits DXGI exclusive fullscreen state if active (used by FlipToGDISurface / RestoreDisplayMode / Shutdown).
    void ExitFullscreenIfActive();

    // Render-thread lazy CPU -> GPU synchronization for color surfaces (including mipmap chains
    // and root DDCKEY_SRCBLT colorkey inheritance). Returns non-owning SRV (valid while surface lives
    // and until GPU resources are invalidated or released).
    ID3D11ShaderResourceView* SyncSurfaceTexture(Dx7Surface* surface, bool wantRenderTarget = false);

    // Render-thread RTV allocation/sync for render-target capable color surfaces.
    ID3D11RenderTargetView* EnsureSurfaceRtv(Dx7Surface* surface);

    // Render-thread DSV allocation for depth-stencil (DDSCAPS_ZBUFFER) surfaces.
    ID3D11DepthStencilView* EnsureSurfaceDsv(Dx7Surface* surface);

    // Unbinds PS shader resources (0..1), shaders, and OM render targets to avoid
    // SRV/RTV hazards and prevent stale bindings between 2D present, Clear, and 3D FFP draws.
    void UnbindPipelineViews() noexcept;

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

    // Render-thread GPU -> CPU mip 0 readback for GPU-authoritative surfaces before readable CPU
    // access (Lock / GetDC / software Blt). Enforces strict lock ordering (gpuMutex_ before mutex_).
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
    bool CreateDeviceAndContext(const D3D11BackendOptions& options);
    bool CreatePresentPipeline();
    bool CreateFfpPipeline();
    void ReleaseSwapChain();
    void ReleasePresentPipeline();
    void ReleaseFfpPipeline();
    bool CreateBackBufferRtv();
    void CheckDeviceRemoved(HRESULT hr) noexcept;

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

    // Sub-rect Clear pipeline objects (base D3D11.0; never touch g_liveGpuResourceCount).
    ID3D11VertexShader* clearVs_ = nullptr;
    ID3D11PixelShader* clearPs_ = nullptr;
    ID3D11Buffer* clearCb_ = nullptr;
    ID3D11BlendState* clearNoColorBs_ = nullptr;
    ID3D11DepthStencilState* clearDepthDss_ = nullptr;

    // FFP 3D/2D pipeline objects (internal; never touch g_liveGpuResourceCount).
    ID3D11VertexShader* ffpVs_ = nullptr;
    ID3D11PixelShader* ffpPs_ = nullptr;
    ID3D11InputLayout* ffpInputLayout_ = nullptr;
    ID3D11Buffer* ffpVsCb_ = nullptr;
    ID3D11Buffer* ffpPsCb_ = nullptr;
    DynamicUploadRing vertexRing_;
    DynamicUploadRing indexRing_;
    D3D11StateCache stateCache_;

    std::vector<uint8_t> uploadScratch_;
    std::vector<uint8_t> readbackScratch_;

    mutable std::atomic<bool> deviceLost_{false};
    uint32_t lastPresentSyncInterval_ = 0;
    ULONG lastShutdownDeviceRefCount_ = 0;
    D3D11SurfaceSyncStats stats_{};
};

} // namespace bw::dx7

