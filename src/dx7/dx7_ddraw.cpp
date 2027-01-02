#include "dx7/dx7_ddraw.h"

#include "common/bw_logger.h"
#include "dx7/dx7_config.h"
#include "dx7/dx7_d3d.h"
#include "dx7/dx7_formats.h"
#include "dx7/dx7_guids.h"

#include <dxgi.h>

#include <algorithm>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <new>
#include <tuple>
#include <vector>

namespace bw::dx7 {

namespace {

// Reported video memory stays well below 2 GiB so legacy 32-bit signed arithmetic
// in soa.exe (e.g. adding display frame bytes to total VRAM) never overflows.
constexpr DWORD kReportedVidMemTotal = 256u * 1024u * 1024u;
constexpr DWORD kReportedVidMemFree = 240u * 1024u * 1024u;

struct DisplayModeEntry {
    DWORD width;
    DWORD height;
    DWORD bpp;
    DWORD refresh;
};

struct ResolutionPair {
    DWORD width;
    DWORD height;
};

// Standard 4:3, 5:4, 16:10, 16:9, and 21:9 resolutions exposed in both 16-bit and 32-bit.
constexpr ResolutionPair kCuratedResolutions[] = {
    {640, 480},
    {800, 600},
    {1024, 768},
    {1280, 720},
    {1280, 800},
    {1280, 960},
    {1280, 1024},
    {1366, 768},
    {1440, 900},
    {1440, 1080},
    {1600, 900},
    {1600, 1200},
    {1680, 1050},
    {1920, 1080},
    {1920, 1200},
    {2560, 1080},
    {2560, 1440},
    {2560, 1600},
    {3440, 1440},
    {3840, 2160},
};

void QueryDesktopDisplayMode(DWORD& width, DWORD& height, DWORD& bpp, DWORD& refresh) noexcept {
    DEVMODEW dm{};
    dm.dmSize = sizeof(dm);
    if (EnumDisplaySettingsW(nullptr, ENUM_CURRENT_SETTINGS, &dm) != FALSE &&
        dm.dmPelsWidth > 0 && dm.dmPelsHeight > 0) {
        width = dm.dmPelsWidth;
        height = dm.dmPelsHeight;
        bpp = (dm.dmBitsPerPel == 16u) ? 16u : 32u;
        refresh = (dm.dmDisplayFrequency > 1u) ? dm.dmDisplayFrequency : 60u;
        return;
    }
    width = 1920u;
    height = 1080u;
    bpp = 32u;
    refresh = 60u;
}

std::vector<DisplayModeEntry> BuildDisplayModeList(bool includeRefreshRates) {
    DWORD desktopW = 1920u;
    DWORD desktopH = 1080u;
    DWORD desktopBpp = 32u;
    DWORD desktopRefresh = 60u;
    QueryDesktopDisplayMode(desktopW, desktopH, desktopBpp, desktopRefresh);

    std::vector<DisplayModeEntry> modes;
    modes.reserve(128);

    auto addModePair = [&modes](DWORD w, DWORD h, DWORD hz) {
        modes.push_back({w, h, 16u, hz});
        modes.push_back({w, h, 32u, hz});
    };

    // Real monitor modes from the active Windows display adapter.
    DEVMODEW dm{};
    dm.dmSize = sizeof(dm);
    for (DWORD i = 0; EnumDisplaySettingsW(nullptr, i, &dm) != FALSE; ++i) {
        if (dm.dmPelsWidth < 640u || dm.dmPelsHeight < 480u) {
            continue;
        }
        const DWORD hz = includeRefreshRates
            ? ((dm.dmDisplayFrequency > 1u) ? dm.dmDisplayFrequency : desktopRefresh)
            : desktopRefresh;
        addModePair(dm.dmPelsWidth, dm.dmPelsHeight, hz);
    }

    // Ensure the active desktop resolution is always present even on headless systems.
    if (desktopW >= 640u && desktopH >= 480u) {
        addModePair(desktopW, desktopH, desktopRefresh);
    }

    // Curated common 4:3, 5:4, 16:10, 16:9, and 21:9 modes.
    for (const ResolutionPair& r : kCuratedResolutions) {
        addModePair(r.width, r.height, desktopRefresh);
    }

    auto modeLess = [](const DisplayModeEntry& a, const DisplayModeEntry& b) {
        return std::tie(a.width, a.height, a.bpp, a.refresh) <
               std::tie(b.width, b.height, b.bpp, b.refresh);
    };
    auto modeEqual = [](const DisplayModeEntry& a, const DisplayModeEntry& b) {
        return a.width == b.width && a.height == b.height &&
               a.bpp == b.bpp && a.refresh == b.refresh;
    };

    std::sort(modes.begin(), modes.end(), modeLess);
    modes.erase(std::unique(modes.begin(), modes.end(), modeEqual), modes.end());
    return modes;
}

void CopyAsciiSanitized(char* dst, size_t dstSize, const wchar_t* src) noexcept {
    if (!dst || dstSize == 0) return;
    if (!src) {
        dst[0] = '\0';
        return;
    }
    size_t out = 0;
    for (size_t i = 0; src[i] != L'\0' && out + 1 < dstSize; ++i) {
        const wchar_t ch = src[i];
        if (ch >= 0x20 && ch <= 0x7E) {
            dst[out++] = static_cast<char>(ch);
        } else if (ch == 0x2013 || ch == 0x2014) {
            dst[out++] = '-';
        }
    }
    dst[out] = '\0';
}

void FillDriverCaps(DDCAPS& caps, DWORD callerSize) noexcept {
    DDCAPS full{};
    full.dwSize = callerSize;
    full.dwCaps = kDDCAPS_3D | kDDCAPS_BLT | kDDCAPS_BLTCOLORFILL |
                  kDDCAPS_BLTDEPTHFILL | kDDCAPS_BLTSTRETCH |
                  kDDCAPS_COLORKEY | kDDCAPS_GDI | kDDCAPS_PALETTE |
                  kDDCAPS_ZBLTS | kDDCAPS_CANBLTSYSMEM;
    full.dwCaps2 = kDDCAPS2_CANRENDERWINDOWED | kDDCAPS2_WIDESURFACES |
                   kDDCAPS2_CERTIFIED | kDDCAPS2_NONLOCALVIDMEM |
                   kDDCAPS2_COPYFOURCC;
    full.dwCKeyCaps = kDDCKEYCAPS_SRCBLT | kDDCKEYCAPS_DESTBLT;
    full.dwFXCaps = kDDFXCAPS_BLTALPHA | kDDFXCAPS_BLTMIRRORLEFTRIGHT |
                    kDDFXCAPS_BLTMIRRORUPDOWN | kDDFXCAPS_BLTSHRINKX |
                    kDDFXCAPS_BLTSHRINKY | kDDFXCAPS_BLTSTRETCHX |
                    kDDFXCAPS_BLTSTRETCHY;
    full.dwZBufferBitDepths = kDDBD_16 | kDDBD_24 | kDDBD_32;
    full.dwVidMemTotal = kReportedVidMemTotal;
    full.dwVidMemFree = kReportedVidMemFree;
    full.ddsCaps.dwCaps = kDDSCAPS_3DDEVICE | kDDSCAPS_BACKBUFFER |
                          kDDSCAPS_COMPLEX | kDDSCAPS_FLIP |
                          kDDSCAPS_FRONTBUFFER | kDDSCAPS_MIPMAP |
                          kDDSCAPS_OFFSCREENPLAIN | kDDSCAPS_PRIMARYSURFACE |
                          kDDSCAPS_TEXTURE | kDDSCAPS_VIDEOMEMORY |
                          kDDSCAPS_ZBUFFER | kDDSCAPS_LOCALVIDMEM |
                          kDDSCAPS_NONLOCALVIDMEM;
    full.ddsOldCaps.dwCaps = full.ddsCaps.dwCaps;

    const size_t copyBytes = std::min<size_t>(callerSize, sizeof(DDCAPS));
    std::memcpy(&caps, &full, copyBytes);
}

void FillHelCaps(DDCAPS& caps, DWORD callerSize) noexcept {
    DDCAPS full{};
    full.dwSize = callerSize;
    full.dwCaps = kDDCAPS_BLT | kDDCAPS_BLTCOLORFILL | kDDCAPS_BLTSTRETCH |
                  kDDCAPS_COLORKEY | kDDCAPS_GDI | kDDCAPS_PALETTE;
    full.dwCaps2 = kDDCAPS2_CANRENDERWINDOWED;
    full.dwCKeyCaps = kDDCKEYCAPS_SRCBLT | kDDCKEYCAPS_DESTBLT;
    full.dwZBufferBitDepths = kDDBD_16 | kDDBD_24 | kDDBD_32;
    full.ddsCaps.dwCaps = kDDSCAPS_BACKBUFFER | kDDSCAPS_OFFSCREENPLAIN |
                          kDDSCAPS_PRIMARYSURFACE | kDDSCAPS_SYSTEMMEMORY |
                          kDDSCAPS_TEXTURE | kDDSCAPS_ZBUFFER;
    full.ddsOldCaps.dwCaps = full.ddsCaps.dwCaps;

    const size_t copyBytes = std::min<size_t>(callerSize, sizeof(DDCAPS));
    std::memcpy(&caps, &full, copyBytes);
}

bool IsValidCapsSize(DWORD dwSize) noexcept {
    // Support DX7 DDCAPS (0x17C) and earlier DX1/DX3/DX5/DX6 DDCAPS sizes cleanly.
    return dwSize >= 0x88u && dwSize <= sizeof(DDCAPS);
}

bool SurfaceMatchesDescFilter(const DDSURFACEDESC2& actual, const DDSURFACEDESC2& filter) noexcept {
    if ((filter.dwFlags & kDDSD_CAPS) != 0) {
        if ((actual.ddsCaps.dwCaps & filter.ddsCaps.dwCaps) != filter.ddsCaps.dwCaps) return false;
        if ((actual.ddsCaps.dwCaps2 & filter.ddsCaps.dwCaps2) != filter.ddsCaps.dwCaps2) return false;
    }
    if ((filter.dwFlags & kDDSD_WIDTH) != 0 && actual.dwWidth != filter.dwWidth) return false;
    if ((filter.dwFlags & kDDSD_HEIGHT) != 0 && actual.dwHeight != filter.dwHeight) return false;
    if ((filter.dwFlags & kDDSD_BACKBUFFERCOUNT) != 0 && actual.dwBackBufferCount != filter.dwBackBufferCount) return false;
    if ((filter.dwFlags & kDDSD_MIPMAPCOUNT) != 0 && actual.dwMipMapCount != filter.dwMipMapCount) return false;
    if ((filter.dwFlags & kDDSD_PIXELFORMAT) != 0) {
        if (actual.ddpfPixelFormat.dwFlags != filter.ddpfPixelFormat.dwFlags ||
            actual.ddpfPixelFormat.dwRGBBitCount != filter.ddpfPixelFormat.dwRGBBitCount ||
            actual.ddpfPixelFormat.dwRBitMask != filter.ddpfPixelFormat.dwRBitMask ||
            actual.ddpfPixelFormat.dwGBitMask != filter.ddpfPixelFormat.dwGBitMask ||
            actual.ddpfPixelFormat.dwBBitMask != filter.ddpfPixelFormat.dwBBitMask ||
            actual.ddpfPixelFormat.dwRGBAlphaBitMask != filter.ddpfPixelFormat.dwRGBAlphaBitMask) {
            return false;
        }
    }
    return true;
}

} // namespace

void FillRgbPixelFormat(DDPIXELFORMAT& pf, DWORD bpp) noexcept {
    pf = MakePixelFormat((bpp == 16u) ? PixelFormat::R5G6B5 : PixelFormat::X8R8G8B8);
}

// ---------------------------------------------------------------------------
// Dx7DirectDraw
// ---------------------------------------------------------------------------

Dx7DirectDraw::Dx7DirectDraw()
    : surfaceRegistry_(std::make_shared<SurfaceRegistry>()),
      legacy1_(this),
      legacy2_(this),
      d3d_(std::make_unique<Dx7Direct3D>(this)) {
    surfaceRegistry_->owner = this;
}

Dx7DirectDraw::~Dx7DirectDraw() {
    {
        std::lock_guard<std::mutex> backendLock(backendMutex_);
        if (d3d11Backend_) {
            d3d11Backend_->DrainActiveOperationsForShutdown();
        }
    }
    // Release every live surface's GPU objects deterministically BEFORE destroying ID3D11Device.
    ReleaseAllSurfaceGpuResources();
    {
        std::lock_guard<std::mutex> backendLock(backendMutex_);
        if (d3d11Backend_) {
            d3d11Backend_->Shutdown();
            d3d11Backend_.reset();
        }
    }

    if (surfaceRegistry_) {
        std::lock_guard<std::mutex> lock(surfaceRegistry_->mutex);
        surfaceRegistry_->owner = nullptr;
    }
}

IDirect3D7* Dx7DirectDraw::GetDirect3D7() noexcept {
    return d3d_.get();
}

void Dx7DirectDraw::ConfigureD3D11Backend(const D3D11BackendOptions& options) {
    std::lock_guard<std::mutex> backendLock(backendMutex_);
    {
        std::lock_guard<std::mutex> stateLock(stateMutex_);
        d3d11Options_ = options;
        d3d11OptionsConfigured_ = true;
    }
    if (d3d11Backend_) {
        d3d11Backend_->SetVSyncOverride(options.overrideVSync, options.vsyncValue);
    }
}

std::shared_ptr<D3D11Backend> Dx7DirectDraw::EnsureD3D11BackendLocked(bool* outOutOfMemory) noexcept {
    if (outOutOfMemory) {
        *outOutOfMemory = false;
    }
    if (d3d11Backend_ && d3d11Backend_->IsInitialized()) {
        return d3d11Backend_;
    }

    try {
        D3D11BackendOptions opts{};
        {
            std::lock_guard<std::mutex> stateLock(stateMutex_);
            if (d3d11OptionsConfigured_) {
                opts = d3d11Options_;
            } else {
                const Dx7Config cfg = GetDx7Config();
                opts.forceWarp = false;
                opts.debugLayer = cfg.renderer.debugLayer;
                opts.overrideVSync = false;
                opts.vsyncValue = cfg.renderer.vsync;
            }
        }

        if (!d3d11Backend_) {
            d3d11Backend_ = std::make_shared<D3D11Backend>();
        }
        BlastMaskCpuSnapshot* snapshotArg =
            pendingBlastMaskSnapshot_.valid ? &pendingBlastMaskSnapshot_ : nullptr;
        if (!d3d11Backend_->Initialize(opts, snapshotArg)) {
            d3d11Backend_.reset();
            return nullptr;
        }
    } catch (const std::bad_alloc&) {
        BW_LOG_ERROR("Dx7DirectDraw::EnsureD3D11BackendLocked failed: out of memory");
        d3d11Backend_.reset();
        if (outOutOfMemory) {
            *outOutOfMemory = true;
        }
        return nullptr;
    } catch (...) {
        BW_LOG_ERROR("Dx7DirectDraw::EnsureD3D11BackendLocked failed: unexpected exception");
        d3d11Backend_.reset();
        return nullptr;
    }

    pendingBlastMaskSnapshot_ = BlastMaskCpuSnapshot{};
    backendRecoveryPending_ = false;
    return d3d11Backend_;
}

std::shared_ptr<D3D11Backend> Dx7DirectDraw::AcquireD3D11Backend() {
    std::lock_guard<std::mutex> backendLock(backendMutex_);
    return EnsureD3D11BackendLocked();
}

std::shared_ptr<D3D11Backend> Dx7DirectDraw::TryAcquireD3D11Backend() const {
    std::lock_guard<std::mutex> backendLock(backendMutex_);
    return d3d11Backend_;
}

D3D11Backend* Dx7DirectDraw::EnsureD3D11Backend() {
    std::lock_guard<std::mutex> backendLock(backendMutex_);
    return EnsureD3D11BackendLocked().get();
}

D3D11Backend* Dx7DirectDraw::GetD3D11Backend() const {
    std::lock_guard<std::mutex> backendLock(backendMutex_);
    return d3d11Backend_.get();
}

bool Dx7DirectDraw::HasPendingBlastMaskSnapshotForTest() const {
    std::lock_guard<std::mutex> backendLock(backendMutex_);
    return pendingBlastMaskSnapshot_.valid;
}

void Dx7DirectDraw::ReleaseAllSurfaceGpuResources() {
    if (!surfaceRegistry_) return;
    std::vector<Dx7Surface*> snapshot = surfaceRegistry_->SnapshotSurfaces();
    for (Dx7Surface* s : snapshot) {
        s->ReleaseChainGpuResources();
        s->Release();
    }
}

HWND Dx7DirectDraw::ResolvePresentHwnd(Dx7Surface* primary) const {
    if (primary) {
        IDirectDrawClipper* clipper = primary->AcquireClipper();
        if (clipper) {
            HWND clipperHwnd = nullptr;
            const HRESULT hr = clipper->GetHWnd(&clipperHwnd);
            clipper->Release();
            if (SUCCEEDED(hr) && clipperHwnd != nullptr && IsWindow(clipperHwnd) != FALSE) {
                return clipperHwnd;
            }
        }
    }

    HWND devHwnd = nullptr;
    HWND focHwnd = nullptr;
    {
        std::lock_guard<std::mutex> lock(stateMutex_);
        devHwnd = deviceHwnd_;
        focHwnd = focusHwnd_;
    }
    if (devHwnd != nullptr && IsWindow(devHwnd) != FALSE) {
        return devHwnd;
    }
    if (focHwnd != nullptr && IsWindow(focHwnd) != FALSE) {
        return focHwnd;
    }
    return nullptr;
}

HRESULT Dx7DirectDraw::PresentFromFlip(Dx7Surface* primary) {
    if (!primary) return kDDERR_INVALIDPARAMS;

    HWND hwnd = ResolvePresentHwnd(primary);
    if (!hwnd) {
        return kDD_OK;
    }

    bool exclusive = false;
    uint32_t targetW = 0u;
    uint32_t targetH = 0u;
    {
        std::lock_guard<std::mutex> lock(stateMutex_);
        exclusive = exclusiveFullscreen_;
        if (exclusive && displayModeSet_) {
            targetW = displayWidth_;
            targetH = displayHeight_;
        }
    }

    if (targetW == 0u || targetH == 0u) {
        RECT clientRc{};
        if (GetClientRect(hwnd, &clientRc) == FALSE) {
            return kDD_OK;
        }
        const LONG cw = clientRc.right - clientRc.left;
        const LONG ch = clientRc.bottom - clientRc.top;
        if (cw <= 0 || ch <= 0) {
            return kDD_OK; // Minimized window; skip present cleanly.
        }
        targetW = static_cast<uint32_t>(cw);
        targetH = static_cast<uint32_t>(ch);
    }

    std::lock_guard<std::mutex> backendLock(backendMutex_);
    std::shared_ptr<D3D11Backend> backend = EnsureD3D11BackendLocked();
    if (!backend) {
        return kDDERR_GENERIC;
    }
    if (backend->IsDeviceLost()) {
        return kDDERR_SURFACELOST;
    }
    if (!backend->EnsureSwapChain(hwnd, targetW, targetH, exclusive)) {
        return backend->IsDeviceLost() ? kDDERR_SURFACELOST : kDDERR_GENERIC;
    }
    return backend->PresentSurface(primary, nullptr, nullptr);
}

HRESULT Dx7DirectDraw::PresentFromPrimaryBlt(
    Dx7Surface* primary,
    Dx7Surface* src,
    const RECT* rawDstScreenRect,
    const RECT* rawSrcRect
) {
    if (!primary || !src) return kDDERR_INVALIDPARAMS;

    HWND hwnd = ResolvePresentHwnd(primary);
    if (!hwnd) {
        return kDD_OK;
    }

    RECT clientRc{};
    if (GetClientRect(hwnd, &clientRc) == FALSE) {
        return kDD_OK;
    }
    const LONG cw = clientRc.right - clientRc.left;
    const LONG ch = clientRc.bottom - clientRc.top;
    if (cw <= 0 || ch <= 0) {
        return kDD_OK; // Minimized window; skip present cleanly.
    }
    const uint32_t clientW = static_cast<uint32_t>(cw);
    const uint32_t clientH = static_cast<uint32_t>(ch);

    RECT dstClient{0, 0, static_cast<LONG>(clientW), static_cast<LONG>(clientH)};
    if (rawDstScreenRect != nullptr) {
        POINT tl{rawDstScreenRect->left, rawDstScreenRect->top};
        POINT br{rawDstScreenRect->right, rawDstScreenRect->bottom};
        ScreenToClient(hwnd, &tl);
        ScreenToClient(hwnd, &br);
        dstClient = RECT{tl.x, tl.y, br.x, br.y};
        if (dstClient.left >= dstClient.right || dstClient.top >= dstClient.bottom) {
            return kDD_OK;
        }
    }

    std::lock_guard<std::mutex> backendLock(backendMutex_);
    std::shared_ptr<D3D11Backend> backend = EnsureD3D11BackendLocked();
    if (!backend) {
        return kDDERR_GENERIC;
    }
    if (backend->IsDeviceLost()) {
        return kDDERR_SURFACELOST;
    }
    if (!backend->EnsureSwapChain(hwnd, clientW, clientH, /*exclusiveFullscreen=*/false)) {
        return backend->IsDeviceLost() ? kDDERR_SURFACELOST : kDDERR_GENERIC;
    }
    return backend->PresentSurface(src, rawSrcRect, &dstClient);
}

bool Dx7DirectDraw::ReadbackSurfaceMip0ToCpu(Dx7Surface* surface) {
    if (!surface) return false;
    std::lock_guard<std::mutex> backendLock(backendMutex_);
    if (!d3d11Backend_ || !d3d11Backend_->IsInitialized()) {
        surface->ClearGpuAuthoritative();
        return false;
    }
    if (d3d11Backend_->IsDeviceLost()) {
        surface->SetLost(true);
        return false;
    }
    return d3d11Backend_->ReadbackSurfaceMip0ToCpu(surface);
}

bool Dx7DirectDraw::TryAddRef() noexcept {
    LONG cur = refCount_.load(std::memory_order_acquire);
    while (cur > 0) {
        if (refCount_.compare_exchange_weak(
                cur, cur + 1, std::memory_order_acq_rel, std::memory_order_acquire)) {
            return true;
        }
    }
    return false;
}

HWND Dx7DirectDraw::GetDeviceHwnd() const {
    std::lock_guard<std::mutex> lock(stateMutex_);
    return deviceHwnd_;
}

HWND Dx7DirectDraw::GetFocusHwnd() const {
    std::lock_guard<std::mutex> lock(stateMutex_);
    return focusHwnd_;
}

DWORD Dx7DirectDraw::GetCooperativeFlags() const {
    std::lock_guard<std::mutex> lock(stateMutex_);
    return coopFlags_;
}

bool Dx7DirectDraw::IsExclusiveFullscreen() const {
    std::lock_guard<std::mutex> lock(stateMutex_);
    return exclusiveFullscreen_;
}

DWORD Dx7DirectDraw::GetDisplayWidth() const {
    std::lock_guard<std::mutex> lock(stateMutex_);
    DWORD w = 0, h = 0, bpp = 0, hz = 0;
    QueryActiveDisplayModeLocked(w, h, bpp, hz);
    return w;
}

DWORD Dx7DirectDraw::GetDisplayHeight() const {
    std::lock_guard<std::mutex> lock(stateMutex_);
    DWORD w = 0, h = 0, bpp = 0, hz = 0;
    QueryActiveDisplayModeLocked(w, h, bpp, hz);
    return h;
}

DWORD Dx7DirectDraw::GetDisplayBpp() const {
    std::lock_guard<std::mutex> lock(stateMutex_);
    DWORD w = 0, h = 0, bpp = 0, hz = 0;
    QueryActiveDisplayModeLocked(w, h, bpp, hz);
    return bpp;
}

DWORD Dx7DirectDraw::GetDisplayRefresh() const {
    std::lock_guard<std::mutex> lock(stateMutex_);
    DWORD w = 0, h = 0, bpp = 0, hz = 0;
    QueryActiveDisplayModeLocked(w, h, bpp, hz);
    return hz;
}

void Dx7DirectDraw::QueryActiveDisplayModeLocked(DWORD& width, DWORD& height, DWORD& bpp, DWORD& refresh) const {
    if (displayModeSet_) {
        width = displayWidth_;
        height = displayHeight_;
        bpp = displayBpp_;
        refresh = displayRefresh_;
        return;
    }
    QueryDesktopDisplayMode(width, height, bpp, refresh);
}

HRESULT STDMETHODCALLTYPE Dx7DirectDraw::QueryInterface(REFIID riid, void** ppvObject) {
    if (!ppvObject) return E_POINTER;
    *ppvObject = nullptr;

    if (GuidEquals(riid, kIID_IUnknown) || GuidEquals(riid, kIID_IDirectDraw7)) {
        *ppvObject = static_cast<IDirectDraw7*>(this);
        AddRef();
        return kDD_OK;
    }
    if (GuidEquals(riid, kIID_IDirectDraw)) {
        *ppvObject = static_cast<IDirectDraw*>(&legacy1_);
        AddRef();
        return kDD_OK;
    }
    if (GuidEquals(riid, kIID_IDirectDraw2)) {
        *ppvObject = static_cast<IDirectDraw2*>(&legacy2_);
        AddRef();
        return kDD_OK;
    }
    if (GuidEquals(riid, kIID_IDirect3D7)) {
        *ppvObject = static_cast<IDirect3D7*>(d3d_.get());
        AddRef();
        return kDD_OK;
    }

    return kDDERR_NOINTERFACE;
}

ULONG STDMETHODCALLTYPE Dx7DirectDraw::AddRef() {
    return static_cast<ULONG>(refCount_.fetch_add(1, std::memory_order_relaxed) + 1);
}

ULONG STDMETHODCALLTYPE Dx7DirectDraw::Release() {
    const LONG remaining = refCount_.fetch_sub(1, std::memory_order_acq_rel) - 1;
    if (remaining == 0) {
        delete this;
    }
    return static_cast<ULONG>(remaining);
}

HRESULT STDMETHODCALLTYPE Dx7DirectDraw::Compact() {
    return kDD_OK;
}

HRESULT STDMETHODCALLTYPE Dx7DirectDraw::CreateClipper(
    DWORD /*dwFlags*/,
    IDirectDrawClipper** lplpDDClipper,
    IUnknown* pUnkOuter
) {
    if (pUnkOuter != nullptr) return CLASS_E_NOAGGREGATION;
    if (!lplpDDClipper) return kDDERR_INVALIDPARAMS;
    *lplpDDClipper = new Dx7Clipper();
    return kDD_OK;
}

HRESULT STDMETHODCALLTYPE Dx7DirectDraw::CreatePalette(
    DWORD, LPPALETTEENTRY, IDirectDrawPalette** lplpDDPalette, IUnknown* pUnkOuter
) {
    if (pUnkOuter != nullptr) return CLASS_E_NOAGGREGATION;
    if (lplpDDPalette) *lplpDDPalette = nullptr;
    return kDDERR_UNSUPPORTED;
}

HRESULT STDMETHODCALLTYPE Dx7DirectDraw::CreateSurface(
    DDSURFACEDESC2* lpDDSurfaceDesc2,
    IDirectDrawSurface7** lplpDDSurface,
    IUnknown* pUnkOuter
) {
    if (pUnkOuter != nullptr) return CLASS_E_NOAGGREGATION;
    if (!lpDDSurfaceDesc2 || !lplpDDSurface || lpDDSurfaceDesc2->dwSize != sizeof(DDSURFACEDESC2)) {
        if (lplpDDSurface) *lplpDDSurface = nullptr;
        return kDDERR_INVALIDPARAMS;
    }
    *lplpDDSurface = nullptr;

    DWORD width = 0, height = 0, bpp = 0, refresh = 0;
    {
        std::lock_guard<std::mutex> lock(stateMutex_);
        QueryActiveDisplayModeLocked(width, height, bpp, refresh);
    }

    Dx7Surface* surface = nullptr;
    const HRESULT hr = Dx7Surface::Create(surfaceRegistry_, *lpDDSurfaceDesc2, width, height, bpp, &surface);
    if (FAILED(hr)) {
        return hr;
    }
    *lplpDDSurface = surface;
    return kDD_OK;
}

HRESULT STDMETHODCALLTYPE Dx7DirectDraw::DuplicateSurface(
    IDirectDrawSurface7*, IDirectDrawSurface7** lplpDupDDSurface
) {
    if (lplpDupDDSurface) *lplpDupDDSurface = nullptr;
    return kDDERR_UNSUPPORTED;
}

HRESULT STDMETHODCALLTYPE Dx7DirectDraw::EnumDisplayModes(
    DWORD dwFlags,
    DDSURFACEDESC2* lpDDSurfaceDesc2,
    LPVOID lpContext,
    LPDDENUMMODESCALLBACK2 lpEnumModesCallback
) {
    if (!lpEnumModesCallback) {
        return kDDERR_INVALIDPARAMS;
    }
    if (lpDDSurfaceDesc2 != nullptr && lpDDSurfaceDesc2->dwSize != sizeof(DDSURFACEDESC2)) {
        return kDDERR_INVALIDPARAMS;
    }

    const bool includeRefresh = (dwFlags & kDDEDM_REFRESHRATES) != 0;
    const std::vector<DisplayModeEntry> modes = BuildDisplayModeList(includeRefresh);

    for (const DisplayModeEntry& mode : modes) {
        if (lpDDSurfaceDesc2 != nullptr) {
            if ((lpDDSurfaceDesc2->dwFlags & kDDSD_WIDTH) && mode.width != lpDDSurfaceDesc2->dwWidth) {
                continue;
            }
            if ((lpDDSurfaceDesc2->dwFlags & kDDSD_HEIGHT) && mode.height != lpDDSurfaceDesc2->dwHeight) {
                continue;
            }
            if ((lpDDSurfaceDesc2->dwFlags & kDDSD_PIXELFORMAT) &&
                lpDDSurfaceDesc2->ddpfPixelFormat.dwRGBBitCount != 0 &&
                mode.bpp != lpDDSurfaceDesc2->ddpfPixelFormat.dwRGBBitCount) {
                continue;
            }
            if ((lpDDSurfaceDesc2->dwFlags & kDDSD_REFRESHRATE) &&
                lpDDSurfaceDesc2->dwRefreshRate != 0 &&
                mode.refresh != lpDDSurfaceDesc2->dwRefreshRate) {
                continue;
            }
        }

        DDSURFACEDESC2 desc{};
        desc.dwSize = sizeof(DDSURFACEDESC2);
        desc.dwFlags = kDDSD_WIDTH | kDDSD_HEIGHT | kDDSD_PITCH | kDDSD_PIXELFORMAT |
                       (includeRefresh ? kDDSD_REFRESHRATE : 0u);
        desc.dwWidth = mode.width;
        desc.dwHeight = mode.height;
        desc.lPitch = static_cast<LONG>(mode.width * (mode.bpp / 8u));
        desc.dwRefreshRate = includeRefresh ? mode.refresh : 0u;
        FillRgbPixelFormat(desc.ddpfPixelFormat, mode.bpp);

        if (lpEnumModesCallback(&desc, lpContext) == static_cast<HRESULT>(kDDENUMRET_CANCEL)) {
            break;
        }
    }

    return kDD_OK;
}

HRESULT STDMETHODCALLTYPE Dx7DirectDraw::EnumSurfaces(
    DWORD dwFlags,
    DDSURFACEDESC2* lpDDSD2,
    LPVOID lpContext,
    LPDDENUMSURFACESCALLBACK7 lpEnumSurfacesCallback
) {
    if (!lpEnumSurfacesCallback) return kDDERR_INVALIDPARAMS;

    const bool canBeCreated = (dwFlags & kDDENUMSURFACES_CANBECREATED) != 0;
    const bool doesExist = (dwFlags & kDDENUMSURFACES_DOESEXIST) != 0;
    const bool wantAll = (dwFlags & kDDENUMSURFACES_ALL) != 0;
    const bool wantMatch = (dwFlags & kDDENUMSURFACES_MATCH) != 0;
    const bool wantNoMatch = (dwFlags & kDDENUMSURFACES_NOMATCH) != 0;

    if (canBeCreated && doesExist) return kDDERR_INVALIDPARAMS;
    if (wantAll && (wantMatch || wantNoMatch)) return kDDERR_INVALIDPARAMS;
    if (wantMatch && wantNoMatch) return kDDERR_INVALIDPARAMS;
    if ((wantMatch || wantNoMatch) && (!lpDDSD2 || lpDDSD2->dwSize != sizeof(DDSURFACEDESC2))) {
        return kDDERR_INVALIDPARAMS;
    }
    if (lpDDSD2 != nullptr && lpDDSD2->dwSize != sizeof(DDSURFACEDESC2)) {
        return kDDERR_INVALIDPARAMS;
    }
    if (canBeCreated) {
        return kDD_OK;
    }

    // Snapshot live surfaces with TryAddRef under registry mutex, then release registry lock
    // before reading surface descriptors or invoking user callbacks.
    std::vector<Dx7Surface*> snapshot = surfaceRegistry_->SnapshotSurfaces();

    for (size_t i = 0; i < snapshot.size(); ++i) {
        Dx7Surface* s = snapshot[i];
        DDSURFACEDESC2 desc{};
        desc.dwSize = sizeof(desc);
        s->GetSurfaceDesc(&desc);

        bool include = true;
        if (wantMatch) {
            include = SurfaceMatchesDescFilter(desc, *lpDDSD2);
        } else if (wantNoMatch) {
            include = !SurfaceMatchesDescFilter(desc, *lpDDSD2);
        }

        if (!include) {
            s->Release();
            continue;
        }

        // DirectDraw 7 EnumSurfaces passes an AddRef'd surface to the callback.
        const HRESULT ret = lpEnumSurfacesCallback(s, &desc, lpContext);
        if (ret == static_cast<HRESULT>(kDDENUMRET_CANCEL)) {
            for (size_t j = i + 1; j < snapshot.size(); ++j) {
                snapshot[j]->Release();
            }
            break;
        }
    }

    return kDD_OK;
}

HRESULT STDMETHODCALLTYPE Dx7DirectDraw::FlipToGDISurface() {
    std::lock_guard<std::mutex> backendLock(backendMutex_);
    if (d3d11Backend_) {
        d3d11Backend_->ExitFullscreenIfActive();
    }
    return kDD_OK;
}

HRESULT STDMETHODCALLTYPE Dx7DirectDraw::GetCaps(DDCAPS* lpDDDriverCaps, DDCAPS* lpDDHELCaps) {
    if (!lpDDDriverCaps && !lpDDHELCaps) {
        return kDDERR_INVALIDPARAMS;
    }
    if (lpDDDriverCaps) {
        if (!IsValidCapsSize(lpDDDriverCaps->dwSize)) return kDDERR_INVALIDPARAMS;
        FillDriverCaps(*lpDDDriverCaps, lpDDDriverCaps->dwSize);
    }
    if (lpDDHELCaps) {
        if (!IsValidCapsSize(lpDDHELCaps->dwSize)) return kDDERR_INVALIDPARAMS;
        FillHelCaps(*lpDDHELCaps, lpDDHELCaps->dwSize);
    }
    return kDD_OK;
}

HRESULT STDMETHODCALLTYPE Dx7DirectDraw::GetDisplayMode(DDSURFACEDESC2* lpDDSurfaceDesc2) {
    if (!lpDDSurfaceDesc2 || lpDDSurfaceDesc2->dwSize != sizeof(DDSURFACEDESC2)) {
        return kDDERR_INVALIDPARAMS;
    }

    DWORD width = 0, height = 0, bpp = 0, refresh = 0;
    {
        std::lock_guard<std::mutex> lock(stateMutex_);
        QueryActiveDisplayModeLocked(width, height, bpp, refresh);
    }

    std::memset(lpDDSurfaceDesc2, 0, sizeof(DDSURFACEDESC2));
    lpDDSurfaceDesc2->dwSize = sizeof(DDSURFACEDESC2);
    lpDDSurfaceDesc2->dwFlags = kDDSD_WIDTH | kDDSD_HEIGHT | kDDSD_PITCH | kDDSD_PIXELFORMAT | kDDSD_REFRESHRATE;
    lpDDSurfaceDesc2->dwWidth = width;
    lpDDSurfaceDesc2->dwHeight = height;
    lpDDSurfaceDesc2->lPitch = static_cast<LONG>(width * (bpp / 8u));
    lpDDSurfaceDesc2->dwRefreshRate = refresh;
    FillRgbPixelFormat(lpDDSurfaceDesc2->ddpfPixelFormat, bpp);
    return kDD_OK;
}

HRESULT STDMETHODCALLTYPE Dx7DirectDraw::GetFourCCCodes(LPDWORD lpNumCodes, LPDWORD) {
    if (!lpNumCodes) return kDDERR_INVALIDPARAMS;
    *lpNumCodes = 0;
    return kDD_OK;
}

HRESULT STDMETHODCALLTYPE Dx7DirectDraw::GetGDISurface(IDirectDrawSurface7** lplpGDIDDSSurface) {
    if (!lplpGDIDDSSurface) return kDDERR_INVALIDPARAMS;
    *lplpGDIDDSSurface = nullptr;

    std::vector<Dx7Surface*> snapshot = surfaceRegistry_->SnapshotSurfaces();
    Dx7Surface* primary = nullptr;
    for (Dx7Surface* s : snapshot) {
        if (!primary && (s->GetCapsStruct().dwCaps & kDDSCAPS_PRIMARYSURFACE) != 0) {
            primary = s;
        } else {
            s->Release();
        }
    }
    if (!primary) return kDDERR_NOTFOUND;
    *lplpGDIDDSSurface = primary;
    return kDD_OK;
}

HRESULT STDMETHODCALLTYPE Dx7DirectDraw::GetMonitorFrequency(LPDWORD lpdwFrequency) {
    if (!lpdwFrequency) return kDDERR_INVALIDPARAMS;
    *lpdwFrequency = GetDisplayRefresh();
    return kDD_OK;
}

HRESULT STDMETHODCALLTYPE Dx7DirectDraw::GetScanLine(LPDWORD lpdwScanLine) {
    if (!lpdwScanLine) return kDDERR_INVALIDPARAMS;
    *lpdwScanLine = 0;
    return kDD_OK;
}

HRESULT STDMETHODCALLTYPE Dx7DirectDraw::GetVerticalBlankStatus(LPBOOL lpbIsInVB) {
    if (!lpbIsInVB) return kDDERR_INVALIDPARAMS;
    *lpbIsInVB = TRUE;
    return kDD_OK;
}

HRESULT STDMETHODCALLTYPE Dx7DirectDraw::Initialize(GUID*) {
    return kDD_OK;
}

HRESULT STDMETHODCALLTYPE Dx7DirectDraw::RestoreDisplayMode() {
    {
        std::lock_guard<std::mutex> backendLock(backendMutex_);
        if (d3d11Backend_) {
            d3d11Backend_->ExitFullscreenIfActive();
        }
    }
    std::lock_guard<std::mutex> lock(stateMutex_);
    displayModeSet_ = false;
    return kDD_OK;
}

HRESULT STDMETHODCALLTYPE Dx7DirectDraw::SetCooperativeLevel(HWND hWnd, DWORD dwFlags) {
    const bool hasNormal = (dwFlags & kDDSCL_NORMAL) != 0;
    const bool hasExclusive = (dwFlags & kDDSCL_EXCLUSIVE) != 0;
    const bool hasFullscreen = (dwFlags & kDDSCL_FULLSCREEN) != 0;
    const bool hasSetFocus = (dwFlags & kDDSCL_SETFOCUSWINDOW) != 0;

    if (hasNormal && hasExclusive) {
        return kDDERR_INVALIDPARAMS;
    }
    if (hasFullscreen && !hasExclusive) {
        return kDDERR_INVALIDPARAMS;
    }
    if (hasExclusive && hWnd == nullptr) {
        return kDDERR_INVALIDPARAMS;
    }
    if (dwFlags == 0u) {
        return kDDERR_INVALIDPARAMS;
    }

    bool exitedExclusive = false;
    {
        std::lock_guard<std::mutex> lock(stateMutex_);
        if (hasSetFocus && !hasNormal && !hasExclusive) {
            focusHwnd_ = hWnd;
        } else {
            if (hWnd != nullptr) {
                deviceHwnd_ = hWnd;
                if (focusHwnd_ == nullptr) {
                    focusHwnd_ = hWnd;
                }
            }
            const bool wasExclusive = exclusiveFullscreen_;
            coopFlags_ = dwFlags;
            exclusiveFullscreen_ = hasExclusive && hasFullscreen;
            exitedExclusive = wasExclusive && !exclusiveFullscreen_;
        }
    }

    if (exitedExclusive) {
        std::lock_guard<std::mutex> backendLock(backendMutex_);
        if (d3d11Backend_) {
            d3d11Backend_->ExitFullscreenIfActive();
        }
    }

    BW_LOG_INFO(
        "IDirectDraw7::SetCooperativeLevel(hWnd=0x%08X, flags=0x%04X)",
        static_cast<unsigned>(reinterpret_cast<uintptr_t>(hWnd)),
        static_cast<unsigned>(dwFlags)
    );
    return kDD_OK;
}

HRESULT STDMETHODCALLTYPE Dx7DirectDraw::SetDisplayMode(
    DWORD dwWidth,
    DWORD dwHeight,
    DWORD dwBPP,
    DWORD dwRefreshRate,
    DWORD /*dwFlags*/
) {
    if (dwWidth < 320u || dwHeight < 200u || (dwBPP != 16u && dwBPP != 32u)) {
        return kDDERR_INVALIDMODE;
    }

    const DWORD effectiveHz = (dwRefreshRate > 1u) ? dwRefreshRate : 60u;
    {
        std::lock_guard<std::mutex> lock(stateMutex_);
        displayWidth_ = dwWidth;
        displayHeight_ = dwHeight;
        displayBpp_ = dwBPP;
        displayRefresh_ = effectiveHz;
        displayModeSet_ = true;
    }

    BW_LOG_INFO(
        "IDirectDraw7::SetDisplayMode(%ux%ux%u @ %uHz)",
        static_cast<unsigned>(dwWidth),
        static_cast<unsigned>(dwHeight),
        static_cast<unsigned>(dwBPP),
        static_cast<unsigned>(effectiveHz)
    );
    return kDD_OK;
}

HRESULT STDMETHODCALLTYPE Dx7DirectDraw::WaitForVerticalBlank(DWORD, HANDLE) {
    return kDD_OK;
}

HRESULT STDMETHODCALLTYPE Dx7DirectDraw::GetAvailableVidMem(
    DDSCAPS2* lpDDSCaps2,
    LPDWORD lpdwTotal,
    LPDWORD lpdwFree
) {
    if (!lpDDSCaps2) {
        return kDDERR_INVALIDPARAMS;
    }
    if (lpdwTotal) {
        *lpdwTotal = kReportedVidMemTotal;
    }
    if (lpdwFree) {
        *lpdwFree = kReportedVidMemFree;
    }
    return kDD_OK;
}

HRESULT STDMETHODCALLTYPE Dx7DirectDraw::GetSurfaceFromDC(HDC hdc, IDirectDrawSurface7** lpDDS) {
    if (!lpDDS) return kDDERR_INVALIDPARAMS;
    *lpDDS = nullptr;
    if (!hdc) return kDDERR_INVALIDPARAMS;

    Dx7Surface* found = surfaceRegistry_->FindSurfaceByDc(hdc);
    if (!found) {
        return kDDERR_NOTFOUND;
    }
    *lpDDS = found;
    return kDD_OK;
}

HRESULT STDMETHODCALLTYPE Dx7DirectDraw::RestoreAllSurfaces() {
    // Declared outside backendMutex_ so snapshotted surface refs are always released
    // outside backendMutex_, SurfaceRegistry::mutex, and all surface mutexes.
    struct SurfaceSnapshotGuard {
        std::vector<Dx7Surface*> surfaces;
        ~SurfaceSnapshotGuard() noexcept {
            for (Dx7Surface* s : surfaces) {
                if (s) {
                    s->Release();
                }
            }
        }
    } snapshotGuard;

    try {
        std::lock_guard<std::mutex> backendLock(backendMutex_);
        const bool deviceLost = d3d11Backend_ && d3d11Backend_->IsDeviceLost();
        const bool needsRecovery = deviceLost || backendRecoveryPending_;

        if (needsRecovery && d3d11Backend_) {
            // Drain all active Dx7Direct3DDevice operations on the old backend BEFORE releasing
            // surface GPU caches, snapshotting blast mask, or calling Shutdown() so every local
            // ComRef<T>, capture job enqueue, and blast-mask sync finishes strictly before
            // teardown (without ever acquiring deviceMutex_ under backendMutex_).
            d3d11Backend_->DrainActiveOperationsForShutdown();
        }

        if (surfaceRegistry_) {
            snapshotGuard.surfaces = surfaceRegistry_->SnapshotSurfaces();
            if (needsRecovery) {
                // Device-lost path: release all live surface GPU resources and clear
                // surfaceLost_ across all implicit chain members strictly BEFORE
                // D3D11Backend::Shutdown() destroys the ID3D11Device.
                for (Dx7Surface* s : snapshotGuard.surfaces) {
                    s->RestoreChain(/*releaseGpuResources=*/true);
                }
            } else {
                // Non-device-lost path: clear surfaceLost_ across all implicit chain
                // members while preserving live GPU resources (especially gpuAuthoritative
                // RTT surfaces so they do not revert to stale CPU pixels).
                for (Dx7Surface* s : snapshotGuard.surfaces) {
                    s->RestoreChain(/*releaseGpuResources=*/false);
                }
            }
        }

        if (needsRecovery) {
            if (d3d11Backend_) {
                BW_LOG_INFO("IDirectDraw7::RestoreAllSurfaces recovering lost D3D11 device");
                // Wait for and detach active bridge persistence callbacks BEFORE draining
                // pending bridge ops and transferring the CPU grid via zero-alloc swap.
                BlastMaskCpuSnapshot snapshot{};
                if (d3d11Backend_->DetachAndTakeBlastMaskSnapshot(snapshot)) {
                    pendingBlastMaskSnapshot_ = std::move(snapshot);
                } else {
                    pendingBlastMaskSnapshot_ = BlastMaskCpuSnapshot{};
                }
                backendRecoveryPending_ = true;
                d3d11Backend_->Shutdown();
                d3d11Backend_.reset();
            } else {
                BW_LOG_INFO("IDirectDraw7::RestoreAllSurfaces retrying D3D11 backend recreation");
            }

            bool outOfMemory = false;
            if (!EnsureD3D11BackendLocked(&outOfMemory)) {
                return outOfMemory ? kDDERR_OUTOFMEMORY : kDDERR_GENERIC;
            }
        }

        return kDD_OK;
    } catch (const std::bad_alloc&) {
        BW_LOG_ERROR("IDirectDraw7::RestoreAllSurfaces failed: out of memory");
        return kDDERR_OUTOFMEMORY;
    } catch (...) {
        BW_LOG_ERROR("IDirectDraw7::RestoreAllSurfaces failed: unexpected exception");
        return kDDERR_GENERIC;
    }
}

HRESULT STDMETHODCALLTYPE Dx7DirectDraw::TestCooperativeLevel() {
    std::lock_guard<std::mutex> backendLock(backendMutex_);
    if (backendRecoveryPending_ || (d3d11Backend_ && d3d11Backend_->IsDeviceLost())) {
        return kDDERR_SURFACELOST;
    }
    return kDD_OK;
}

HRESULT STDMETHODCALLTYPE Dx7DirectDraw::GetDeviceIdentifier(DDDEVICEIDENTIFIER2* lpdddi, DWORD /*dwFlags*/) {
    if (!lpdddi) {
        return kDDERR_INVALIDPARAMS;
    }

    // Zero only up through dwWHQLLevel (0x42C bytes) to guard #pragma pack(4) callers
    // against a 4-byte tail overwrite past the last struct field.
    constexpr size_t kUsedBytes = offsetof(DDDEVICEIDENTIFIER2, dwWHQLLevel) + sizeof(DWORD);
    static_assert(kUsedBytes == 0x42C, "DDDEVICEIDENTIFIER2 packed payload size must be 0x42C");
    std::memset(lpdddi, 0, kUsedBytes);

    std::snprintf(lpdddi->szDriver, sizeof(lpdddi->szDriver), "%s", "ddraw.dll");
    lpdddi->liDriverVersion.QuadPart = (1LL << 48) | (0LL << 32) | (0LL << 16) | 1LL;
    lpdddi->guidDeviceIdentifier = kBwPrimaryAdapterGuid;
    lpdddi->dwWHQLLevel = 0;

    bool gotAdapter = false;
    IDXGIFactory1* factory = nullptr;
    if (SUCCEEDED(CreateDXGIFactory1(__uuidof(IDXGIFactory1), reinterpret_cast<void**>(&factory))) && factory) {
        IDXGIAdapter1* adapter = nullptr;
        if (SUCCEEDED(factory->EnumAdapters1(0, &adapter)) && adapter) {
            DXGI_ADAPTER_DESC1 desc{};
            if (SUCCEEDED(adapter->GetDesc1(&desc))) {
                char adapterAscii[256]{};
                CopyAsciiSanitized(adapterAscii, sizeof(adapterAscii), desc.Description);
                if (adapterAscii[0] != '\0') {
                    std::snprintf(
                        lpdddi->szDescription,
                        sizeof(lpdddi->szDescription),
                        "Basov Works D3D11 Renderer (%s)",
                        adapterAscii
                    );
                } else {
                    std::snprintf(
                        lpdddi->szDescription,
                        sizeof(lpdddi->szDescription),
                        "%s",
                        "Basov Works D3D11 Renderer"
                    );
                }
                lpdddi->dwVendorId = desc.VendorId;
                lpdddi->dwDeviceId = desc.DeviceId;
                lpdddi->dwSubSysId = desc.SubSysId;
                lpdddi->dwRevision = desc.Revision;
                gotAdapter = true;
            }
            adapter->Release();
        }
        factory->Release();
    }

    if (!gotAdapter) {
        std::snprintf(
            lpdddi->szDescription,
            sizeof(lpdddi->szDescription),
            "%s",
            "Basov Works D3D11 Renderer (Fallback)"
        );
        lpdddi->dwVendorId = 0x1414u;
        lpdddi->dwDeviceId = 0x008Cu;
        lpdddi->dwSubSysId = 0u;
        lpdddi->dwRevision = 1u;
    }

    return kDD_OK;
}

HRESULT STDMETHODCALLTYPE Dx7DirectDraw::StartModeTest(LPSIZE, DWORD, DWORD) {
    return kDDERR_UNSUPPORTED;
}

HRESULT STDMETHODCALLTYPE Dx7DirectDraw::EvaluateMode(DWORD, DWORD*) {
    return kDDERR_UNSUPPORTED;
}

HRESULT Dx7DirectDraw::CreateLegacySurfaceImpl(
    DDSURFACEDESC* lpDDSurfaceDesc,
    IDirectDrawSurface** lplpDDSurface,
    IUnknown* pUnkOuter
) {
    if (pUnkOuter != nullptr) return CLASS_E_NOAGGREGATION;
    if (!lpDDSurfaceDesc || !lplpDDSurface || lpDDSurfaceDesc->dwSize != sizeof(DDSURFACEDESC)) {
        if (lplpDDSurface) *lplpDDSurface = nullptr;
        return kDDERR_INVALIDPARAMS;
    }
    *lplpDDSurface = nullptr;

    DDSURFACEDESC2 desc2{};
    ConvertLegacySurfaceDescTo2(*lpDDSurfaceDesc, desc2);

    IDirectDrawSurface7* surf7 = nullptr;
    const HRESULT hr = CreateSurface(&desc2, &surf7, pUnkOuter);
    if (FAILED(hr)) {
        return hr;
    }

    // Transfer single ownership ref directly to legacy tear-off pointer.
    *lplpDDSurface = static_cast<Dx7Surface*>(surf7)->GetLegacySurface();
    return kDD_OK;
}

HRESULT Dx7DirectDraw::EnumDisplayModesLegacyImpl(
    DWORD dwFlags,
    DDSURFACEDESC* lpDDSurfaceDesc,
    LPVOID lpContext,
    LPDDENUMMODESCALLBACK lpEnumModesCallback
) {
    if (!lpEnumModesCallback) return kDDERR_INVALIDPARAMS;
    if (lpDDSurfaceDesc != nullptr && lpDDSurfaceDesc->dwSize != sizeof(DDSURFACEDESC)) {
        return kDDERR_INVALIDPARAMS;
    }

    struct LegacyContext {
        LPDDENUMMODESCALLBACK cb;
        LPVOID userCtx;
    } ctx{lpEnumModesCallback, lpContext};

    DDSURFACEDESC2 filter2{};
    DDSURFACEDESC2* filterPtr = nullptr;
    if (lpDDSurfaceDesc != nullptr) {
        filter2.dwSize = sizeof(DDSURFACEDESC2);
        filter2.dwFlags = lpDDSurfaceDesc->dwFlags;
        filter2.dwWidth = lpDDSurfaceDesc->dwWidth;
        filter2.dwHeight = lpDDSurfaceDesc->dwHeight;
        filter2.dwRefreshRate = lpDDSurfaceDesc->dwRefreshRate;
        filter2.ddpfPixelFormat = lpDDSurfaceDesc->ddpfPixelFormat;
        filterPtr = &filter2;
    }

    auto thunk = [](DDSURFACEDESC2* desc2, LPVOID rawCtx) -> HRESULT {
        auto* c = static_cast<LegacyContext*>(rawCtx);
        DDSURFACEDESC legacy{};
        legacy.dwSize = sizeof(DDSURFACEDESC);
        legacy.dwFlags = desc2->dwFlags;
        legacy.dwWidth = desc2->dwWidth;
        legacy.dwHeight = desc2->dwHeight;
        legacy.lPitch = desc2->lPitch;
        legacy.dwRefreshRate = desc2->dwRefreshRate;
        legacy.ddpfPixelFormat = desc2->ddpfPixelFormat;
        return c->cb(&legacy, c->userCtx);
    };

    return EnumDisplayModes(dwFlags, filterPtr, &ctx, thunk);
}

HRESULT Dx7DirectDraw::EnumSurfacesLegacyImpl(
    DWORD dwFlags,
    DDSURFACEDESC* lpDDSD,
    LPVOID lpContext,
    LPDDENUMSURFACESCALLBACK lpEnumSurfacesCallback
) {
    if (!lpEnumSurfacesCallback) return kDDERR_INVALIDPARAMS;
    if (lpDDSD != nullptr && lpDDSD->dwSize != sizeof(DDSURFACEDESC)) {
        return kDDERR_INVALIDPARAMS;
    }

    DDSURFACEDESC2 filter2{};
    DDSURFACEDESC2* filterPtr = nullptr;
    if (lpDDSD != nullptr) {
        ConvertLegacySurfaceDescTo2(*lpDDSD, filter2);
        filterPtr = &filter2;
    }

    struct LegacyEnumCtx {
        LPDDENUMSURFACESCALLBACK cb;
        LPVOID userCtx;
    } ctx{lpEnumSurfacesCallback, lpContext};

    auto thunk = [](IDirectDrawSurface7* surf7, DDSURFACEDESC2* desc2, LPVOID rawCtx) -> HRESULT {
        auto* c = static_cast<LegacyEnumCtx*>(rawCtx);
        auto* s = static_cast<Dx7Surface*>(surf7);
        DDSURFACEDESC legacyDesc{};
        ConvertSurfaceDesc2ToLegacy(*desc2, legacyDesc);
        return c->cb(s->GetLegacySurface(), &legacyDesc, c->userCtx);
    };

    return EnumSurfaces(dwFlags, filterPtr, &ctx, thunk);
}

HRESULT Dx7DirectDraw::GetDisplayModeLegacyImpl(DDSURFACEDESC* lpDDSurfaceDesc) {
    if (!lpDDSurfaceDesc || lpDDSurfaceDesc->dwSize != sizeof(DDSURFACEDESC)) {
        return kDDERR_INVALIDPARAMS;
    }
    DDSURFACEDESC2 desc2{};
    desc2.dwSize = sizeof(DDSURFACEDESC2);
    const HRESULT hr = GetDisplayMode(&desc2);
    if (FAILED(hr)) return hr;

    std::memset(lpDDSurfaceDesc, 0, sizeof(DDSURFACEDESC));
    lpDDSurfaceDesc->dwSize = sizeof(DDSURFACEDESC);
    lpDDSurfaceDesc->dwFlags = desc2.dwFlags;
    lpDDSurfaceDesc->dwWidth = desc2.dwWidth;
    lpDDSurfaceDesc->dwHeight = desc2.dwHeight;
    lpDDSurfaceDesc->lPitch = desc2.lPitch;
    lpDDSurfaceDesc->dwRefreshRate = desc2.dwRefreshRate;
    lpDDSurfaceDesc->ddpfPixelFormat = desc2.ddpfPixelFormat;
    return kDD_OK;
}

HRESULT Dx7DirectDraw::GetGDISurfaceLegacyImpl(IDirectDrawSurface** lplpGDIDDSSurface) {
    if (!lplpGDIDDSSurface) return kDDERR_INVALIDPARAMS;
    *lplpGDIDDSSurface = nullptr;
    IDirectDrawSurface7* surf7 = nullptr;
    const HRESULT hr = GetGDISurface(&surf7);
    if (FAILED(hr)) return hr;
    *lplpGDIDDSSurface = static_cast<Dx7Surface*>(surf7)->GetLegacySurface();
    return kDD_OK;
}

// ---------------------------------------------------------------------------
// LegacyDirectDraw1 delegation
// ---------------------------------------------------------------------------

HRESULT STDMETHODCALLTYPE Dx7DirectDraw::LegacyDirectDraw1::QueryInterface(REFIID riid, void** ppvObject) {
    return owner_->QueryInterface(riid, ppvObject);
}
ULONG STDMETHODCALLTYPE Dx7DirectDraw::LegacyDirectDraw1::AddRef() { return owner_->AddRef(); }
ULONG STDMETHODCALLTYPE Dx7DirectDraw::LegacyDirectDraw1::Release() { return owner_->Release(); }
HRESULT STDMETHODCALLTYPE Dx7DirectDraw::LegacyDirectDraw1::Compact() { return owner_->Compact(); }
HRESULT STDMETHODCALLTYPE Dx7DirectDraw::LegacyDirectDraw1::CreateClipper(DWORD dwFlags, IDirectDrawClipper** lplpDDClipper, IUnknown* pUnkOuter) {
    return owner_->CreateClipper(dwFlags, lplpDDClipper, pUnkOuter);
}
HRESULT STDMETHODCALLTYPE Dx7DirectDraw::LegacyDirectDraw1::CreatePalette(DWORD dwFlags, LPPALETTEENTRY lpDDColorArray, IDirectDrawPalette** lplpDDPalette, IUnknown* pUnkOuter) {
    return owner_->CreatePalette(dwFlags, lpDDColorArray, lplpDDPalette, pUnkOuter);
}
HRESULT STDMETHODCALLTYPE Dx7DirectDraw::LegacyDirectDraw1::CreateSurface(DDSURFACEDESC* lpDDSurfaceDesc, IDirectDrawSurface** lplpDDSurface, IUnknown* pUnkOuter) {
    return owner_->CreateLegacySurfaceImpl(lpDDSurfaceDesc, lplpDDSurface, pUnkOuter);
}
HRESULT STDMETHODCALLTYPE Dx7DirectDraw::LegacyDirectDraw1::DuplicateSurface(IDirectDrawSurface*, IDirectDrawSurface** lplpDupDDSurface) {
    if (lplpDupDDSurface) *lplpDupDDSurface = nullptr;
    return kDDERR_UNSUPPORTED;
}
HRESULT STDMETHODCALLTYPE Dx7DirectDraw::LegacyDirectDraw1::EnumDisplayModes(DWORD dwFlags, DDSURFACEDESC* lpDDSurfaceDesc, LPVOID lpContext, LPDDENUMMODESCALLBACK lpEnumModesCallback) {
    return owner_->EnumDisplayModesLegacyImpl(dwFlags, lpDDSurfaceDesc, lpContext, lpEnumModesCallback);
}
HRESULT STDMETHODCALLTYPE Dx7DirectDraw::LegacyDirectDraw1::EnumSurfaces(DWORD dwFlags, DDSURFACEDESC* lpDDSD, LPVOID lpContext, LPDDENUMSURFACESCALLBACK lpEnumSurfacesCallback) {
    return owner_->EnumSurfacesLegacyImpl(dwFlags, lpDDSD, lpContext, lpEnumSurfacesCallback);
}
HRESULT STDMETHODCALLTYPE Dx7DirectDraw::LegacyDirectDraw1::FlipToGDISurface() { return owner_->FlipToGDISurface(); }
HRESULT STDMETHODCALLTYPE Dx7DirectDraw::LegacyDirectDraw1::GetCaps(DDCAPS* lpDDDriverCaps, DDCAPS* lpDDHELCaps) {
    return owner_->GetCaps(lpDDDriverCaps, lpDDHELCaps);
}
HRESULT STDMETHODCALLTYPE Dx7DirectDraw::LegacyDirectDraw1::GetDisplayMode(DDSURFACEDESC* lpDDSurfaceDesc) {
    return owner_->GetDisplayModeLegacyImpl(lpDDSurfaceDesc);
}
HRESULT STDMETHODCALLTYPE Dx7DirectDraw::LegacyDirectDraw1::GetFourCCCodes(LPDWORD lpNumCodes, LPDWORD lpCodes) {
    return owner_->GetFourCCCodes(lpNumCodes, lpCodes);
}
HRESULT STDMETHODCALLTYPE Dx7DirectDraw::LegacyDirectDraw1::GetGDISurface(IDirectDrawSurface** lplpGDIDDSSurface) {
    return owner_->GetGDISurfaceLegacyImpl(lplpGDIDDSSurface);
}
HRESULT STDMETHODCALLTYPE Dx7DirectDraw::LegacyDirectDraw1::GetMonitorFrequency(LPDWORD lpdwFrequency) {
    return owner_->GetMonitorFrequency(lpdwFrequency);
}
HRESULT STDMETHODCALLTYPE Dx7DirectDraw::LegacyDirectDraw1::GetScanLine(LPDWORD lpdwScanLine) {
    return owner_->GetScanLine(lpdwScanLine);
}
HRESULT STDMETHODCALLTYPE Dx7DirectDraw::LegacyDirectDraw1::GetVerticalBlankStatus(LPBOOL lpbIsInVB) {
    return owner_->GetVerticalBlankStatus(lpbIsInVB);
}
HRESULT STDMETHODCALLTYPE Dx7DirectDraw::LegacyDirectDraw1::Initialize(GUID* lpGUID) {
    return owner_->Initialize(lpGUID);
}
HRESULT STDMETHODCALLTYPE Dx7DirectDraw::LegacyDirectDraw1::RestoreDisplayMode() {
    return owner_->RestoreDisplayMode();
}
HRESULT STDMETHODCALLTYPE Dx7DirectDraw::LegacyDirectDraw1::SetCooperativeLevel(HWND hWnd, DWORD dwFlags) {
    return owner_->SetCooperativeLevel(hWnd, dwFlags);
}
HRESULT STDMETHODCALLTYPE Dx7DirectDraw::LegacyDirectDraw1::SetDisplayMode(DWORD dwWidth, DWORD dwHeight, DWORD dwBPP) {
    return owner_->SetDisplayMode(dwWidth, dwHeight, dwBPP, 0u, 0u);
}
HRESULT STDMETHODCALLTYPE Dx7DirectDraw::LegacyDirectDraw1::WaitForVerticalBlank(DWORD dwFlags, HANDLE hEvent) {
    return owner_->WaitForVerticalBlank(dwFlags, hEvent);
}

// ---------------------------------------------------------------------------
// LegacyDirectDraw2 delegation
// ---------------------------------------------------------------------------

HRESULT STDMETHODCALLTYPE Dx7DirectDraw::LegacyDirectDraw2::QueryInterface(REFIID riid, void** ppvObject) {
    return owner_->QueryInterface(riid, ppvObject);
}
ULONG STDMETHODCALLTYPE Dx7DirectDraw::LegacyDirectDraw2::AddRef() { return owner_->AddRef(); }
ULONG STDMETHODCALLTYPE Dx7DirectDraw::LegacyDirectDraw2::Release() { return owner_->Release(); }
HRESULT STDMETHODCALLTYPE Dx7DirectDraw::LegacyDirectDraw2::Compact() { return owner_->Compact(); }
HRESULT STDMETHODCALLTYPE Dx7DirectDraw::LegacyDirectDraw2::CreateClipper(DWORD dwFlags, IDirectDrawClipper** lplpDDClipper, IUnknown* pUnkOuter) {
    return owner_->CreateClipper(dwFlags, lplpDDClipper, pUnkOuter);
}
HRESULT STDMETHODCALLTYPE Dx7DirectDraw::LegacyDirectDraw2::CreatePalette(DWORD dwFlags, LPPALETTEENTRY lpDDColorArray, IDirectDrawPalette** lplpDDPalette, IUnknown* pUnkOuter) {
    return owner_->CreatePalette(dwFlags, lpDDColorArray, lplpDDPalette, pUnkOuter);
}
HRESULT STDMETHODCALLTYPE Dx7DirectDraw::LegacyDirectDraw2::CreateSurface(DDSURFACEDESC* lpDDSurfaceDesc, IDirectDrawSurface** lplpDDSurface, IUnknown* pUnkOuter) {
    return owner_->CreateLegacySurfaceImpl(lpDDSurfaceDesc, lplpDDSurface, pUnkOuter);
}
HRESULT STDMETHODCALLTYPE Dx7DirectDraw::LegacyDirectDraw2::DuplicateSurface(IDirectDrawSurface*, IDirectDrawSurface** lplpDupDDSurface) {
    if (lplpDupDDSurface) *lplpDupDDSurface = nullptr;
    return kDDERR_UNSUPPORTED;
}
HRESULT STDMETHODCALLTYPE Dx7DirectDraw::LegacyDirectDraw2::EnumDisplayModes(DWORD dwFlags, DDSURFACEDESC* lpDDSurfaceDesc, LPVOID lpContext, LPDDENUMMODESCALLBACK lpEnumModesCallback) {
    return owner_->EnumDisplayModesLegacyImpl(dwFlags, lpDDSurfaceDesc, lpContext, lpEnumModesCallback);
}
HRESULT STDMETHODCALLTYPE Dx7DirectDraw::LegacyDirectDraw2::EnumSurfaces(DWORD dwFlags, DDSURFACEDESC* lpDDSD, LPVOID lpContext, LPDDENUMSURFACESCALLBACK lpEnumSurfacesCallback) {
    return owner_->EnumSurfacesLegacyImpl(dwFlags, lpDDSD, lpContext, lpEnumSurfacesCallback);
}
HRESULT STDMETHODCALLTYPE Dx7DirectDraw::LegacyDirectDraw2::FlipToGDISurface() { return owner_->FlipToGDISurface(); }
HRESULT STDMETHODCALLTYPE Dx7DirectDraw::LegacyDirectDraw2::GetCaps(DDCAPS* lpDDDriverCaps, DDCAPS* lpDDHELCaps) {
    return owner_->GetCaps(lpDDDriverCaps, lpDDHELCaps);
}
HRESULT STDMETHODCALLTYPE Dx7DirectDraw::LegacyDirectDraw2::GetDisplayMode(DDSURFACEDESC* lpDDSurfaceDesc) {
    return owner_->GetDisplayModeLegacyImpl(lpDDSurfaceDesc);
}
HRESULT STDMETHODCALLTYPE Dx7DirectDraw::LegacyDirectDraw2::GetFourCCCodes(LPDWORD lpNumCodes, LPDWORD lpCodes) {
    return owner_->GetFourCCCodes(lpNumCodes, lpCodes);
}
HRESULT STDMETHODCALLTYPE Dx7DirectDraw::LegacyDirectDraw2::GetGDISurface(IDirectDrawSurface** lplpGDIDDSSurface) {
    return owner_->GetGDISurfaceLegacyImpl(lplpGDIDDSSurface);
}
HRESULT STDMETHODCALLTYPE Dx7DirectDraw::LegacyDirectDraw2::GetMonitorFrequency(LPDWORD lpdwFrequency) {
    return owner_->GetMonitorFrequency(lpdwFrequency);
}
HRESULT STDMETHODCALLTYPE Dx7DirectDraw::LegacyDirectDraw2::GetScanLine(LPDWORD lpdwScanLine) {
    return owner_->GetScanLine(lpdwScanLine);
}
HRESULT STDMETHODCALLTYPE Dx7DirectDraw::LegacyDirectDraw2::GetVerticalBlankStatus(LPBOOL lpbIsInVB) {
    return owner_->GetVerticalBlankStatus(lpbIsInVB);
}
HRESULT STDMETHODCALLTYPE Dx7DirectDraw::LegacyDirectDraw2::Initialize(GUID* lpGUID) {
    return owner_->Initialize(lpGUID);
}
HRESULT STDMETHODCALLTYPE Dx7DirectDraw::LegacyDirectDraw2::RestoreDisplayMode() {
    return owner_->RestoreDisplayMode();
}
HRESULT STDMETHODCALLTYPE Dx7DirectDraw::LegacyDirectDraw2::SetCooperativeLevel(HWND hWnd, DWORD dwFlags) {
    return owner_->SetCooperativeLevel(hWnd, dwFlags);
}
HRESULT STDMETHODCALLTYPE Dx7DirectDraw::LegacyDirectDraw2::SetDisplayMode(DWORD dwWidth, DWORD dwHeight, DWORD dwBPP, DWORD dwRefreshRate, DWORD dwFlags) {
    return owner_->SetDisplayMode(dwWidth, dwHeight, dwBPP, dwRefreshRate, dwFlags);
}
HRESULT STDMETHODCALLTYPE Dx7DirectDraw::LegacyDirectDraw2::WaitForVerticalBlank(DWORD dwFlags, HANDLE hEvent) {
    return owner_->WaitForVerticalBlank(dwFlags, hEvent);
}
HRESULT STDMETHODCALLTYPE Dx7DirectDraw::LegacyDirectDraw2::GetAvailableVidMem(DDSCAPS* lpDDSCaps, LPDWORD lpdwTotal, LPDWORD lpdwFree) {
    if (!lpDDSCaps) return kDDERR_INVALIDPARAMS;
    DDSCAPS2 caps2{};
    caps2.dwCaps = lpDDSCaps->dwCaps;
    return owner_->GetAvailableVidMem(&caps2, lpdwTotal, lpdwFree);
}

// ---------------------------------------------------------------------------
// Public Factory & Enumeration Entry Points
// ---------------------------------------------------------------------------

HRESULT CreateDirectDraw(GUID* /*lpGUID*/, IDirectDraw** lplpDD, IUnknown* pUnkOuter) {
    if (pUnkOuter != nullptr) {
        return CLASS_E_NOAGGREGATION;
    }
    if (!lplpDD) {
        return kDDERR_INVALIDPARAMS;
    }
    auto* dd = new Dx7DirectDraw();
    *lplpDD = dd->GetLegacyDirectDraw1();
    BW_LOG_INFO("DirectDrawCreate -> IDirectDraw* created");
    return kDD_OK;
}

HRESULT CreateDirectDrawEx(GUID* /*lpGUID*/, LPVOID* lplpDD, REFIID iid, IUnknown* pUnkOuter) {
    if (pUnkOuter != nullptr) {
        return CLASS_E_NOAGGREGATION;
    }
    if (!lplpDD) {
        return kDDERR_INVALIDPARAMS;
    }
    *lplpDD = nullptr;
    if (!GuidEquals(iid, kIID_IDirectDraw7)) {
        return kDDERR_INVALIDPARAMS;
    }
    auto* dd = new Dx7DirectDraw();
    *lplpDD = static_cast<IDirectDraw7*>(dd);
    BW_LOG_INFO("DirectDrawCreateEx -> IDirectDraw7* created");
    return kDD_OK;
}

HRESULT EnumerateDirectDrawExA(LPDDENUMCALLBACKEXA lpCallback, LPVOID lpContext, DWORD dwFlags) {
    if (!lpCallback) {
        return kDDERR_INVALIDPARAMS;
    }

    char description[] = "Primary Display Driver (Basov Works D3D11)";
    char driverName[] = "display";
    const POINT origin{0, 0};
    const HMONITOR primaryMonitor = MonitorFromPoint(origin, MONITOR_DEFAULTTOPRIMARY);

    BW_LOG_INFO("DirectDrawEnumerateExA(flags=0x%X)", static_cast<unsigned>(dwFlags));
    lpCallback(nullptr, description, driverName, lpContext, primaryMonitor);
    return kDD_OK;
}

} // namespace bw::dx7
