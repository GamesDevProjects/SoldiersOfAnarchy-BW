#pragma once

#include "dx7/dx7_abi.h"
#include "dx7/dx7_formats.h"

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

struct ID3D11DepthStencilView;
struct ID3D11Device;
struct ID3D11RenderTargetView;
struct ID3D11ShaderResourceView;
struct ID3D11Texture2D;

namespace bw::dx7 {

// Lightweight RAII COM reference holder (zero external headers required).
// Owns one AddRef'd COM reference and releases it deterministically on Reset() or destruction.
template <typename T>
class ComRef {
public:
    ComRef() noexcept = default;
    ComRef(std::nullptr_t) noexcept {}

    // Takes ownership of an already-AddRef'd pointer (does NOT call AddRef).
    static ComRef Attach(T* p) noexcept {
        ComRef ref;
        ref.ptr_ = p;
        return ref;
    }

    // Adds a reference to a borrowed pointer (calls AddRef if non-null).
    static ComRef CopyFrom(T* p) noexcept {
        if (p) {
            p->AddRef();
        }
        return Attach(p);
    }

    ~ComRef() noexcept {
        Reset();
    }

    ComRef(const ComRef& other) noexcept : ptr_(other.ptr_) {
        if (ptr_) {
            ptr_->AddRef();
        }
    }

    ComRef& operator=(const ComRef& other) noexcept {
        if (this != &other) {
            T* old = ptr_;
            ptr_ = other.ptr_;
            if (ptr_) {
                ptr_->AddRef();
            }
            if (old) {
                old->Release();
            }
        }
        return *this;
    }

    ComRef(ComRef&& other) noexcept : ptr_(other.ptr_) {
        other.ptr_ = nullptr;
    }

    ComRef& operator=(ComRef&& other) noexcept {
        if (this != &other) {
            T* old = ptr_;
            ptr_ = other.ptr_;
            other.ptr_ = nullptr;
            if (old) {
                old->Release();
            }
        }
        return *this;
    }

    ComRef& operator=(std::nullptr_t) noexcept {
        Reset();
        return *this;
    }

    void Reset() noexcept {
        T* old = ptr_;
        ptr_ = nullptr;
        if (old) {
            old->Release();
        }
    }

    T* Detach() noexcept {
        T* p = ptr_;
        ptr_ = nullptr;
        return p;
    }

    T* Get() const noexcept { return ptr_; }
    T* operator->() const noexcept { return ptr_; }
    explicit operator bool() const noexcept { return ptr_ != nullptr; }

    bool operator==(std::nullptr_t) const noexcept { return ptr_ == nullptr; }
    bool operator!=(std::nullptr_t) const noexcept { return ptr_ != nullptr; }

private:
    T* ptr_ = nullptr;
};

// Additional DirectDraw 7 flags for surface enumeration and private data.
// (All kDDERR_* HRESULTs are consolidated in dx7_abi.h.)

constexpr DWORD kDDENUMSURFACES_ALL = 0x00000001u;
constexpr DWORD kDDENUMSURFACES_MATCH = 0x00000002u;
constexpr DWORD kDDENUMSURFACES_NOMATCH = 0x00000004u;
constexpr DWORD kDDENUMSURFACES_CANBECREATED = 0x00000008u;
constexpr DWORD kDDENUMSURFACES_DOESEXIST = 0x00000010u;

constexpr DWORD kDDSPD_IUNKNOWNPOINTER = 0x00000001u;
constexpr DWORD kDDSPD_VOLATILE = 0x00000002u;

class Dx7DirectDraw;
class Dx7Surface;

// Shared thread-safe registry connecting a Dx7DirectDraw instance with its live surfaces
// and active GDI DCs. Never nested with Dx7Surface::mutex_.
struct SurfaceRegistry {
    std::mutex mutex;
    Dx7DirectDraw* owner = nullptr;
    std::vector<Dx7Surface*> rootSurfaces;
    std::vector<std::pair<HDC, Dx7Surface*>> activeDcs;

