#pragma once

#include "dx7/dx7_abi.h"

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
    const std::string& GetAdapterName() const noexcept { return adapterName_; }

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
    void ReleaseSwapChain();
    void ReleasePresentPipeline();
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

    std::vector<uint8_t> uploadScratch_;
    std::vector<uint8_t> readbackScratch_;

    mutable std::atomic<bool> deviceLost_{false};
    uint32_t lastPresentSyncInterval_ = 0;
    ULONG lastShutdownDeviceRefCount_ = 0;
    D3D11SurfaceSyncStats stats_{};
};

} // namespace bw::dx7