    void RegisterSurface(Dx7Surface* surface);
    void UnregisterSurface(Dx7Surface* surface);
    void RegisterDc(HDC hdc, Dx7Surface* surface);
    void UnregisterDc(HDC hdc, Dx7Surface* surface);
    std::vector<Dx7Surface*> SnapshotSurfaces();
    Dx7Surface* FindSurfaceByDc(HDC hdc);
};

// Shared lifetime block for complex surface chains (flip chains and mipmap chains).
// Prevents circular AddRef cycles between parent surfaces and implicit sub-surfaces.
struct SurfaceChain {
    std::atomic<LONG> totalRefs{0};
    std::vector<Dx7Surface*> members;
};

// Thread-safe IDirectDrawClipper implementation tracking an associated HWND or clip list.
class Dx7Clipper final : public IDirectDrawClipper {
public:
    Dx7Clipper() = default;

    // IUnknown
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppvObject) override;
    ULONG STDMETHODCALLTYPE AddRef() override;
    ULONG STDMETHODCALLTYPE Release() override;

    // IDirectDrawClipper
    HRESULT STDMETHODCALLTYPE GetClipList(LPRECT lpRect, LPRGNDATA lpClipList, LPDWORD lpdwSize) override;
    HRESULT STDMETHODCALLTYPE GetHWnd(HWND* lphWnd) override;
    HRESULT STDMETHODCALLTYPE Initialize(IDirectDraw* lpDD, DWORD dwFlags) override;
    HRESULT STDMETHODCALLTYPE IsClipListChanged(BOOL* lpbChanged) override;
    HRESULT STDMETHODCALLTYPE SetClipList(LPRGNDATA lpClipList, DWORD dwFlags) override;
    HRESULT STDMETHODCALLTYPE SetHWnd(DWORD dwFlags, HWND hWnd) override;

private:
    std::atomic<LONG> refCount_{1};
    mutable std::mutex mutex_;
    HWND hwnd_ = nullptr;
    std::vector<RECT> clipRects_;
};

// Thread-safe CPU-backed IDirectDrawSurface7 with legacy IDirectDrawSurface (1/2/3) tear-off.
// Never touches D3D11 contexts from arbitrary threads; exposes dirty generation tracking and
// RGBA8 snapshot conversion for render-thread GPU upload.
class Dx7Surface final : public IDirectDrawSurface7 {
public:
    // Render-thread lazy GPU resource cache (owned by Dx7Surface, never touched by LoadThread
    // except deterministic ReleaseAll() on destruction / RestoreAllSurfaces / backend teardown).
    struct GpuCache {
        ID3D11Device* deviceTag = nullptr;
        ID3D11Texture2D* texture = nullptr;
        ID3D11ShaderResourceView* srv = nullptr;
        ID3D11RenderTargetView* rtv = nullptr;
        ID3D11Texture2D* depthTexture = nullptr;
        ID3D11DepthStencilView* dsv = nullptr;

        uint32_t width = 0;
        uint32_t height = 0;
        uint32_t mipCount = 0;
        std::vector<uint64_t> uploadedMipGens;
        bool uploadedHasRootColorKey = false;
        DDCOLORKEY uploadedRootColorKey{};
        bool gpuAuthoritative = false;
        bool depthSrvUnavailable = false;

        void ReleaseAll() noexcept;
    };

    // Legacy tear-off compatible with IDirectDrawSurface (DX1), IDirectDrawSurface2 (DX2),
    // and IDirectDrawSurface3 (DX5) vtable layouts (+0x00..+0x9C).
    class LegacySurface final : public IDirectDrawSurface {
    public:
        explicit LegacySurface(Dx7Surface* owner) noexcept : owner_(owner) {}
        Dx7Surface* Owner() const noexcept { return owner_; }

        // IUnknown
        HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppvObject) override;
        ULONG STDMETHODCALLTYPE AddRef() override;
        ULONG STDMETHODCALLTYPE Release() override;

        // IDirectDrawSurface (+0x0C..+0x8C)
        HRESULT STDMETHODCALLTYPE AddAttachedSurface(IDirectDrawSurface* lpDDSAttachedSurface) override;
        HRESULT STDMETHODCALLTYPE AddOverlayDirtyRect(LPRECT lpRect) override;
        HRESULT STDMETHODCALLTYPE Blt(LPRECT lpDestRect, IDirectDrawSurface* lpDDSrcSurface, LPRECT lpSrcRect, DWORD dwFlags, DDBLTFX* lpDDBltFx) override;
        HRESULT STDMETHODCALLTYPE BltBatch(DDBLTBATCH* lpDDBltBatch, DWORD dwCount, DWORD dwFlags) override;
        HRESULT STDMETHODCALLTYPE BltFast(DWORD dwX, DWORD dwY, IDirectDrawSurface* lpDDSrcSurface, LPRECT lpSrcRect, DWORD dwTrans) override;
        HRESULT STDMETHODCALLTYPE DeleteAttachedSurface(DWORD dwFlags, IDirectDrawSurface* lpDDSAttachedSurface) override;
        HRESULT STDMETHODCALLTYPE EnumAttachedSurfaces(LPVOID lpContext, LPDDENUMSURFACESCALLBACK lpEnumSurfacesCallback) override;
        HRESULT STDMETHODCALLTYPE EnumOverlayZOrders(DWORD dwFlags, LPVOID lpContext, LPDDENUMSURFACESCALLBACK lpfnCallback) override;
        HRESULT STDMETHODCALLTYPE Flip(IDirectDrawSurface* lpDDSurfaceTargetOverride, DWORD dwFlags) override;
        HRESULT STDMETHODCALLTYPE GetAttachedSurface(DDSCAPS* lpDDSCaps, IDirectDrawSurface** lplpDDAttachedSurface) override;
        HRESULT STDMETHODCALLTYPE GetBltStatus(DWORD dwFlags) override;
        HRESULT STDMETHODCALLTYPE GetCaps(DDSCAPS* lpDDSCaps) override;
        HRESULT STDMETHODCALLTYPE GetClipper(IDirectDrawClipper** lplpDDClipper) override;
        HRESULT STDMETHODCALLTYPE GetColorKey(DWORD dwFlags, DDCOLORKEY* lpDDColorKey) override;
        HRESULT STDMETHODCALLTYPE GetDC(HDC* lphDC) override;
        HRESULT STDMETHODCALLTYPE GetFlipStatus(DWORD dwFlags) override;
        HRESULT STDMETHODCALLTYPE GetOverlayPosition(LPLONG lplX, LPLONG lplY) override;
        HRESULT STDMETHODCALLTYPE GetPalette(IDirectDrawPalette** lplpDDPalette) override;
        HRESULT STDMETHODCALLTYPE GetPixelFormat(DDPIXELFORMAT* lpDDPixelFormat) override;
        HRESULT STDMETHODCALLTYPE GetSurfaceDesc(DDSURFACEDESC* lpDDSurfaceDesc) override;
        HRESULT STDMETHODCALLTYPE Initialize(IDirectDraw* lpDD, DDSURFACEDESC* lpDDSurfaceDesc) override;
        HRESULT STDMETHODCALLTYPE IsLost() override;
        HRESULT STDMETHODCALLTYPE Lock(LPRECT lpDestRect, DDSURFACEDESC* lpDDSurfaceDesc, DWORD dwFlags, HANDLE hEvent) override;
        HRESULT STDMETHODCALLTYPE ReleaseDC(HDC hDC) override;
        HRESULT STDMETHODCALLTYPE Restore() override;
        HRESULT STDMETHODCALLTYPE SetClipper(IDirectDrawClipper* lpDDClipper) override;
        HRESULT STDMETHODCALLTYPE SetColorKey(DWORD dwFlags, DDCOLORKEY* lpDDColorKey) override;
        HRESULT STDMETHODCALLTYPE SetOverlayPosition(LONG lX, LONG lY) override;
        HRESULT STDMETHODCALLTYPE SetPalette(IDirectDrawPalette* lpDDPalette) override;
        HRESULT STDMETHODCALLTYPE Unlock(LPVOID lpSurfaceData) override;
        HRESULT STDMETHODCALLTYPE UpdateOverlay(LPRECT lpSrcRect, IDirectDrawSurface* lpDDDestSurface, LPRECT lpDestRect, DWORD dwFlags, DDOVERLAYFX* lpDDOverlayFx) override;
        HRESULT STDMETHODCALLTYPE UpdateOverlayDisplay(DWORD dwFlags) override;
        HRESULT STDMETHODCALLTYPE UpdateOverlayZOrder(DWORD dwFlags, IDirectDrawSurface* lpDDSReference) override;

        // IDirectDrawSurface2 (+0x90..+0x98) and IDirectDrawSurface3 (+0x9C)
        virtual HRESULT STDMETHODCALLTYPE GetDDInterface(LPVOID* lplpDD);
        virtual HRESULT STDMETHODCALLTYPE PageLock(DWORD dwFlags);
        virtual HRESULT STDMETHODCALLTYPE PageUnlock(DWORD dwFlags);
        virtual HRESULT STDMETHODCALLTYPE SetSurfaceDesc(DDSURFACEDESC* lpddsd, DWORD dwFlags);

    private:
        Dx7Surface* owner_;
    };

    static HRESULT Create(
        const std::shared_ptr<SurfaceRegistry>& registry,
        const DDSURFACEDESC2& desc,
        DWORD displayWidth,
        DWORD displayHeight,
        DWORD displayBpp,
        Dx7Surface** outSurface
    );

    static Dx7Surface* FromInterface(IDirectDrawSurface7* iface) noexcept;
    static Dx7Surface* FromLegacyInterface(IDirectDrawSurface* iface) noexcept;

    // Live surface instance count across process for deterministic leak verification.
    static int64_t GetLiveSurfaceCount() noexcept;

    IDirectDrawSurface* GetLegacySurface() noexcept { return &legacy_; }
    bool TryAddRef() noexcept;

    // Internal thread-safe accessors for D3D11 backend (Slice 1 Task 3 / Slice 2) and tests.
    uint32_t GetWidth() const noexcept { return width_; }
    uint32_t GetHeight() const noexcept { return height_; }
    uint32_t GetPitch() const noexcept { return pitch_; }
    PixelFormat GetPixelFormatEnum() const noexcept { return pixelFormat_; }
    DDPIXELFORMAT GetDDPixelFormat() const noexcept { return ddpf_; }
    DDSCAPS2 GetCapsStruct() const noexcept { return caps_; }
    uint32_t GetMipLevel() const noexcept { return mipLevel_; }
    uint32_t GetMipCount() const noexcept { return mipCount_; }
    uint64_t GetDirtyGeneration() const noexcept { return dirtyGen_.load(std::memory_order_acquire); }

    bool HasSrcBltColorKey() const;
    DDCOLORKEY GetSrcBltColorKey() const;
    Dx7Surface* GetNextMipLevel() const noexcept { return nextMip_; }
    Dx7Surface* GetImplicitBackBuffer() const noexcept { return backBuffer_; }
    Dx7Surface* AcquireAttachedZBuffer();
    IDirectDrawClipper* AcquireClipper();

    // Thread-safe snapshot of CPU pixels converted to tightly-packed RGBA8 (width * 4 stride)
    // with DDCKEY_SRCBLT source colorkey applied (exact bit-mask match -> alpha 0).
    bool CopyPixelsAsRgba8(
        std::vector<uint8_t>& outRgba8,
        uint32_t& outWidth,
        uint32_t& outHeight,
        uint64_t& outDirtyGen
    ) const;

    // Same as CopyPixelsAsRgba8, falling back to fallbackSrcColorKey when this surface has no
    // separate DDCKEY_SRCBLT override (used for mipmap sublevels inheriting root colorkey).
    bool CopyPixelsAsRgba8WithFallbackColorKey(
        std::vector<uint8_t>& outRgba8,
        uint32_t& outWidth,
        uint32_t& outHeight,
        uint64_t& outDirtyGen,
        const DDCOLORKEY* fallbackSrcColorKey
    ) const;

    // Render-thread GPU cache accessors & deterministic release helpers.
    std::mutex& GpuMutex() noexcept { return gpuMutex_; }
    GpuCache& GpuCacheRef() noexcept { return gpuCache_; }
    void ReleaseGpuResources() noexcept;
    void ReleaseChainGpuResources() noexcept;
    void RestoreChain(bool releaseGpuResources) noexcept;
    ID3D11Texture2D* GetGpuTexture() const;
    ID3D11ShaderResourceView* GetGpuSrv() const;
    ID3D11RenderTargetView* GetGpuRtv() const;
    ID3D11DepthStencilView* GetGpuDsv() const;
    ComRef<ID3D11Texture2D> AcquireGpuTexture() const noexcept;
    ComRef<ID3D11Texture2D> AcquireGpuDepthTexture() const noexcept;
    ComRef<ID3D11ShaderResourceView> AcquireGpuSrv() const noexcept;
    ComRef<ID3D11RenderTargetView> AcquireGpuRtv() const noexcept;
    ComRef<ID3D11DepthStencilView> AcquireGpuDsv() const noexcept;
    bool HasGpuResources() const;
    void MarkGpuAuthoritative() noexcept;
    bool IsGpuAuthoritative() const noexcept;
    void ClearGpuAuthoritative() noexcept;
    // Caller MUST already hold gpuMutex_. Acquires mutex_ strictly after gpuMutex_.
    bool ApplyGpuReadbackToCpuLocked(const std::vector<uint8_t>& rgba8, uint32_t w, uint32_t h);
    void SetLost(bool lost) noexcept { surfaceLost_.store(lost, std::memory_order_release); }

    // Stage 6 retail VFS texture identity tag (set from LoadThread or main thread via Bridge ABI v4).
    void SetTextureTag(const char* vfsPath);
    bool HasTextureTag() const noexcept { return hasTextureTag_.load(std::memory_order_acquire); }
    bool GetTextureTag(std::string& outTextureKey, std::string& outBiome) const;

    // IUnknown
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppvObject) override;
    ULONG STDMETHODCALLTYPE AddRef() override;
    ULONG STDMETHODCALLTYPE Release() override;

    // IDirectDrawSurface7
    HRESULT STDMETHODCALLTYPE AddAttachedSurface(IDirectDrawSurface7* lpDDSAttachedSurface) override;
    HRESULT STDMETHODCALLTYPE AddOverlayDirtyRect(LPRECT lpRect) override;
    HRESULT STDMETHODCALLTYPE Blt(LPRECT lpDestRect, IDirectDrawSurface7* lpDDSrcSurface, LPRECT lpSrcRect, DWORD dwFlags, DDBLTFX* lpDDBltFx) override;
    HRESULT STDMETHODCALLTYPE BltBatch(DDBLTBATCH* lpDDBltBatch, DWORD dwCount, DWORD dwFlags) override;
    HRESULT STDMETHODCALLTYPE BltFast(DWORD dwX, DWORD dwY, IDirectDrawSurface7* lpDDSrcSurface, LPRECT lpSrcRect, DWORD dwTrans) override;
    HRESULT STDMETHODCALLTYPE DeleteAttachedSurface(DWORD dwFlags, IDirectDrawSurface7* lpDDSAttachedSurface) override;
    HRESULT STDMETHODCALLTYPE EnumAttachedSurfaces(LPVOID lpContext, LPDDENUMSURFACESCALLBACK7 lpEnumSurfacesCallback) override;
    HRESULT STDMETHODCALLTYPE EnumOverlayZOrders(DWORD dwFlags, LPVOID lpContext, LPDDENUMSURFACESCALLBACK7 lpfnCallback) override;
    HRESULT STDMETHODCALLTYPE Flip(IDirectDrawSurface7* lpDDSurfaceTargetOverride, DWORD dwFlags) override;
    HRESULT STDMETHODCALLTYPE GetAttachedSurface(DDSCAPS2* lpDDSCaps, IDirectDrawSurface7** lplpDDAttachedSurface) override;
    HRESULT STDMETHODCALLTYPE GetBltStatus(DWORD dwFlags) override;
    HRESULT STDMETHODCALLTYPE GetCaps(DDSCAPS2* lpDDSCaps) override;
    HRESULT STDMETHODCALLTYPE GetClipper(IDirectDrawClipper** lplpDDClipper) override;
    HRESULT STDMETHODCALLTYPE GetColorKey(DWORD dwFlags, DDCOLORKEY* lpDDColorKey) override;
    HRESULT STDMETHODCALLTYPE GetDC(HDC* lphDC) override;
    HRESULT STDMETHODCALLTYPE GetFlipStatus(DWORD dwFlags) override;
    HRESULT STDMETHODCALLTYPE GetOverlayPosition(LPLONG lplX, LPLONG lplY) override;
    HRESULT STDMETHODCALLTYPE GetPalette(IDirectDrawPalette** lplpDDPalette) override;
    HRESULT STDMETHODCALLTYPE GetPixelFormat(DDPIXELFORMAT* lpDDPixelFormat) override;
    HRESULT STDMETHODCALLTYPE GetSurfaceDesc(DDSURFACEDESC2* lpDDSurfaceDesc2) override;
    HRESULT STDMETHODCALLTYPE Initialize(IDirectDraw* lpDD, DDSURFACEDESC2* lpDDSurfaceDesc2) override;
    HRESULT STDMETHODCALLTYPE IsLost() override;
    HRESULT STDMETHODCALLTYPE Lock(LPRECT lpDestRect, DDSURFACEDESC2* lpDDSurfaceDesc2, DWORD dwFlags, HANDLE hEvent) override;
    HRESULT STDMETHODCALLTYPE ReleaseDC(HDC hDC) override;
    HRESULT STDMETHODCALLTYPE Restore() override;
    HRESULT STDMETHODCALLTYPE SetClipper(IDirectDrawClipper* lpDDClipper) override;
    HRESULT STDMETHODCALLTYPE SetColorKey(DWORD dwFlags, DDCOLORKEY* lpDDColorKey) override;
    HRESULT STDMETHODCALLTYPE SetOverlayPosition(LONG lX, LONG lY) override;
    HRESULT STDMETHODCALLTYPE SetPalette(IDirectDrawPalette* lpDDPalette) override;
    HRESULT STDMETHODCALLTYPE Unlock(LPRECT lpRect) override;
    HRESULT STDMETHODCALLTYPE UpdateOverlay(LPRECT lpSrcRect, IDirectDrawSurface7* lpDDDestSurface, LPRECT lpDestRect, DWORD dwFlags, DDOVERLAYFX* lpDDOverlayFx) override;
    HRESULT STDMETHODCALLTYPE UpdateOverlayDisplay(DWORD dwFlags) override;
    HRESULT STDMETHODCALLTYPE UpdateOverlayZOrder(DWORD dwFlags, IDirectDrawSurface7* lpDDSReference) override;
    HRESULT STDMETHODCALLTYPE GetDDInterface(LPVOID* lplpDD) override;
    HRESULT STDMETHODCALLTYPE PageLock(DWORD dwFlags) override;
    HRESULT STDMETHODCALLTYPE PageUnlock(DWORD dwFlags) override;
    HRESULT STDMETHODCALLTYPE SetSurfaceDesc(DDSURFACEDESC2* lpddsd2, DWORD dwFlags) override;
    HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID guidTag, LPVOID lpData, DWORD cbSize, DWORD dwFlags) override;
    HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID guidTag, LPVOID lpBuffer, LPDWORD lpcbBufferSize) override;
    HRESULT STDMETHODCALLTYPE FreePrivateData(REFGUID guidTag) override;
    HRESULT STDMETHODCALLTYPE GetUniquenessValue(LPDWORD lpValue) override;
    HRESULT STDMETHODCALLTYPE ChangeUniquenessValue() override;
    HRESULT STDMETHODCALLTYPE SetPriority(DWORD dwPriority) override;
    HRESULT STDMETHODCALLTYPE GetPriority(LPDWORD lpdwPriority) override;
    HRESULT STDMETHODCALLTYPE SetLOD(DWORD dwMaxLOD) override;
    HRESULT STDMETHODCALLTYPE GetLOD(LPDWORD lpdwMaxLOD) override;

private:
    struct PrivateDataEntry {
        GUID tag{};
        bool isIUnknown = false;
        IUnknown* unk = nullptr;
        std::vector<uint8_t> bytes;
    };

    Dx7Surface(
        const std::shared_ptr<SurfaceRegistry>& registry,
        SurfaceChain* chain,
        uint32_t width,
        uint32_t height,
        PixelFormat pixelFormat,
        const DDPIXELFORMAT& ddpf,
        const DDSCAPS2& caps,
        uint32_t mipLevel,
        uint32_t mipCount,
        uint32_t backBufferCount,
        bool registeredRoot
    );
    ~Dx7Surface();

    static void DestroyChain(SurfaceChain* chain);
    static void SwapColorStorageLocked(Dx7Surface& a, Dx7Surface& b) noexcept;
    bool EnsureCpuCoherentFromGpu();
    void ReleaseExternalResources();
    void FillSurfaceDesc2Locked(DDSURFACEDESC2& desc, void* lockedPtr) const noexcept;
    bool IsImplicitChildLocked(const Dx7Surface* candidate) const noexcept;
    bool ReachableFrom(const Dx7Surface* start, const Dx7Surface* target) const;

    std::shared_ptr<SurfaceRegistry> registry_;
    SurfaceChain* chain_ = nullptr;
    std::atomic<LONG> refCount_{0};
    bool registeredRoot_ = false;

    uint32_t width_ = 0;
    uint32_t height_ = 0;
    uint32_t pitch_ = 0;
    PixelFormat pixelFormat_ = PixelFormat::Unknown;
    DDPIXELFORMAT ddpf_{};
    DDSCAPS2 caps_{};
    uint32_t mipLevel_ = 0;
    uint32_t mipCount_ = 0;
    uint32_t backBufferCount_ = 0;
    DWORD textureStage_ = 0;

    mutable std::mutex mutex_;
    mutable std::condition_variable lockCv_;

    std::vector<uint8_t> pixels_;
    std::atomic<uint64_t> dirtyGen_{1};

    // Lock state
    bool locked_ = false;
    bool lockReadOnly_ = false;
    DWORD lockOwnerThreadId_ = 0;
    RECT lockRect_{};

    // GDI DC / DIB section state
    HDC activeDc_ = nullptr;
    DWORD dcOwnerThreadId_ = 0;
    HBITMAP dibBitmap_ = nullptr;
    HGDIOBJ dibOldBitmap_ = nullptr;
    void* dibBits_ = nullptr;

    // Color keys
    bool hasSrcBltColorKey_ = false;
    bool hasDestBltColorKey_ = false;
    bool hasSrcOverlayColorKey_ = false;
    bool hasDestOverlayColorKey_ = false;
    DDCOLORKEY srcBltColorKey_{};
    DDCOLORKEY destBltColorKey_{};
    DDCOLORKEY srcOverlayColorKey_{};
    DDCOLORKEY destOverlayColorKey_{};

    // Implicit chain links (non-owning; lifetime managed by SurfaceChain)
    Dx7Surface* nextMip_ = nullptr;
    Dx7Surface* backBuffer_ = nullptr;
    std::vector<Dx7Surface*> flipRing_;

    // Explicit attachments (owning via AddRef/Release)
    Dx7Surface* zBuffer_ = nullptr;
    std::vector<Dx7Surface*> extraAttached_;
    IDirectDrawClipper* clipper_ = nullptr;

    // Page lock, metadata, private data
    uint32_t pageLockCount_ = 0;
    DWORD priority_ = 0;
    DWORD lod_ = 0;
    std::vector<PrivateDataEntry> privateData_;

    // Lazy GPU resource cache (protected by gpuMutex_, never nested with SurfaceRegistry::mutex)
    mutable std::mutex gpuMutex_;
    GpuCache gpuCache_;
    std::atomic<bool> surfaceLost_{false};

    // Stage 6 retail texture identity (normalized lowercase filename + biome, protected by mutex_).
    std::atomic<bool> hasTextureTag_{false};
    std::string textureTagKey_;
    std::string textureTagBiome_;

    LegacySurface legacy_;
};

// Struct conversion helpers between legacy DDSURFACEDESC (0x6C) and DDSURFACEDESC2 (0x7C).
void ConvertSurfaceDesc2ToLegacy(const DDSURFACEDESC2& src, DDSURFACEDESC& dst) noexcept;
void ConvertLegacySurfaceDescTo2(const DDSURFACEDESC& src, DDSURFACEDESC2& dst) noexcept;

} // namespace bw::dx7
