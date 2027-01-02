#include "dx7/dx7_surface.h"

#include "common/bw_logger.h"
#include "dx7/dx7_d3d11.h"
#include "dx7/dx7_ddraw.h"
#include "dx7/dx7_guids.h"

#include <d3d11.h>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace bw::dx7 {

namespace {

std::atomic<int64_t> g_liveSurfaceCount{0};

void LogInvalidPixelFormat(const char* reason, const DDSURFACEDESC2& desc) noexcept {
    const DDPIXELFORMAT& pf = desc.ddpfPixelFormat;
    BW_LOG_WARN(
        "Dx7Surface::Create: DDERR_INVALIDPIXELFORMAT (%s): "
        "ddpf.dwSize=%lu, dwFlags=0x%08X, dwRGBBitCount=%lu, "
        "R=0x%08X, G=0x%08X, B=0x%08X, A=0x%08X, dwFourCC=0x%08X, dwCaps=0x%08X",
        reason ? reason : "unknown",
        static_cast<unsigned long>(pf.dwSize),
        static_cast<unsigned>(pf.dwFlags),
        static_cast<unsigned long>(pf.dwRGBBitCount),
        static_cast<unsigned>(pf.dwRBitMask),
        static_cast<unsigned>(pf.dwGBitMask),
        static_cast<unsigned>(pf.dwBBitMask),
        static_cast<unsigned>(pf.dwRGBAlphaBitMask),
        static_cast<unsigned>(pf.dwFourCC),
        static_cast<unsigned>(desc.ddsCaps.dwCaps)
    );
}

bool CapsMatch(const DDSCAPS2& surfaceCaps, const DDSCAPS2& requested) noexcept {
    if (requested.dwCaps == 0u && requested.dwCaps2 == 0u &&
        requested.dwCaps3 == 0u && requested.dwCaps4 == 0u) {
        return false;
    }
    return ((surfaceCaps.dwCaps & requested.dwCaps) == requested.dwCaps) &&
           ((surfaceCaps.dwCaps2 & requested.dwCaps2) == requested.dwCaps2) &&
           ((surfaceCaps.dwCaps3 & requested.dwCaps3) == requested.dwCaps3) &&
           ((surfaceCaps.dwCaps4 & requested.dwCaps4) == requested.dwCaps4);
}

bool ValidateSurfaceRect(const RECT& rc, uint32_t width, uint32_t height) noexcept {
    return rc.left >= 0 && rc.top >= 0 &&
           rc.left < rc.right && rc.top < rc.bottom &&
           static_cast<uint32_t>(rc.right) <= width &&
           static_cast<uint32_t>(rc.bottom) <= height;
}

uint32_t ComputeMaxMipLevels(uint32_t width, uint32_t height) noexcept {
    uint32_t levels = 1u;
    uint32_t w = width;
    uint32_t h = height;
    while (w > 1u || h > 1u) {
        w = std::max<uint32_t>(1u, w >> 1);
        h = std::max<uint32_t>(1u, h >> 1);
        ++levels;
    }
    return levels;
}

// Clips dstRect against [0, dstW] x [0, dstH] and adjusts srcRect proportionally.
// Returns false if the clipped destination rect becomes empty.
bool ClipPrimaryBltRects(
    RECT& dstRect,
    RECT* srcRect,
    uint32_t dstW,
    uint32_t dstH
) noexcept {
    const RECT bounds{0, 0, static_cast<LONG>(dstW), static_cast<LONG>(dstH)};
    RECT clipped{};
    clipped.left = std::max(dstRect.left, bounds.left);
    clipped.top = std::max(dstRect.top, bounds.top);
    clipped.right = std::min(dstRect.right, bounds.right);
    clipped.bottom = std::min(dstRect.bottom, bounds.bottom);

    if (clipped.left >= clipped.right || clipped.top >= clipped.bottom) {
        return false;
    }

    if (srcRect != nullptr &&
        (clipped.left != dstRect.left || clipped.top != dstRect.top ||
         clipped.right != dstRect.right || clipped.bottom != dstRect.bottom)) {
        const double origDstW = static_cast<double>(dstRect.right - dstRect.left);
        const double origDstH = static_cast<double>(dstRect.bottom - dstRect.top);
        const double origSrcW = static_cast<double>(srcRect->right - srcRect->left);
        const double origSrcH = static_cast<double>(srcRect->bottom - srcRect->top);

        const LONG origSrcLeft = srcRect->left;
        const LONG origSrcTop = srcRect->top;
        const LONG origSrcRight = srcRect->right;
        const LONG origSrcBottom = srcRect->bottom;

        const double tL = static_cast<double>(clipped.left - dstRect.left) / origDstW;
        const double tT = static_cast<double>(clipped.top - dstRect.top) / origDstH;
        const double tR = static_cast<double>(clipped.right - dstRect.left) / origDstW;
        const double tB = static_cast<double>(clipped.bottom - dstRect.top) / origDstH;

        LONG newSrcL = origSrcLeft + static_cast<LONG>(std::floor(tL * origSrcW));
        LONG newSrcT = origSrcTop + static_cast<LONG>(std::floor(tT * origSrcH));
        LONG newSrcR = origSrcLeft + static_cast<LONG>(std::ceil(tR * origSrcW));
        LONG newSrcB = origSrcTop + static_cast<LONG>(std::ceil(tB * origSrcH));

        newSrcL = std::clamp(newSrcL, origSrcLeft, origSrcRight - 1);
        newSrcT = std::clamp(newSrcT, origSrcTop, origSrcBottom - 1);
        newSrcR = std::clamp(newSrcR, newSrcL + 1, origSrcRight);
        newSrcB = std::clamp(newSrcB, newSrcT + 1, origSrcBottom);

        srcRect->left = newSrcL;
        srcRect->top = newSrcT;
        srcRect->right = newSrcR;
        srcRect->bottom = newSrcB;
    }

    dstRect = clipped;
    return true;
}

} // namespace

// ---------------------------------------------------------------------------
// Struct conversion helpers
// ---------------------------------------------------------------------------

void ConvertSurfaceDesc2ToLegacy(const DDSURFACEDESC2& src, DDSURFACEDESC& dst) noexcept {
    std::memset(&dst, 0, sizeof(DDSURFACEDESC));
    dst.dwSize = sizeof(DDSURFACEDESC);
    dst.dwFlags = src.dwFlags;
    dst.dwHeight = src.dwHeight;
    dst.dwWidth = src.dwWidth;
    dst.lPitch = src.lPitch;
    dst.dwBackBufferCount = src.dwBackBufferCount;
    if ((src.ddsCaps.dwCaps & kDDSCAPS_ZBUFFER) != 0 &&
        (src.ddpfPixelFormat.dwFlags & kDDPF_ZBUFFER) != 0) {
        dst.dwZBufferBitDepth = src.ddpfPixelFormat.dwZBufferBitDepth;
        dst.dwFlags |= kDDSD_ZBUFFERBITDEPTH;
    } else if ((src.dwFlags & kDDSD_MIPMAPCOUNT) != 0) {
        dst.dwMipMapCount = src.dwMipMapCount;
    } else {
        dst.dwRefreshRate = src.dwRefreshRate;
    }
    dst.dwAlphaBitDepth = src.dwAlphaBitDepth;
    dst.dwReserved = src.dwReserved;
    dst.lpSurface = src.lpSurface;
    dst.ddckCKDestOverlay = src.ddckCKDestOverlay;
    dst.ddckCKDestBlt = src.ddckCKDestBlt;
    dst.ddckCKSrcOverlay = src.ddckCKSrcOverlay;
    dst.ddckCKSrcBlt = src.ddckCKSrcBlt;
    dst.ddpfPixelFormat = src.ddpfPixelFormat;
    dst.ddsCaps.dwCaps = src.ddsCaps.dwCaps;
}

void ConvertLegacySurfaceDescTo2(const DDSURFACEDESC& src, DDSURFACEDESC2& dst) noexcept {
    std::memset(&dst, 0, sizeof(DDSURFACEDESC2));
    dst.dwSize = sizeof(DDSURFACEDESC2);
    dst.dwFlags = src.dwFlags;
    dst.dwHeight = src.dwHeight;
    dst.dwWidth = src.dwWidth;
    dst.lPitch = src.lPitch;
    dst.dwBackBufferCount = src.dwBackBufferCount;
    if ((src.dwFlags & kDDSD_MIPMAPCOUNT) != 0) {
        dst.dwMipMapCount = src.dwMipMapCount;
    } else if ((src.dwFlags & kDDSD_REFRESHRATE) != 0) {
        dst.dwRefreshRate = src.dwRefreshRate;
    }
    dst.dwAlphaBitDepth = src.dwAlphaBitDepth;
    dst.dwReserved = src.dwReserved;
    dst.lpSurface = src.lpSurface;
    dst.ddckCKDestOverlay = src.ddckCKDestOverlay;
    dst.ddckCKDestBlt = src.ddckCKDestBlt;
    dst.ddckCKSrcOverlay = src.ddckCKSrcOverlay;
    dst.ddckCKSrcBlt = src.ddckCKSrcBlt;
    dst.ddpfPixelFormat = src.ddpfPixelFormat;
    dst.ddsCaps.dwCaps = src.ddsCaps.dwCaps;

    if ((src.ddsCaps.dwCaps & kDDSCAPS_ZBUFFER) != 0 &&
        (src.dwFlags & kDDSD_ZBUFFERBITDEPTH) != 0 &&
        (src.dwFlags & kDDSD_PIXELFORMAT) == 0) {
        PixelFormat zfmt = PixelFormat::Z16;
        if (src.dwZBufferBitDepth == 24u) {
            zfmt = PixelFormat::Z24;
        } else if (src.dwZBufferBitDepth == 32u) {
            zfmt = PixelFormat::Z32;
        }
        dst.ddpfPixelFormat = MakePixelFormat(zfmt);
        dst.dwFlags |= kDDSD_PIXELFORMAT;
    }
}

// ---------------------------------------------------------------------------
// SurfaceRegistry
// ---------------------------------------------------------------------------

void SurfaceRegistry::RegisterSurface(Dx7Surface* surface) {
    if (!surface) return;
    std::lock_guard<std::mutex> lock(mutex);
    rootSurfaces.push_back(surface);
}

void SurfaceRegistry::UnregisterSurface(Dx7Surface* surface) {
    if (!surface) return;
    std::lock_guard<std::mutex> lock(mutex);
    auto it = std::find(rootSurfaces.begin(), rootSurfaces.end(), surface);
    if (it != rootSurfaces.end()) {
        rootSurfaces.erase(it);
    }
    activeDcs.erase(
        std::remove_if(
            activeDcs.begin(),
            activeDcs.end(),
            [surface](const std::pair<HDC, Dx7Surface*>& entry) { return entry.second == surface; }
        ),
        activeDcs.end()
    );
}

void SurfaceRegistry::RegisterDc(HDC hdc, Dx7Surface* surface) {
    if (!hdc || !surface) return;
    std::lock_guard<std::mutex> lock(mutex);
    activeDcs.emplace_back(hdc, surface);
}

void SurfaceRegistry::UnregisterDc(HDC hdc, Dx7Surface* surface) {
    std::lock_guard<std::mutex> lock(mutex);
    activeDcs.erase(
        std::remove_if(
            activeDcs.begin(),
            activeDcs.end(),
            [hdc, surface](const std::pair<HDC, Dx7Surface*>& entry) {
                return entry.first == hdc && entry.second == surface;
            }
        ),
        activeDcs.end()
    );
}

std::vector<Dx7Surface*> SurfaceRegistry::SnapshotSurfaces() {
    std::vector<Dx7Surface*> snapshot;
    std::lock_guard<std::mutex> lock(mutex);
    snapshot.reserve(rootSurfaces.size());
    for (Dx7Surface* s : rootSurfaces) {
        if (s && s->TryAddRef()) {
            snapshot.push_back(s);
        }
    }
    return snapshot;
}

Dx7Surface* SurfaceRegistry::FindSurfaceByDc(HDC hdc) {
    if (!hdc) return nullptr;
    std::lock_guard<std::mutex> lock(mutex);
    for (const auto& entry : activeDcs) {
        if (entry.first == hdc && entry.second && entry.second->TryAddRef()) {
            return entry.second;
        }
    }
    return nullptr;
}

// ---------------------------------------------------------------------------
// Dx7Clipper
// ---------------------------------------------------------------------------

HRESULT STDMETHODCALLTYPE Dx7Clipper::QueryInterface(REFIID riid, void** ppvObject) {
    if (!ppvObject) return E_POINTER;
    *ppvObject = nullptr;
    if (GuidEquals(riid, kIID_IUnknown) || GuidEquals(riid, kIID_IDirectDrawClipper)) {
        *ppvObject = static_cast<IDirectDrawClipper*>(this);
        AddRef();
        return kDD_OK;
    }
    return kDDERR_NOINTERFACE;
}

ULONG STDMETHODCALLTYPE Dx7Clipper::AddRef() {
    return static_cast<ULONG>(refCount_.fetch_add(1, std::memory_order_relaxed) + 1);
}

ULONG STDMETHODCALLTYPE Dx7Clipper::Release() {
    const LONG remaining = refCount_.fetch_sub(1, std::memory_order_acq_rel) - 1;
    if (remaining == 0) {
        delete this;
    }
    return static_cast<ULONG>(remaining);
}

HRESULT STDMETHODCALLTYPE Dx7Clipper::GetClipList(LPRECT lpRect, LPRGNDATA lpClipList, LPDWORD lpdwSize) {
    if (!lpdwSize) return kDDERR_INVALIDPARAMS;

    std::vector<RECT> rects;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (hwnd_ != nullptr) {
            RECT client{};
            if (GetClientRect(hwnd_, &client) != FALSE) {
                POINT tl{client.left, client.top};
                POINT br{client.right, client.bottom};
                ClientToScreen(hwnd_, &tl);
                ClientToScreen(hwnd_, &br);
                RECT screenRect{tl.x, tl.y, br.x, br.y};
                if (screenRect.left < screenRect.right && screenRect.top < screenRect.bottom) {
                    rects.push_back(screenRect);
                }
            }
        } else {
            rects = clipRects_;
        }
    }

    if (lpRect != nullptr) {
        std::vector<RECT> clipped;
        clipped.reserve(rects.size());
        for (const RECT& r : rects) {
            RECT inter{};
            if (IntersectRect(&inter, &r, lpRect) != FALSE) {
                clipped.push_back(inter);
            }
        }
        rects = std::move(clipped);
    }

    const DWORD requiredSize = static_cast<DWORD>(sizeof(RGNDATAHEADER) + rects.size() * sizeof(RECT));
    if (lpClipList == nullptr) {
        *lpdwSize = requiredSize;
        return kDD_OK;
    }
    if (*lpdwSize < requiredSize) {
        *lpdwSize = requiredSize;
        return kDDERR_MOREDATA;
    }

    lpClipList->rdh.dwSize = sizeof(RGNDATAHEADER);
    lpClipList->rdh.iType = RDH_RECTANGLES;
    lpClipList->rdh.nCount = static_cast<DWORD>(rects.size());
    lpClipList->rdh.nRgnSize = static_cast<DWORD>(rects.size() * sizeof(RECT));
    if (rects.empty()) {
        lpClipList->rdh.rcBound = RECT{0, 0, 0, 0};
    } else {
        RECT bound = rects[0];
        for (size_t i = 1; i < rects.size(); ++i) {
            bound.left = std::min(bound.left, rects[i].left);
            bound.top = std::min(bound.top, rects[i].top);
            bound.right = std::max(bound.right, rects[i].right);
            bound.bottom = std::max(bound.bottom, rects[i].bottom);
        }
        lpClipList->rdh.rcBound = bound;
        std::memcpy(lpClipList->Buffer, rects.data(), rects.size() * sizeof(RECT));
    }
    *lpdwSize = requiredSize;
    return kDD_OK;
}

HRESULT STDMETHODCALLTYPE Dx7Clipper::GetHWnd(HWND* lphWnd) {
    if (!lphWnd) return kDDERR_INVALIDPARAMS;
    std::lock_guard<std::mutex> lock(mutex_);
    *lphWnd = hwnd_;
    return kDD_OK;
}

HRESULT STDMETHODCALLTYPE Dx7Clipper::Initialize(IDirectDraw*, DWORD) {
    return kDD_OK;
}

HRESULT STDMETHODCALLTYPE Dx7Clipper::IsClipListChanged(BOOL* lpbChanged) {
    if (!lpbChanged) return kDDERR_INVALIDPARAMS;
    *lpbChanged = FALSE;
    return kDD_OK;
}

HRESULT STDMETHODCALLTYPE Dx7Clipper::SetClipList(LPRGNDATA lpClipList, DWORD) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (hwnd_ != nullptr) {
        return kDDERR_CLIPPERISUSINGHWND;
    }
    if (lpClipList == nullptr) {
        clipRects_.clear();
        return kDD_OK;
    }
    if (lpClipList->rdh.dwSize != sizeof(RGNDATAHEADER) || lpClipList->rdh.iType != RDH_RECTANGLES) {
        return kDDERR_INVALIDCLIPLIST;
    }
    clipRects_.resize(lpClipList->rdh.nCount);
    if (lpClipList->rdh.nCount > 0) {
        std::memcpy(clipRects_.data(), lpClipList->Buffer, lpClipList->rdh.nCount * sizeof(RECT));
    }
    return kDD_OK;
}

HRESULT STDMETHODCALLTYPE Dx7Clipper::SetHWnd(DWORD, HWND hWnd) {
    std::lock_guard<std::mutex> lock(mutex_);
    hwnd_ = hWnd;
    if (hWnd != nullptr) {
        clipRects_.clear();
    }
    return kDD_OK;
}

// ---------------------------------------------------------------------------
// Dx7Surface construction, lifetime & static helpers
// ---------------------------------------------------------------------------

int64_t Dx7Surface::GetLiveSurfaceCount() noexcept {
    return g_liveSurfaceCount.load(std::memory_order_acquire);
}

Dx7Surface* Dx7Surface::FromInterface(IDirectDrawSurface7* iface) noexcept {
    if (!iface) return nullptr;
    return dynamic_cast<Dx7Surface*>(iface);
}

Dx7Surface* Dx7Surface::FromLegacyInterface(IDirectDrawSurface* iface) noexcept {
    if (!iface) return nullptr;
    auto* leg = dynamic_cast<LegacySurface*>(iface);
    return leg ? leg->Owner() : nullptr;
}

Dx7Surface::Dx7Surface(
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
)
    : registry_(registry),
      chain_(chain),
      registeredRoot_(registeredRoot),
      width_(width),
      height_(height),
      pitch_(ComputeAlignedPitch(width, pixelFormat)),
      pixelFormat_(pixelFormat),
      ddpf_(ddpf),
      caps_(caps),
      mipLevel_(mipLevel),
      mipCount_(mipCount),
      backBufferCount_(backBufferCount),
      pixels_(static_cast<size_t>(pitch_) * height, 0u),
      legacy_(this) {
    ddpf_.dwSize = sizeof(DDPIXELFORMAT);
    g_liveSurfaceCount.fetch_add(1, std::memory_order_relaxed);
}

Dx7Surface::~Dx7Surface() {
    ReleaseExternalResources();
    g_liveSurfaceCount.fetch_sub(1, std::memory_order_release);
}

void Dx7Surface::GpuCache::ReleaseAll() noexcept {
    if (rtv) {
        rtv->Release();
        rtv = nullptr;
        D3D11Backend::TrackGpuResourceReleased(1);
    }
    if (srv) {
        srv->Release();
        srv = nullptr;
        D3D11Backend::TrackGpuResourceReleased(1);
    }
    if (texture) {
        texture->Release();
        texture = nullptr;
        D3D11Backend::TrackGpuResourceReleased(1);
    }
    if (dsv) {
        dsv->Release();
        dsv = nullptr;
        D3D11Backend::TrackGpuResourceReleased(1);
    }
    if (depthTexture) {
        depthTexture->Release();
        depthTexture = nullptr;
        D3D11Backend::TrackGpuResourceReleased(1);
    }
    deviceTag = nullptr;
    width = 0u;
    height = 0u;
    mipCount = 0u;
    uploadedMipGens.clear();
    uploadedHasRootColorKey = false;
    uploadedRootColorKey = DDCOLORKEY{};
    gpuAuthoritative = false;
    depthSrvUnavailable = false;
}

void Dx7Surface::ReleaseGpuResources() noexcept {
    std::lock_guard<std::mutex> lock(gpuMutex_);
    gpuCache_.ReleaseAll();
}

void Dx7Surface::ReleaseChainGpuResources() noexcept {
    if (chain_ != nullptr) {
        for (Dx7Surface* member : chain_->members) {
            if (member) {
                member->ReleaseGpuResources();
            }
        }
    } else {
        ReleaseGpuResources();
    }
}

void Dx7Surface::RestoreChain(bool releaseGpuResources) noexcept {
    if (chain_ != nullptr) {
        for (Dx7Surface* member : chain_->members) {
            if (member) {
                member->surfaceLost_.store(false, std::memory_order_release);
                if (releaseGpuResources) {
                    member->ReleaseGpuResources();
                }
            }
        }
    } else {
        surfaceLost_.store(false, std::memory_order_release);
        if (releaseGpuResources) {
            ReleaseGpuResources();
        }
    }
}

ID3D11Texture2D* Dx7Surface::GetGpuTexture() const {
    std::lock_guard<std::mutex> lock(gpuMutex_);
    return gpuCache_.texture;
}

ID3D11ShaderResourceView* Dx7Surface::GetGpuSrv() const {
    std::lock_guard<std::mutex> lock(gpuMutex_);
    return gpuCache_.srv;
}

ID3D11RenderTargetView* Dx7Surface::GetGpuRtv() const {
    std::lock_guard<std::mutex> lock(gpuMutex_);
    return gpuCache_.rtv;
}

ID3D11DepthStencilView* Dx7Surface::GetGpuDsv() const {
    std::lock_guard<std::mutex> lock(gpuMutex_);
    return gpuCache_.dsv;
}

ComRef<ID3D11Texture2D> Dx7Surface::AcquireGpuTexture() const noexcept {
    std::lock_guard<std::mutex> lock(gpuMutex_);
    return ComRef<ID3D11Texture2D>::CopyFrom(gpuCache_.texture);
}

ComRef<ID3D11Texture2D> Dx7Surface::AcquireGpuDepthTexture() const noexcept {
    std::lock_guard<std::mutex> lock(gpuMutex_);
    return ComRef<ID3D11Texture2D>::CopyFrom(gpuCache_.depthTexture);
}

ComRef<ID3D11ShaderResourceView> Dx7Surface::AcquireGpuSrv() const noexcept {
    std::lock_guard<std::mutex> lock(gpuMutex_);
    return ComRef<ID3D11ShaderResourceView>::CopyFrom(gpuCache_.srv);
}

ComRef<ID3D11RenderTargetView> Dx7Surface::AcquireGpuRtv() const noexcept {
    std::lock_guard<std::mutex> lock(gpuMutex_);
    return ComRef<ID3D11RenderTargetView>::CopyFrom(gpuCache_.rtv);
}

ComRef<ID3D11DepthStencilView> Dx7Surface::AcquireGpuDsv() const noexcept {
    std::lock_guard<std::mutex> lock(gpuMutex_);
    return ComRef<ID3D11DepthStencilView>::CopyFrom(gpuCache_.dsv);
}

bool Dx7Surface::HasGpuResources() const {
    std::lock_guard<std::mutex> lock(gpuMutex_);
    return gpuCache_.texture != nullptr ||
           gpuCache_.srv != nullptr ||
           gpuCache_.rtv != nullptr ||
           gpuCache_.depthTexture != nullptr ||
           gpuCache_.dsv != nullptr;
}

void Dx7Surface::MarkGpuAuthoritative() noexcept {
    std::lock_guard<std::mutex> lock(gpuMutex_);
    if (gpuCache_.texture != nullptr) {
        gpuCache_.gpuAuthoritative = true;
    }
}

bool Dx7Surface::IsGpuAuthoritative() const noexcept {
    std::lock_guard<std::mutex> lock(gpuMutex_);
    return gpuCache_.gpuAuthoritative && gpuCache_.texture != nullptr;
}

void Dx7Surface::ClearGpuAuthoritative() noexcept {
    std::lock_guard<std::mutex> lock(gpuMutex_);
    gpuCache_.gpuAuthoritative = false;
}

bool Dx7Surface::ApplyGpuReadbackToCpuLocked(const std::vector<uint8_t>& rgba8, uint32_t w, uint32_t h) {
    if (w != width_ || h != height_ || rgba8.size() < static_cast<size_t>(w) * h * 4u) {
        return false;
    }

    // Strict lock order: caller holds gpuMutex_; now acquire mutex_.
    std::lock_guard<std::mutex> cpuLock(mutex_);
    if (locked_ || activeDc_ != nullptr) {
        return false;
    }

    SurfaceBufferView dstView{pixels_.data(), width_, height_, pitch_, pixelFormat_, ddpf_};
    if (!ConvertFromRgba8(rgba8.data(), w * 4u, dstView)) {
        return false;
    }

    gpuCache_.gpuAuthoritative = false;
    const uint64_t curGen = dirtyGen_.load(std::memory_order_acquire);
    if (!gpuCache_.uploadedMipGens.empty()) {
        gpuCache_.uploadedMipGens[0] = curGen;
    }
    return true;
}

bool Dx7Surface::EnsureCpuCoherentFromGpu() {
    if (!IsGpuAuthoritative()) {
        return true;
    }

    Dx7DirectDraw* owner = nullptr;
    if (registry_) {
        std::lock_guard<std::mutex> regLock(registry_->mutex);
        if (registry_->owner && registry_->owner->TryAddRef()) {
            owner = registry_->owner;
        }
    }
    if (!owner) {
        ClearGpuAuthoritative();
        return false;
    }

    const bool ok = owner->ReadbackSurfaceMip0ToCpu(this);
    owner->Release();
    return ok;
}

void Dx7Surface::SwapColorStorageLocked(Dx7Surface& a, Dx7Surface& b) noexcept {
    a.pixels_.swap(b.pixels_);
    std::swap(a.gpuCache_.deviceTag, b.gpuCache_.deviceTag);
    std::swap(a.gpuCache_.texture, b.gpuCache_.texture);
    std::swap(a.gpuCache_.srv, b.gpuCache_.srv);
    std::swap(a.gpuCache_.rtv, b.gpuCache_.rtv);
    std::swap(a.gpuCache_.width, b.gpuCache_.width);
    std::swap(a.gpuCache_.height, b.gpuCache_.height);
    std::swap(a.gpuCache_.mipCount, b.gpuCache_.mipCount);
    a.gpuCache_.uploadedMipGens.swap(b.gpuCache_.uploadedMipGens);
    std::swap(a.gpuCache_.uploadedHasRootColorKey, b.gpuCache_.uploadedHasRootColorKey);
    std::swap(a.gpuCache_.uploadedRootColorKey, b.gpuCache_.uploadedRootColorKey);
    std::swap(a.gpuCache_.gpuAuthoritative, b.gpuCache_.gpuAuthoritative);

    const uint64_t genA = a.dirtyGen_.load(std::memory_order_acquire);
    const uint64_t genB = b.dirtyGen_.load(std::memory_order_acquire);
    a.dirtyGen_.store(genB, std::memory_order_release);
    b.dirtyGen_.store(genA, std::memory_order_release);
}

void Dx7Surface::ReleaseExternalResources() {
    ReleaseGpuResources();

    Dx7Surface* zbufToRelease = nullptr;
    std::vector<Dx7Surface*> extrasToRelease;
    IDirectDrawClipper* clipperToRelease = nullptr;
    std::vector<IUnknown*> privUnksToRelease;
    HDC dcToUnregister = nullptr;

    {
        std::lock_guard<std::mutex> lock(mutex_);
        zbufToRelease = zBuffer_;
        zBuffer_ = nullptr;

        extrasToRelease.swap(extraAttached_);

        clipperToRelease = clipper_;
        clipper_ = nullptr;

        for (auto& entry : privateData_) {
            if (entry.isIUnknown && entry.unk) {
                privUnksToRelease.push_back(entry.unk);
            }
        }
        privateData_.clear();

        if (activeDc_ != nullptr) {
            dcToUnregister = activeDc_;
            if (dibOldBitmap_) {
                SelectObject(activeDc_, dibOldBitmap_);
            }
            if (dibBitmap_) {
                DeleteObject(dibBitmap_);
            }
            DeleteDC(activeDc_);
            activeDc_ = nullptr;
            dcOwnerThreadId_ = 0;
            dibBitmap_ = nullptr;
            dibOldBitmap_ = nullptr;
            dibBits_ = nullptr;
        }
    }

    if (dcToUnregister && registry_) {
        registry_->UnregisterDc(dcToUnregister, this);
    }
    if (zbufToRelease) {
        zbufToRelease->Release();
    }
    for (Dx7Surface* extra : extrasToRelease) {
        if (extra) extra->Release();
    }
    if (clipperToRelease) {
        clipperToRelease->Release();
    }
    for (IUnknown* unk : privUnksToRelease) {
        unk->Release();
    }
}

void Dx7Surface::DestroyChain(SurfaceChain* chain) {
    if (!chain) return;

    // 1. Unregister all members from registry while registry mutex is un-nested.
    for (Dx7Surface* member : chain->members) {
        if (member && member->registeredRoot_ && member->registry_) {
            member->registry_->UnregisterSurface(member);
            member->registeredRoot_ = false;
        }
    }

    // 2. Release external attachments before deleting members.
    for (Dx7Surface* member : chain->members) {
        if (member) {
            member->ReleaseExternalResources();
        }
    }

    // 3. Delete all chain members and the chain control block.
    for (Dx7Surface* member : chain->members) {
        delete member;
    }
    delete chain;
}

HRESULT Dx7Surface::Create(
    const std::shared_ptr<SurfaceRegistry>& registry,
    const DDSURFACEDESC2& desc,
    DWORD displayWidth,
    DWORD displayHeight,
    DWORD displayBpp,
    Dx7Surface** outSurface
) {
    if (!outSurface) return kDDERR_INVALIDPARAMS;
    *outSurface = nullptr;

    if (desc.dwSize != sizeof(DDSURFACEDESC2) || (desc.dwFlags & kDDSD_CAPS) == 0) {
        return kDDERR_INVALIDPARAMS;
    }

    DDSCAPS2 rootCaps = desc.ddsCaps;
    const bool isPrimary = (rootCaps.dwCaps & kDDSCAPS_PRIMARYSURFACE) != 0;
    const bool isZBuffer = (rootCaps.dwCaps & kDDSCAPS_ZBUFFER) != 0;
    const bool isFlipComplex = isPrimary &&
        (rootCaps.dwCaps & kDDSCAPS_FLIP) != 0 &&
        (rootCaps.dwCaps & kDDSCAPS_COMPLEX) != 0;
    const bool isMipComplex = !isPrimary && !isZBuffer &&
        (rootCaps.dwCaps & kDDSCAPS_MIPMAP) != 0 &&
        (rootCaps.dwCaps & kDDSCAPS_COMPLEX) != 0;

    // Resolve dimensions.
    uint32_t width = 0u;
    uint32_t height = 0u;
    if (isPrimary) {
        width = ((desc.dwFlags & kDDSD_WIDTH) != 0 && desc.dwWidth > 0u) ? desc.dwWidth : displayWidth;
        height = ((desc.dwFlags & kDDSD_HEIGHT) != 0 && desc.dwHeight > 0u) ? desc.dwHeight : displayHeight;
        if (width == 0u) width = 800u;
        if (height == 0u) height = 600u;
    } else {
        if ((desc.dwFlags & kDDSD_WIDTH) == 0 || (desc.dwFlags & kDDSD_HEIGHT) == 0 ||
            desc.dwWidth == 0u || desc.dwHeight == 0u ||
            desc.dwWidth > 16384u || desc.dwHeight > 16384u) {
            return kDDERR_INVALIDPARAMS;
        }
        width = desc.dwWidth;
        height = desc.dwHeight;
    }

    // Resolve pixel format.
    PixelFormat fmt = PixelFormat::Unknown;
    DDPIXELFORMAT ddpf{};
    if ((desc.dwFlags & kDDSD_PIXELFORMAT) != 0) {
        if (desc.ddpfPixelFormat.dwSize != sizeof(DDPIXELFORMAT)) {
            LogInvalidPixelFormat("bad ddpf.dwSize", desc);
            return kDDERR_INVALIDPIXELFORMAT;
        }
        fmt = IdentifyPixelFormat(desc.ddpfPixelFormat);
        if (fmt == PixelFormat::Unknown) {
            LogInvalidPixelFormat("unsupported pixel format", desc);
            return kDDERR_INVALIDPIXELFORMAT;
        }
        if (isZBuffer && !IsDepthFormat(fmt)) {
            LogInvalidPixelFormat("z-buffer requested non-depth format", desc);
            return kDDERR_INVALIDPIXELFORMAT;
        }
        if (!isZBuffer && IsDepthFormat(fmt)) {
            LogInvalidPixelFormat("non-z-buffer requested depth format", desc);
            return kDDERR_INVALIDPIXELFORMAT;
        }
        ddpf = desc.ddpfPixelFormat;
    } else if (isZBuffer) {
        fmt = PixelFormat::Z16;
        if ((desc.dwFlags & kDDSD_ZBUFFERBITDEPTH) != 0) {
            if (desc.dwMipMapCount == 24u) {
                fmt = PixelFormat::Z24;
            } else if (desc.dwMipMapCount == 32u) {
                fmt = PixelFormat::Z32;
            }
        }
        ddpf = MakePixelFormat(fmt);
    } else {
        fmt = (displayBpp == 16u) ? PixelFormat::R5G6B5 : PixelFormat::X8R8G8B8;
        ddpf = MakePixelFormat(fmt);
    }

    // Validate flip backbuffer count.
    uint32_t backBufferCount = 0u;
    if (isFlipComplex) {
        if ((desc.dwFlags & kDDSD_BACKBUFFERCOUNT) == 0 || desc.dwBackBufferCount == 0u || desc.dwBackBufferCount > 8u) {
            return kDDERR_INVALIDPARAMS;
        }
        backBufferCount = desc.dwBackBufferCount;
        rootCaps.dwCaps |= kDDSCAPS_FRONTBUFFER;
    }

    // Resolve mipmap chain count.
    uint32_t mipCount = 0u;
    if (isMipComplex) {
        const uint32_t maxMips = ComputeMaxMipLevels(width, height);
        if ((desc.dwFlags & kDDSD_MIPMAPCOUNT) != 0 && desc.dwMipMapCount > 0u) {
            mipCount = std::min<uint32_t>(desc.dwMipMapCount, maxMips);
        } else {
            mipCount = maxMips;
        }
    }

    auto* chain = new SurfaceChain();
    chain->totalRefs.store(1, std::memory_order_relaxed);

    auto* root = new Dx7Surface(
        registry,
        chain,
        width,
        height,
        fmt,
        ddpf,
        rootCaps,
        0u,
        mipCount,
        backBufferCount,
        registry != nullptr
    );
    root->refCount_.store(1, std::memory_order_relaxed);
    if ((desc.dwFlags & kDDSD_TEXTURESTAGE) != 0) {
        root->textureStage_ = desc.dwTextureStage;
    }
    if ((desc.dwFlags & kDDSD_CKSRCBLT) != 0) {
        root->hasSrcBltColorKey_ = true;
        root->srcBltColorKey_ = desc.ddckCKSrcBlt;
    }
    if ((desc.dwFlags & kDDSD_CKDESTBLT) != 0) {
        root->hasDestBltColorKey_ = true;
        root->destBltColorKey_ = desc.ddckCKDestBlt;
    }
    if ((desc.dwFlags & kDDSD_CKSRCOVERLAY) != 0) {
        root->hasSrcOverlayColorKey_ = true;
        root->srcOverlayColorKey_ = desc.ddckCKSrcOverlay;
    }
    if ((desc.dwFlags & kDDSD_CKDESTOVERLAY) != 0) {
        root->hasDestOverlayColorKey_ = true;
        root->destOverlayColorKey_ = desc.ddckCKDestOverlay;
    }
    chain->members.push_back(root);

    // Build implicit backbuffer flip chain if requested.
    if (backBufferCount > 0u) {
        root->flipRing_.push_back(root);
        DDSCAPS2 bbCaps = rootCaps;
        bbCaps.dwCaps &= ~(kDDSCAPS_PRIMARYSURFACE | kDDSCAPS_FRONTBUFFER | kDDSCAPS_VISIBLE);
        bbCaps.dwCaps |= kDDSCAPS_BACKBUFFER | kDDSCAPS_FLIP | kDDSCAPS_COMPLEX;

        Dx7Surface* prev = root;
        for (uint32_t i = 0; i < backBufferCount; ++i) {
            auto* bb = new Dx7Surface(
                registry,
                chain,
                width,
                height,
                fmt,
                ddpf,
                bbCaps,
                0u,
                0u,
                0u,
                false
            );
            chain->members.push_back(bb);
            root->flipRing_.push_back(bb);
            prev->backBuffer_ = bb;
            prev = bb;
        }
    }

    // Build implicit mipmap chain if requested.
    if (mipCount > 1u) {
        DDSCAPS2 subCaps = rootCaps;
        subCaps.dwCaps2 |= kDDSCAPS2_MIPMAPSUBLEVEL;

        Dx7Surface* prev = root;
        uint32_t mw = width;
        uint32_t mh = height;
        for (uint32_t level = 1u; level < mipCount; ++level) {
            mw = std::max<uint32_t>(1u, mw >> 1);
            mh = std::max<uint32_t>(1u, mh >> 1);
            auto* sub = new Dx7Surface(
                registry,
                chain,
                mw,
                mh,
                fmt,
                ddpf,
                subCaps,
                level,
                mipCount - level,
                0u,
                false
            );
            chain->members.push_back(sub);
            prev->nextMip_ = sub;
            prev = sub;
        }
    }

    if (registry) {
        registry->RegisterSurface(root);
    }

    *outSurface = root;
    return kDD_OK;
}

bool Dx7Surface::TryAddRef() noexcept {
    LONG cur = chain_->totalRefs.load(std::memory_order_acquire);
    while (cur > 0) {
        if (chain_->totalRefs.compare_exchange_weak(
                cur, cur + 1, std::memory_order_acq_rel, std::memory_order_acquire)) {
            refCount_.fetch_add(1, std::memory_order_relaxed);
            return true;
        }
    }
    return false;
}

// ---------------------------------------------------------------------------
// Internal helpers & accessors
// ---------------------------------------------------------------------------

void Dx7Surface::FillSurfaceDesc2Locked(DDSURFACEDESC2& desc, void* lockedPtr) const noexcept {
    std::memset(&desc, 0, sizeof(DDSURFACEDESC2));
    desc.dwSize = sizeof(DDSURFACEDESC2);
    desc.dwFlags = kDDSD_CAPS | kDDSD_HEIGHT | kDDSD_WIDTH | kDDSD_PITCH | kDDSD_PIXELFORMAT;
    desc.dwWidth = width_;
    desc.dwHeight = height_;
    desc.lPitch = static_cast<LONG>(pitch_);
    desc.ddpfPixelFormat = ddpf_;
    desc.ddsCaps = caps_;
    desc.dwTextureStage = textureStage_;

    if (lockedPtr != nullptr) {
        desc.lpSurface = lockedPtr;
        desc.dwFlags |= kDDSD_LPSURFACE;
    }
    if (backBufferCount_ > 0u) {
        desc.dwBackBufferCount = backBufferCount_;
        desc.dwFlags |= kDDSD_BACKBUFFERCOUNT;
    }
    if (mipCount_ > 0u) {
        desc.dwMipMapCount = mipCount_;
        desc.dwFlags |= kDDSD_MIPMAPCOUNT;
    }
    if (hasSrcBltColorKey_) {
        desc.ddckCKSrcBlt = srcBltColorKey_;
        desc.dwFlags |= kDDSD_CKSRCBLT;
    }
    if (hasDestBltColorKey_) {
        desc.ddckCKDestBlt = destBltColorKey_;
        desc.dwFlags |= kDDSD_CKDESTBLT;
    }
    if (hasSrcOverlayColorKey_) {
        desc.ddckCKSrcOverlay = srcOverlayColorKey_;
        desc.dwFlags |= kDDSD_CKSRCOVERLAY;
    }
    if (hasDestOverlayColorKey_) {
        desc.ddckCKDestOverlay = destOverlayColorKey_;
        desc.dwFlags |= kDDSD_CKDESTOVERLAY;
    }
}

bool Dx7Surface::IsImplicitChildLocked(const Dx7Surface* candidate) const noexcept {
    return candidate != nullptr && (candidate == backBuffer_ || candidate == nextMip_);
}

bool Dx7Surface::ReachableFrom(const Dx7Surface* start, const Dx7Surface* target) const {
    if (!start || !target) return false;
    if (start == target) return true;

    std::vector<const Dx7Surface*> stack;
    std::vector<const Dx7Surface*> visited;
    stack.push_back(start);

    while (!stack.empty()) {
        const Dx7Surface* cur = stack.back();
        stack.pop_back();
        if (std::find(visited.begin(), visited.end(), cur) != visited.end()) {
            continue;
        }
        visited.push_back(cur);

        std::lock_guard<std::mutex> lock(cur->mutex_);
        if (cur->zBuffer_) {
            if (cur->zBuffer_ == target) return true;
            stack.push_back(cur->zBuffer_);
        }
        for (const Dx7Surface* extra : cur->extraAttached_) {
            if (extra == target) return true;
            if (extra) stack.push_back(extra);
        }
        if (cur->backBuffer_) {
            if (cur->backBuffer_ == target) return true;
            stack.push_back(cur->backBuffer_);
        }
        if (cur->nextMip_) {
            if (cur->nextMip_ == target) return true;
            stack.push_back(cur->nextMip_);
        }
    }
    return false;
}

bool Dx7Surface::HasSrcBltColorKey() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return hasSrcBltColorKey_;
}

DDCOLORKEY Dx7Surface::GetSrcBltColorKey() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return srcBltColorKey_;
}

Dx7Surface* Dx7Surface::AcquireAttachedZBuffer() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!zBuffer_) return nullptr;
    zBuffer_->AddRef();
    return zBuffer_;
}

IDirectDrawClipper* Dx7Surface::AcquireClipper() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!clipper_) return nullptr;
    clipper_->AddRef();
    return clipper_;
}

bool Dx7Surface::CopyPixelsAsRgba8(
    std::vector<uint8_t>& outRgba8,
    uint32_t& outWidth,
    uint32_t& outHeight,
    uint64_t& outDirtyGen
) const {
    return CopyPixelsAsRgba8WithFallbackColorKey(outRgba8, outWidth, outHeight, outDirtyGen, nullptr);
}

bool Dx7Surface::CopyPixelsAsRgba8WithFallbackColorKey(
    std::vector<uint8_t>& outRgba8,
    uint32_t& outWidth,
    uint32_t& outHeight,
    uint64_t& outDirtyGen,
    const DDCOLORKEY* fallbackSrcColorKey
) const {
    const DWORD tid = GetCurrentThreadId();
    std::unique_lock<std::mutex> lock(mutex_);
    lockCv_.wait(lock, [this, tid]() {
        return !(locked_ && lockOwnerThreadId_ != tid) &&
               !(activeDc_ != nullptr && dcOwnerThreadId_ != tid);
    });

    outWidth = width_;
    outHeight = height_;
    outDirtyGen = dirtyGen_.load(std::memory_order_acquire);
    outRgba8.resize(static_cast<size_t>(width_) * height_ * 4u);

    ConstSurfaceBufferView srcView{};
    srcView.data = pixels_.data();
    srcView.width = width_;
    srcView.height = height_;
    srcView.pitch = pitch_;
    srcView.format = pixelFormat_;
    srcView.ddpf = ddpf_;

    const DDCOLORKEY* ck = hasSrcBltColorKey_ ? &srcBltColorKey_ : fallbackSrcColorKey;
    return ConvertToRgba8(srcView, outRgba8.data(), width_ * 4u, ck);
}

// ---------------------------------------------------------------------------
// IUnknown
// ---------------------------------------------------------------------------

HRESULT STDMETHODCALLTYPE Dx7Surface::QueryInterface(REFIID riid, void** ppvObject) {
    if (!ppvObject) return E_POINTER;
    *ppvObject = nullptr;

    // Canonical IUnknown + DX6/DX7 surfaces (0x7C DDSURFACEDESC2*, 0x10 DDSCAPS2*, Unlock(LPRECT)).
    if (GuidEquals(riid, kIID_IUnknown) ||
        GuidEquals(riid, kIID_IDirectDrawSurface4) ||
        GuidEquals(riid, kIID_IDirectDrawSurface7)) {
        *ppvObject = static_cast<IDirectDrawSurface7*>(this);
        AddRef();
        return kDD_OK;
    }

    // Legacy DX1/DX2/DX3 surfaces (0x6C DDSURFACEDESC*, 0x04 DDSCAPS*, Unlock(LPVOID)).
    if (GuidEquals(riid, kIID_IDirectDrawSurface) ||
        GuidEquals(riid, kIID_IDirectDrawSurface2) ||
        GuidEquals(riid, kIID_IDirectDrawSurface3)) {
        *ppvObject = static_cast<IDirectDrawSurface*>(&legacy_);
        AddRef();
        return kDD_OK;
    }

    return kDDERR_NOINTERFACE;
}

ULONG STDMETHODCALLTYPE Dx7Surface::AddRef() {
    chain_->totalRefs.fetch_add(1, std::memory_order_relaxed);
    return static_cast<ULONG>(refCount_.fetch_add(1, std::memory_order_relaxed) + 1);
}

ULONG STDMETHODCALLTYPE Dx7Surface::Release() {
    SurfaceChain* chain = chain_;
    const LONG localRem = refCount_.fetch_sub(1, std::memory_order_acq_rel) - 1;
    const LONG totalRem = chain->totalRefs.fetch_sub(1, std::memory_order_acq_rel) - 1;
    if (totalRem == 0) {
        DestroyChain(chain);
    }
    return static_cast<ULONG>(localRem > 0 ? localRem : 0);
}

// ---------------------------------------------------------------------------
// IDirectDrawSurface7 methods
// ---------------------------------------------------------------------------

HRESULT STDMETHODCALLTYPE Dx7Surface::AddAttachedSurface(IDirectDrawSurface7* lpDDSAttachedSurface) {
    if (!lpDDSAttachedSurface) return kDDERR_INVALIDPARAMS;
    Dx7Surface* attached = FromInterface(lpDDSAttachedSurface);
    if (!attached) return kDDERR_INVALIDPARAMS;
    if (attached == this || attached->chain_ == chain_) {
        return kDDERR_CANNOTATTACHSURFACE;
    }

    // Prevent circular attachment graphs before acquiring this->mutex_.
    if (ReachableFrom(attached, this)) {
        return kDDERR_CANNOTATTACHSURFACE;
    }

    const bool isZ = (attached->caps_.dwCaps & kDDSCAPS_ZBUFFER) != 0;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (isZ) {
            if (zBuffer_ != nullptr) {
                return kDDERR_SURFACEALREADYATTACHED;
            }
            zBuffer_ = attached;
        } else {
            if (std::find(extraAttached_.begin(), extraAttached_.end(), attached) != extraAttached_.end()) {
                return kDDERR_SURFACEALREADYATTACHED;
            }
            extraAttached_.push_back(attached);
        }
    }

    attached->AddRef();
    return kDD_OK;
}

HRESULT STDMETHODCALLTYPE Dx7Surface::AddOverlayDirtyRect(LPRECT) {
    return kDDERR_UNSUPPORTED;
}

HRESULT STDMETHODCALLTYPE Dx7Surface::Blt(
    LPRECT lpDestRect,
    IDirectDrawSurface7* lpDDSrcSurface,
    LPRECT lpSrcRect,
    DWORD dwFlags,
    DDBLTFX* lpDDBltFx
) {
    const bool isColorFill = (dwFlags & kDDBLT_COLORFILL) != 0;
    const bool isDepthFill = (dwFlags & kDDBLT_DEPTHFILL) != 0;
    const bool waitFlag = (dwFlags & (kDDBLT_WAIT | kDDBLT_ASYNC)) != 0 || (dwFlags & kDDBLT_DONOTWAIT) == 0;
    const DWORD tid = GetCurrentThreadId();

    // Validate destination rect.
    RECT dstRect = lpDestRect ? *lpDestRect : RECT{0, 0, static_cast<LONG>(width_), static_cast<LONG>(height_)};
    if (dstRect.left >= dstRect.right || dstRect.top >= dstRect.bottom) {
        return kDDERR_INVALIDRECT;
    }

    const bool isPrimary = (caps_.dwCaps & kDDSCAPS_PRIMARYSURFACE) != 0;
    const bool hasRawDst = (lpDestRect != nullptr);
    const RECT rawDst = hasRawDst ? *lpDestRect : RECT{};

    if (isColorFill || isDepthFill) {
        if (!lpDDBltFx) return kDDERR_INVALIDPARAMS;
        bool cpuClipValid = true;
        if (isPrimary) {
            cpuClipValid = ClipPrimaryBltRects(dstRect, nullptr, width_, height_);
        } else if (!ValidateSurfaceRect(dstRect, width_, height_)) {
            return kDDERR_INVALIDRECT;
        }

        const uint32_t fillVal = isDepthFill ? lpDDBltFx->dwFillDepth : lpDDBltFx->dwFillColor;

        if (cpuClipValid) {
            const bool isFullDstRect =
                !isDepthFill &&
                dstRect.left == 0 && dstRect.top == 0 &&
                static_cast<uint32_t>(dstRect.right) == width_ &&
                static_cast<uint32_t>(dstRect.bottom) == height_;

            if (!isDepthFill && !isFullDstRect) {
                if (!EnsureCpuCoherentFromGpu()) {
                    return surfaceLost_.load(std::memory_order_acquire) ? kDDERR_SURFACELOST : kDDERR_SURFACEBUSY;
                }
            }

            while (true) {
                // Strict lock order: gpuMutex_ before mutex_ (release gpuMutex_ before waiting on lockCv_
                // and release both locks before calling EnsureCpuCoherentFromGpu).
                std::unique_lock<std::mutex> gpuLock(gpuMutex_);
                std::unique_lock<std::mutex> lock(mutex_);
                if (locked_ || activeDc_ != nullptr) {
                    if (!waitFlag || lockOwnerThreadId_ == tid || activeDc_ != nullptr) {
                        return kDDERR_SURFACEBUSY;
                    }
                    gpuLock.unlock();
                    lockCv_.wait(lock, [this]() { return !locked_ && activeDc_ == nullptr; });
                    continue;
                }

                if (!isDepthFill && !isFullDstRect && gpuCache_.gpuAuthoritative && gpuCache_.texture != nullptr) {
                    lock.unlock();
                    gpuLock.unlock();
                    if (!EnsureCpuCoherentFromGpu()) {
                        return surfaceLost_.load(std::memory_order_acquire) ? kDDERR_SURFACELOST : kDDERR_SURFACEBUSY;
                    }
                    continue;
                }

                SurfaceBufferView dstView{pixels_.data(), width_, height_, pitch_, pixelFormat_, ddpf_};
                if (!SoftwareColorFill(dstView, dstRect, fillVal)) {
                    return kDDERR_INVALIDPARAMS;
                }
                if (!isDepthFill) {
                    gpuCache_.gpuAuthoritative = false;
                }
                dirtyGen_.fetch_add(1, std::memory_order_release);
                break;
            }
        }

        if (isPrimary && !isDepthFill && cpuClipValid && registry_) {
            Dx7DirectDraw* owner = nullptr;
            {
                std::lock_guard<std::mutex> regLock(registry_->mutex);
                if (registry_->owner && registry_->owner->TryAddRef()) {
                    owner = registry_->owner;
                }
            }
            if (owner) {
                const HRESULT presentHr = owner->PresentFromPrimaryBlt(
                    this,
                    this,
                    hasRawDst ? &rawDst : nullptr,
                    &dstRect
                );
                owner->Release();
                if (FAILED(presentHr)) {
                    return presentHr;
                }
            }
        }
        return kDD_OK;
    }

    if (!lpDDSrcSurface) return kDDERR_INVALIDPARAMS;
    Dx7Surface* src = FromInterface(lpDDSrcSurface);
    if (!src) return kDDERR_INVALIDPARAMS;

    RECT srcRect = lpSrcRect ? *lpSrcRect : RECT{0, 0, static_cast<LONG>(src->width_), static_cast<LONG>(src->height_)};
    if (!ValidateSurfaceRect(srcRect, src->width_, src->height_)) {
        return kDDERR_INVALIDRECT;
    }
    const RECT rawSrc = srcRect;

    bool cpuClipValid = true;
    if (isPrimary) {
        cpuClipValid = ClipPrimaryBltRects(dstRect, &srcRect, width_, height_);
    } else if (!ValidateSurfaceRect(dstRect, width_, height_)) {
        return kDDERR_INVALIDRECT;
    }

    SoftwareBltParams bltParams{};
    bltParams.dstRect = dstRect;
    bltParams.srcRect = srcRect;
    if ((dwFlags & kDDBLT_DDFX) != 0 && lpDDBltFx != nullptr) {
        bltParams.mirrorLeftRight = (lpDDBltFx->dwDDFX & kDDBLTFX_MIRRORLEFTRIGHT) != 0;
        bltParams.mirrorUpDown = (lpDDBltFx->dwDDFX & kDDBLTFX_MIRRORUPDOWN) != 0;
    }

    const bool keySrcOverride = (dwFlags & kDDBLT_KEYSRCOVERRIDE) != 0;
    const bool keySrc = (dwFlags & kDDBLT_KEYSRC) != 0;
    if (keySrcOverride) {
        if (!lpDDBltFx) return kDDERR_INVALIDPARAMS;
        bltParams.useSrcColorKey = true;
        bltParams.srcColorKey = lpDDBltFx->ddckSrcColorkey;
    }

    const bool directSrcPresent =
        isPrimary &&
        !bltParams.useSrcColorKey &&
        !(keySrc && src->HasSrcBltColorKey()) &&
        !bltParams.mirrorLeftRight &&
        !bltParams.mirrorUpDown;
    const bool skipCpuPrimaryBlt = directSrcPresent && src->IsGpuAuthoritative();

    if (cpuClipValid && !skipCpuPrimaryBlt) {
        const bool isFullOpaqueOverwrite =
            !bltParams.useSrcColorKey &&
            dstRect.left == 0 && dstRect.top == 0 &&
            static_cast<uint32_t>(dstRect.right) == width_ &&
            static_cast<uint32_t>(dstRect.bottom) == height_;

        // Coherent GPU -> CPU readback outside all surface mutexes before CPU pixel access.
        if (!src->EnsureCpuCoherentFromGpu()) {
            return src->surfaceLost_.load(std::memory_order_acquire) ? kDDERR_SURFACELOST : kDDERR_SURFACEBUSY;
        }
        if (this != src && !isFullOpaqueOverwrite) {
            if (!EnsureCpuCoherentFromGpu()) {
                return surfaceLost_.load(std::memory_order_acquire) ? kDDERR_SURFACELOST : kDDERR_SURFACEBUSY;
            }
        }

        const uint32_t srcRectW = static_cast<uint32_t>(srcRect.right - srcRect.left);
        const uint32_t srcRectH = static_cast<uint32_t>(srcRect.bottom - srcRect.top);
        const uint32_t srcBpp = PixelFormatBytesPerPixel(src->pixelFormat_);
        const uint32_t snapPitch = ComputeAlignedPitch(srcRectW, src->pixelFormat_);
        std::vector<uint8_t> srcSnapshot(static_cast<size_t>(snapPitch) * srcRectH);

        // Step 1: Snapshot source rect under src->mutex_ only (never nest two surface mutexes).
        {
            std::unique_lock<std::mutex> srcLock(src->mutex_);
            if (src->locked_ || src->activeDc_ != nullptr) {
                if (!waitFlag || src->lockOwnerThreadId_ == tid || src->activeDc_ != nullptr) {
                    return kDDERR_SURFACEBUSY;
                }
                src->lockCv_.wait(srcLock, [src]() { return !src->locked_ && src->activeDc_ == nullptr; });
            }

            if (keySrc && !keySrcOverride && src->hasSrcBltColorKey_) {
                bltParams.useSrcColorKey = true;
                bltParams.srcColorKey = src->srcBltColorKey_;
            }

            const size_t rowCopyBytes = static_cast<size_t>(srcRectW) * srcBpp;
            for (uint32_t y = 0; y < srcRectH; ++y) {
                const uint8_t* sRow = src->pixels_.data() +
                                      static_cast<size_t>(srcRect.top + static_cast<LONG>(y)) * src->pitch_ +
                                      static_cast<size_t>(srcRect.left) * srcBpp;
                uint8_t* dRow = srcSnapshot.data() + static_cast<size_t>(y) * snapPitch;
                std::memcpy(dRow, sRow, rowCopyBytes);
            }
        }

        // If src colorkey was discovered under src->mutex_ and dst wasn't readback yet, ensure dst coherence.
        if (this != src && bltParams.useSrcColorKey && isFullOpaqueOverwrite) {
            if (!EnsureCpuCoherentFromGpu()) {
                return surfaceLost_.load(std::memory_order_acquire) ? kDDERR_SURFACELOST : kDDERR_SURFACEBUSY;
            }
        }

        bltParams.srcRect = RECT{0, 0, static_cast<LONG>(srcRectW), static_cast<LONG>(srcRectH)};
        const bool sameSize = (static_cast<uint32_t>(dstRect.right - dstRect.left) == srcRectW) &&
                              (static_cast<uint32_t>(dstRect.bottom - dstRect.top) == srcRectH);
        if (!sameSize && !bltParams.useSrcColorKey && !IsDepthFormat(src->pixelFormat_) && !IsDepthFormat(pixelFormat_)) {
            bltParams.filter = BltFilter::Bilinear;
        } else {
            bltParams.filter = BltFilter::Nearest;
        }

        ConstSurfaceBufferView srcView{
            srcSnapshot.data(),
            srcRectW,
            srcRectH,
            snapPitch,
            src->pixelFormat_,
            src->ddpf_,
        };

        // Step 2: Blit snapshot into destination under gpuMutex_ -> mutex_ (strict lock ordering).
        const bool dstNeedsReadback = (this != src) && (!isFullOpaqueOverwrite || bltParams.useSrcColorKey);
        while (true) {
            std::unique_lock<std::mutex> dstGpuLock(gpuMutex_);
            std::unique_lock<std::mutex> dstLock(mutex_);
            if (locked_ || activeDc_ != nullptr) {
                if (!waitFlag || lockOwnerThreadId_ == tid || activeDc_ != nullptr) {
                    return kDDERR_SURFACEBUSY;
                }
                dstGpuLock.unlock();
                lockCv_.wait(dstLock, [this]() { return !locked_ && activeDc_ == nullptr; });
                continue;
            }

            if (dstNeedsReadback && gpuCache_.gpuAuthoritative && gpuCache_.texture != nullptr) {
                dstLock.unlock();
                dstGpuLock.unlock();
                if (!EnsureCpuCoherentFromGpu()) {
                    return surfaceLost_.load(std::memory_order_acquire) ? kDDERR_SURFACELOST : kDDERR_SURFACEBUSY;
                }
                continue;
            }

            SurfaceBufferView dstView{pixels_.data(), width_, height_, pitch_, pixelFormat_, ddpf_};
            if (!SoftwareBlt(dstView, srcView, bltParams)) {
                return kDDERR_GENERIC;
            }
            gpuCache_.gpuAuthoritative = false;
            dirtyGen_.fetch_add(1, std::memory_order_release);
            break;
        }
    }

    // Step 3: Windowed/borderless primary Blt presentation (soa.exe 0x624CF2).
    // Performed outside all surface mutexes; translates screen-space rawDst via ScreenToClient
    // and presents src directly into the swapchain client viewport without desktop stretching.
    if (isPrimary && registry_) {
        Dx7DirectDraw* owner = nullptr;
        {
            std::lock_guard<std::mutex> regLock(registry_->mutex);
            if (registry_->owner && registry_->owner->TryAddRef()) {
                owner = registry_->owner;
            }
        }
        if (owner) {
            HRESULT presentHr = kDD_OK;
            if (directSrcPresent) {
                presentHr = owner->PresentFromPrimaryBlt(
                    this,
                    src,
                    hasRawDst ? &rawDst : nullptr,
                    &rawSrc
                );
            } else if (cpuClipValid) {
                presentHr = owner->PresentFromPrimaryBlt(
                    this,
                    this,
                    hasRawDst ? &rawDst : nullptr,
                    &dstRect
                );
            }
            owner->Release();
            if (FAILED(presentHr)) {
                return presentHr;
            }
        }
    }

    return kDD_OK;
}

HRESULT STDMETHODCALLTYPE Dx7Surface::BltBatch(DDBLTBATCH* lpDDBltBatch, DWORD dwCount, DWORD) {
    if (!lpDDBltBatch && dwCount > 0) return kDDERR_INVALIDPARAMS;
    for (DWORD i = 0; i < dwCount; ++i) {
        const auto& b = lpDDBltBatch[i];
        const HRESULT hr = Blt(
            b.lprDest,
            static_cast<IDirectDrawSurface7*>(b.lpDDSSrc),
            b.lprSrc,
            b.dwFlags,
            b.lpDDBltFx
        );
        if (FAILED(hr)) return hr;
    }
    return kDD_OK;
}

HRESULT STDMETHODCALLTYPE Dx7Surface::BltFast(
    DWORD dwX,
    DWORD dwY,
    IDirectDrawSurface7* lpDDSrcSurface,
    LPRECT lpSrcRect,
    DWORD dwTrans
) {
    if (!lpDDSrcSurface) return kDDERR_INVALIDPARAMS;
    Dx7Surface* src = FromInterface(lpDDSrcSurface);
    if (!src) return kDDERR_INVALIDPARAMS;

    RECT srcRect = lpSrcRect ? *lpSrcRect : RECT{0, 0, static_cast<LONG>(src->width_), static_cast<LONG>(src->height_)};
    if (!ValidateSurfaceRect(srcRect, src->width_, src->height_)) {
        return kDDERR_INVALIDRECT;
    }

    RECT dstRect{
        static_cast<LONG>(dwX),
        static_cast<LONG>(dwY),
        static_cast<LONG>(dwX) + (srcRect.right - srcRect.left),
        static_cast<LONG>(dwY) + (srcRect.bottom - srcRect.top),
    };

    DWORD bltFlags = 0u;
    if ((dwTrans & kDDBLTFAST_SRCCOLORKEY) != 0) bltFlags |= kDDBLT_KEYSRC;
    if ((dwTrans & kDDBLTFAST_WAIT) != 0) bltFlags |= kDDBLT_WAIT;
    if ((dwTrans & kDDBLTFAST_DONOTWAIT) != 0) bltFlags |= kDDBLT_DONOTWAIT;

    return Blt(&dstRect, lpDDSrcSurface, &srcRect, bltFlags, nullptr);
}

HRESULT STDMETHODCALLTYPE Dx7Surface::DeleteAttachedSurface(DWORD, IDirectDrawSurface7* lpDDSAttachedSurface) {
    std::vector<Dx7Surface*> toRelease;

    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (lpDDSAttachedSurface == nullptr) {
            if (zBuffer_) {
                toRelease.push_back(zBuffer_);
                zBuffer_ = nullptr;
            }
            for (Dx7Surface* extra : extraAttached_) {
                if (extra) toRelease.push_back(extra);
            }
            extraAttached_.clear();
        } else {
            Dx7Surface* target = FromInterface(lpDDSAttachedSurface);
            if (!target) return kDDERR_INVALIDPARAMS;
            if (IsImplicitChildLocked(target)) {
                return kDDERR_CANNOTDETACHSURFACE;
            }
            if (target == zBuffer_) {
                toRelease.push_back(zBuffer_);
                zBuffer_ = nullptr;
            } else {
                auto it = std::find(extraAttached_.begin(), extraAttached_.end(), target);
                if (it == extraAttached_.end()) {
                    return kDDERR_SURFACENOTATTACHED;
                }
                toRelease.push_back(*it);
                extraAttached_.erase(it);
            }
        }
    }

    for (Dx7Surface* s : toRelease) {
        s->Release();
    }
    return kDD_OK;
}

HRESULT STDMETHODCALLTYPE Dx7Surface::EnumAttachedSurfaces(
    LPVOID lpContext,
    LPDDENUMSURFACESCALLBACK7 lpEnumSurfacesCallback
) {
    if (!lpEnumSurfacesCallback) return kDDERR_INVALIDPARAMS;

    std::vector<Dx7Surface*> attached;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (backBuffer_) attached.push_back(backBuffer_);
        if (nextMip_) attached.push_back(nextMip_);
        if (zBuffer_) attached.push_back(zBuffer_);
        for (Dx7Surface* extra : extraAttached_) {
            if (extra) attached.push_back(extra);
        }
        for (Dx7Surface* s : attached) {
            s->AddRef();
        }
    }

    for (size_t i = 0; i < attached.size(); ++i) {
        Dx7Surface* s = attached[i];
        DDSURFACEDESC2 desc{};
        desc.dwSize = sizeof(desc);
        s->GetSurfaceDesc(&desc);
        const HRESULT ret = lpEnumSurfacesCallback(s, &desc, lpContext);
        if (ret == static_cast<HRESULT>(kDDENUMRET_CANCEL)) {
            for (size_t j = i + 1; j < attached.size(); ++j) {
                attached[j]->Release();
            }
            break;
        }
    }
    return kDD_OK;
}

HRESULT STDMETHODCALLTYPE Dx7Surface::EnumOverlayZOrders(DWORD, LPVOID, LPDDENUMSURFACESCALLBACK7) {
    return kDDERR_UNSUPPORTED;
}

HRESULT STDMETHODCALLTYPE Dx7Surface::Flip(IDirectDrawSurface7* lpDDSurfaceTargetOverride, DWORD) {
    if (flipRing_.size() < 2u) {
        return kDDERR_NOTFLIPPABLE;
    }

    Dx7Surface* target = backBuffer_;
    if (lpDDSurfaceTargetOverride != nullptr) {
        Dx7Surface* overrideSurf = FromInterface(lpDDSurfaceTargetOverride);
        if (!overrideSurf || overrideSurf == this ||
            std::find(flipRing_.begin(), flipRing_.end(), overrideSurf) == flipRing_.end()) {
            return kDDERR_INVALIDPARAMS;
        }
        target = overrideSurf;
    }

    Dx7DirectDraw* owner = nullptr;
    if (registry_) {
        std::lock_guard<std::mutex> regLock(registry_->mutex);
        if (registry_->owner && registry_->owner->TryAddRef()) {
            owner = registry_->owner;
        }
    }
    struct OwnerGuard {
        Dx7DirectDraw* ptr;
        ~OwnerGuard() { if (ptr) ptr->Release(); }
    } ownerGuard{owner};

    if (owner && owner->TestCooperativeLevel() == kDDERR_SURFACELOST) {
        return kDDERR_SURFACELOST;
    }

    {
        // Strict lock order: acquire gpuMutex_ across sorted flipRing_ members BEFORE mutex_.
        std::vector<Dx7Surface*> ordered = flipRing_;
        std::sort(ordered.begin(), ordered.end());
        ordered.erase(std::unique(ordered.begin(), ordered.end()), ordered.end());

        std::vector<std::unique_lock<std::mutex>> gpuLocks;
        gpuLocks.reserve(ordered.size());
        for (Dx7Surface* s : ordered) {
            gpuLocks.emplace_back(s->gpuMutex_);
        }

        std::vector<std::unique_lock<std::mutex>> locks;
        locks.reserve(ordered.size());
        for (Dx7Surface* s : ordered) {
            locks.emplace_back(s->mutex_);
            if (s->locked_ || s->activeDc_ != nullptr) {
                return kDDERR_SURFACEBUSY;
            }
        }

        if (lpDDSurfaceTargetOverride != nullptr || flipRing_.size() == 2u) {
            SwapColorStorageLocked(*this, *target);
        } else {
            // Rotate ring: front <- back0 <- back1 <- ... <- front.
            for (size_t i = 0; i + 1 < flipRing_.size(); ++i) {
                SwapColorStorageLocked(*flipRing_[i], *flipRing_[i + 1]);
            }
        }
    }

    // Present the newly flipped front surface on the D3D11 swapchain (soa.exe 0x624CC8).
    // Executed outside all surface mutexes; VSync is driven by Dx7Config rather than DDFLIP_NOVSYNC.
    if (owner) {
        const HRESULT presentHr = owner->PresentFromFlip(this);
        if (FAILED(presentHr)) {
            return presentHr;
        }
    }

    return kDD_OK;
}

HRESULT STDMETHODCALLTYPE Dx7Surface::GetAttachedSurface(
    DDSCAPS2* lpDDSCaps,
    IDirectDrawSurface7** lplpDDAttachedSurface
) {
    if (!lpDDSCaps || !lplpDDAttachedSurface) return kDDERR_INVALIDPARAMS;
    *lplpDDAttachedSurface = nullptr;

    Dx7Surface* found = nullptr;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (backBuffer_ && CapsMatch(backBuffer_->caps_, *lpDDSCaps)) {
            found = backBuffer_;
        } else if (nextMip_ && CapsMatch(nextMip_->caps_, *lpDDSCaps)) {
            found = nextMip_;
        } else if (zBuffer_ && CapsMatch(zBuffer_->caps_, *lpDDSCaps)) {
            found = zBuffer_;
        } else {
            for (Dx7Surface* extra : extraAttached_) {
                if (extra && CapsMatch(extra->caps_, *lpDDSCaps)) {
                    found = extra;
                    break;
                }
            }
        }
        if (found) {
            found->AddRef();
        }
    }

    if (!found) {
        return kDDERR_NOTFOUND;
    }
    *lplpDDAttachedSurface = found;
    return kDD_OK;
}

HRESULT STDMETHODCALLTYPE Dx7Surface::GetBltStatus(DWORD) {
    return kDD_OK;
}

HRESULT STDMETHODCALLTYPE Dx7Surface::GetCaps(DDSCAPS2* lpDDSCaps) {
    if (!lpDDSCaps) return kDDERR_INVALIDPARAMS;
    *lpDDSCaps = caps_;
    return kDD_OK;
}

HRESULT STDMETHODCALLTYPE Dx7Surface::GetClipper(IDirectDrawClipper** lplpDDClipper) {
    if (!lplpDDClipper) return kDDERR_INVALIDPARAMS;
    *lplpDDClipper = nullptr;
    std::lock_guard<std::mutex> lock(mutex_);
    if (!clipper_) {
        return kDDERR_NOCLIPPERATTACHED;
    }
    clipper_->AddRef();
    *lplpDDClipper = clipper_;
    return kDD_OK;
}

HRESULT STDMETHODCALLTYPE Dx7Surface::GetColorKey(DWORD dwFlags, DDCOLORKEY* lpDDColorKey) {
    if (!lpDDColorKey) return kDDERR_INVALIDPARAMS;
    std::lock_guard<std::mutex> lock(mutex_);
    if ((dwFlags & kDDCKEY_SRCBLT) != 0) {
        if (!hasSrcBltColorKey_) return kDDERR_NOCOLORKEY;
        *lpDDColorKey = srcBltColorKey_;
        return kDD_OK;
    }
    if ((dwFlags & kDDCKEY_DESTBLT) != 0) {
        if (!hasDestBltColorKey_) return kDDERR_NOCOLORKEY;
        *lpDDColorKey = destBltColorKey_;
        return kDD_OK;
    }
    if ((dwFlags & kDDCKEY_SRCOVERLAY) != 0) {
        if (!hasSrcOverlayColorKey_) return kDDERR_NOCOLORKEY;
        *lpDDColorKey = srcOverlayColorKey_;
        return kDD_OK;
    }
    if ((dwFlags & kDDCKEY_DESTOVERLAY) != 0) {
        if (!hasDestOverlayColorKey_) return kDDERR_NOCOLORKEY;
        *lpDDColorKey = destOverlayColorKey_;
        return kDD_OK;
    }
    return kDDERR_INVALIDPARAMS;
}

HRESULT STDMETHODCALLTYPE Dx7Surface::GetDC(HDC* lphDC) {
    if (!lphDC) return kDDERR_INVALIDPARAMS;
    *lphDC = nullptr;
    if (IsDepthFormat(pixelFormat_)) {
        return kDDERR_UNSUPPORTED;
    }

    // Read back GPU mip 0 into CPU pixels before populating the GDI DIB section
    // (strictly outside gpuMutex_ and mutex_).
    if (!EnsureCpuCoherentFromGpu()) {
        return surfaceLost_.load(std::memory_order_acquire) ? kDDERR_SURFACELOST : kDDERR_SURFACEBUSY;
    }

    HDC createdDc = nullptr;
    while (true) {
        std::unique_lock<std::mutex> gpuLock(gpuMutex_);
        std::unique_lock<std::mutex> lock(mutex_);
        if (activeDc_ != nullptr) {
            return kDDERR_DCALREADYCREATED;
        }
        if (locked_) {
            return kDDERR_SURFACEBUSY;
        }
        if (gpuCache_.gpuAuthoritative && gpuCache_.texture != nullptr) {
            lock.unlock();
            gpuLock.unlock();
            if (!EnsureCpuCoherentFromGpu()) {
                return surfaceLost_.load(std::memory_order_acquire) ? kDDERR_SURFACELOST : kDDERR_SURFACEBUSY;
            }
            continue;
        }

        HDC memDc = CreateCompatibleDC(nullptr);
        if (!memDc) {
            return kDDERR_GENERIC;
        }

        BITMAPINFO bmi{};
        bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bmi.bmiHeader.biWidth = static_cast<LONG>(width_);
        bmi.bmiHeader.biHeight = -static_cast<LONG>(height_); // top-down DIB
        bmi.bmiHeader.biPlanes = 1;
        bmi.bmiHeader.biBitCount = 32;
        bmi.bmiHeader.biCompression = BI_RGB;

        void* dibBits = nullptr;
        HBITMAP hBmp = CreateDIBSection(memDc, &bmi, DIB_RGB_COLORS, &dibBits, nullptr, 0);
        if (!hBmp || !dibBits) {
            if (hBmp) DeleteObject(hBmp);
            DeleteDC(memDc);
            return kDDERR_OUTOFMEMORY;
        }

        HGDIOBJ oldBmp = SelectObject(memDc, hBmp);

        // Sync current CPU pixels -> 32-bit X8R8G8B8 DIB section.
        ConstSurfaceBufferView srcView{pixels_.data(), width_, height_, pitch_, pixelFormat_, ddpf_};
        SurfaceBufferView dibView{
            dibBits,
            width_,
            height_,
            width_ * 4u,
            PixelFormat::X8R8G8B8,
            MakePixelFormat(PixelFormat::X8R8G8B8),
        };
        SoftwareBltParams params{};
        params.dstRect = RECT{0, 0, static_cast<LONG>(width_), static_cast<LONG>(height_)};
        params.srcRect = params.dstRect;
        SoftwareBlt(dibView, srcView, params);

        activeDc_ = memDc;
        dcOwnerThreadId_ = GetCurrentThreadId();
        dibBitmap_ = hBmp;
        dibOldBitmap_ = oldBmp;
        dibBits_ = dibBits;
        createdDc = memDc;
        break;
    }

    // Register DC outside this->mutex_ so registry mutex is never nested with surface mutex.
    if (registry_) {
        registry_->RegisterDc(createdDc, this);
    }

    *lphDC = createdDc;
    return kDD_OK;
}

HRESULT STDMETHODCALLTYPE Dx7Surface::GetFlipStatus(DWORD) {
    return kDD_OK;
}

HRESULT STDMETHODCALLTYPE Dx7Surface::GetOverlayPosition(LPLONG, LPLONG) {
    return kDDERR_UNSUPPORTED;
}

HRESULT STDMETHODCALLTYPE Dx7Surface::GetPalette(IDirectDrawPalette** lplpDDPalette) {
    if (lplpDDPalette) *lplpDDPalette = nullptr;
    return kDDERR_UNSUPPORTED;
}

HRESULT STDMETHODCALLTYPE Dx7Surface::GetPixelFormat(DDPIXELFORMAT* lpDDPixelFormat) {
    if (!lpDDPixelFormat || lpDDPixelFormat->dwSize != sizeof(DDPIXELFORMAT)) {
        return kDDERR_INVALIDPARAMS;
    }
    *lpDDPixelFormat = ddpf_;
    return kDD_OK;
}

HRESULT STDMETHODCALLTYPE Dx7Surface::GetSurfaceDesc(DDSURFACEDESC2* lpDDSurfaceDesc2) {
    if (!lpDDSurfaceDesc2 || lpDDSurfaceDesc2->dwSize != sizeof(DDSURFACEDESC2)) {
        return kDDERR_INVALIDPARAMS;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    FillSurfaceDesc2Locked(*lpDDSurfaceDesc2, nullptr);
    return kDD_OK;
}

HRESULT STDMETHODCALLTYPE Dx7Surface::Initialize(IDirectDraw*, DDSURFACEDESC2*) {
    return kDD_OK;
}

HRESULT STDMETHODCALLTYPE Dx7Surface::IsLost() {
    return surfaceLost_.load(std::memory_order_acquire) ? kDDERR_SURFACELOST : kDD_OK;
}

HRESULT STDMETHODCALLTYPE Dx7Surface::Lock(
    LPRECT lpDestRect,
    DDSURFACEDESC2* lpDDSurfaceDesc2,
    DWORD dwFlags,
    HANDLE hEvent
) {
    if (!lpDDSurfaceDesc2 || lpDDSurfaceDesc2->dwSize != sizeof(DDSURFACEDESC2) || hEvent != nullptr) {
        return kDDERR_INVALIDPARAMS;
    }

    RECT rect = lpDestRect ? *lpDestRect : RECT{0, 0, static_cast<LONG>(width_), static_cast<LONG>(height_)};
    if (!ValidateSurfaceRect(rect, width_, height_)) {
        return kDDERR_INVALIDRECT;
    }

    const bool waitFlag = (dwFlags & kDDLOCK_WAIT) != 0;
    const DWORD tid = GetCurrentThreadId();
    const bool isFullRect =
        rect.left == 0 && rect.top == 0 &&
        static_cast<uint32_t>(rect.right) == width_ &&
        static_cast<uint32_t>(rect.bottom) == height_;
    const bool isFullDiscardWrite =
        isFullRect &&
        ((dwFlags & kDDLOCK_WRITEONLY) != 0u) &&
        ((dwFlags & kDDLOCK_DISCARDCONTENTS) != 0u) &&
        ((dwFlags & kDDLOCK_READONLY) == 0u);

    if (!isFullDiscardWrite) {
        if (!EnsureCpuCoherentFromGpu()) {
            return surfaceLost_.load(std::memory_order_acquire) ? kDDERR_SURFACELOST : kDDERR_SURFACEBUSY;
        }
    }

    while (true) {
        // Strict lock order: gpuMutex_ before mutex_ (never hold surface mutex across
        // EnsureCpuCoherentFromGpu or lockCv_.wait).
        std::unique_lock<std::mutex> gpuLock(gpuMutex_);
        std::unique_lock<std::mutex> lock(mutex_);
        if (locked_ || activeDc_ != nullptr) {
            if (!waitFlag || lockOwnerThreadId_ == tid || activeDc_ != nullptr) {
                return kDDERR_SURFACEBUSY;
            }
            gpuLock.unlock();
            lockCv_.wait(lock, [this]() { return !locked_ && activeDc_ == nullptr; });
            continue;
        }

        if (!isFullDiscardWrite && gpuCache_.gpuAuthoritative && gpuCache_.texture != nullptr) {
            lock.unlock();
            gpuLock.unlock();
            if (!EnsureCpuCoherentFromGpu()) {
                return surfaceLost_.load(std::memory_order_acquire) ? kDDERR_SURFACELOST : kDDERR_SURFACEBUSY;
            }
            continue;
        }

        if (isFullDiscardWrite) {
            gpuCache_.gpuAuthoritative = false;
        }

        locked_ = true;
        lockReadOnly_ = (dwFlags & kDDLOCK_READONLY) != 0;
        lockOwnerThreadId_ = tid;
        lockRect_ = rect;

        const uint32_t bppBytes = PixelFormatBytesPerPixel(pixelFormat_);
        uint8_t* ptr = pixels_.data() +
                       static_cast<size_t>(rect.top) * pitch_ +
                       static_cast<size_t>(rect.left) * bppBytes;
        FillSurfaceDesc2Locked(*lpDDSurfaceDesc2, ptr);
        return kDD_OK;
    }
}

HRESULT STDMETHODCALLTYPE Dx7Surface::ReleaseDC(HDC hDC) {
    if (!hDC) return kDDERR_INVALIDPARAMS;

    {
        // Strict lock order: gpuMutex_ before mutex_.
        std::lock_guard<std::mutex> gpuLock(gpuMutex_);
        std::lock_guard<std::mutex> lock(mutex_);
        if (activeDc_ == nullptr) {
            return kDDERR_NODC;
        }
        if (activeDc_ != hDC) {
            return kDDERR_INVALIDPARAMS;
        }

        GdiFlush();

        // Sync DIB pixels back into native CPU pixel store.
        ConstSurfaceBufferView dibView{
            dibBits_,
            width_,
            height_,
            width_ * 4u,
            PixelFormat::X8R8G8B8,
            MakePixelFormat(PixelFormat::X8R8G8B8),
        };
        SurfaceBufferView dstView{pixels_.data(), width_, height_, pitch_, pixelFormat_, ddpf_};
        SoftwareBltParams params{};
        params.dstRect = RECT{0, 0, static_cast<LONG>(width_), static_cast<LONG>(height_)};
        params.srcRect = params.dstRect;
        SoftwareBlt(dstView, dibView, params);

        SelectObject(activeDc_, dibOldBitmap_);
        DeleteObject(dibBitmap_);
        DeleteDC(activeDc_);
        activeDc_ = nullptr;
        dcOwnerThreadId_ = 0;
        dibBitmap_ = nullptr;
        dibOldBitmap_ = nullptr;
        dibBits_ = nullptr;

        gpuCache_.gpuAuthoritative = false;
        dirtyGen_.fetch_add(1, std::memory_order_release);
    }

    if (registry_) {
        registry_->UnregisterDc(hDC, this);
    }
    lockCv_.notify_all();
    return kDD_OK;
}

HRESULT STDMETHODCALLTYPE Dx7Surface::Restore() {
    RestoreChain(/*releaseGpuResources=*/true);
    return kDD_OK;
}

HRESULT STDMETHODCALLTYPE Dx7Surface::SetClipper(IDirectDrawClipper* lpDDClipper) {
    IDirectDrawClipper* oldClipper = nullptr;
    if (lpDDClipper) {
        lpDDClipper->AddRef();
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        oldClipper = clipper_;
        clipper_ = lpDDClipper;
    }
    if (oldClipper) {
        oldClipper->Release();
    }
    return kDD_OK;
}

HRESULT STDMETHODCALLTYPE Dx7Surface::SetColorKey(DWORD dwFlags, DDCOLORKEY* lpDDColorKey) {
    const DWORD keyMask = kDDCKEY_SRCBLT | kDDCKEY_DESTBLT | kDDCKEY_SRCOVERLAY | kDDCKEY_DESTOVERLAY;
    if ((dwFlags & keyMask) == 0u) {
        return kDDERR_INVALIDPARAMS;
    }

    DDCOLORKEY normalized{};
    if (lpDDColorKey != nullptr) {
        normalized = *lpDDColorKey;
        if ((dwFlags & kDDCKEY_COLORSPACE) == 0u) {
            normalized.dwColorSpaceHighValue = normalized.dwColorSpaceLowValue;
        }
    }

    {
        std::lock_guard<std::mutex> lock(mutex_);
        if ((dwFlags & kDDCKEY_SRCBLT) != 0) {
            hasSrcBltColorKey_ = (lpDDColorKey != nullptr);
            if (lpDDColorKey) srcBltColorKey_ = normalized;
        }
        if ((dwFlags & kDDCKEY_DESTBLT) != 0) {
            hasDestBltColorKey_ = (lpDDColorKey != nullptr);
            if (lpDDColorKey) destBltColorKey_ = normalized;
        }
        if ((dwFlags & kDDCKEY_SRCOVERLAY) != 0) {
            hasSrcOverlayColorKey_ = (lpDDColorKey != nullptr);
            if (lpDDColorKey) srcOverlayColorKey_ = normalized;
        }
        if ((dwFlags & kDDCKEY_DESTOVERLAY) != 0) {
            hasDestOverlayColorKey_ = (lpDDColorKey != nullptr);
            if (lpDDColorKey) destOverlayColorKey_ = normalized;
        }
        dirtyGen_.fetch_add(1, std::memory_order_release);
    }

    return kDD_OK;
}

HRESULT STDMETHODCALLTYPE Dx7Surface::SetOverlayPosition(LONG, LONG) {
    return kDDERR_UNSUPPORTED;
}

HRESULT STDMETHODCALLTYPE Dx7Surface::SetPalette(IDirectDrawPalette*) {
    return kDDERR_UNSUPPORTED;
}

HRESULT STDMETHODCALLTYPE Dx7Surface::Unlock(LPRECT) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!locked_) {
            return kDDERR_NOTLOCKED;
        }
        const bool wasWritable = !lockReadOnly_;
        locked_ = false;
        lockReadOnly_ = false;
        lockOwnerThreadId_ = 0;
        if (wasWritable) {
            dirtyGen_.fetch_add(1, std::memory_order_release);
        }
    }
    lockCv_.notify_all();
    return kDD_OK;
}

HRESULT STDMETHODCALLTYPE Dx7Surface::UpdateOverlay(LPRECT, IDirectDrawSurface7*, LPRECT, DWORD, DDOVERLAYFX*) {
    return kDDERR_UNSUPPORTED;
}

HRESULT STDMETHODCALLTYPE Dx7Surface::UpdateOverlayDisplay(DWORD) {
    return kDDERR_UNSUPPORTED;
}

HRESULT STDMETHODCALLTYPE Dx7Surface::UpdateOverlayZOrder(DWORD, IDirectDrawSurface7*) {
    return kDDERR_UNSUPPORTED;
}

HRESULT STDMETHODCALLTYPE Dx7Surface::GetDDInterface(LPVOID* lplpDD) {
    if (!lplpDD) return kDDERR_INVALIDPARAMS;
    *lplpDD = nullptr;
    if (!registry_) return kDDERR_GENERIC;

    std::lock_guard<std::mutex> lock(registry_->mutex);
    if (registry_->owner && registry_->owner->TryAddRef()) {
        *lplpDD = static_cast<IDirectDraw7*>(registry_->owner);
        return kDD_OK;
    }
    return kDDERR_GENERIC;
}

HRESULT STDMETHODCALLTYPE Dx7Surface::PageLock(DWORD) {
    std::lock_guard<std::mutex> lock(mutex_);
    ++pageLockCount_;
    return kDD_OK;
}

HRESULT STDMETHODCALLTYPE Dx7Surface::PageUnlock(DWORD) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (pageLockCount_ == 0u) {
        return kDDERR_NOTPAGELOCKED;
    }
    --pageLockCount_;
    return kDD_OK;
}

HRESULT STDMETHODCALLTYPE Dx7Surface::SetSurfaceDesc(DDSURFACEDESC2* lpddsd2, DWORD) {
    if (!lpddsd2 || lpddsd2->dwSize != sizeof(DDSURFACEDESC2)) {
        return kDDERR_INVALIDPARAMS;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    if ((lpddsd2->dwFlags & kDDSD_TEXTURESTAGE) != 0) {
        textureStage_ = lpddsd2->dwTextureStage;
    }
    if ((lpddsd2->dwFlags & kDDSD_CKSRCBLT) != 0) {
        hasSrcBltColorKey_ = true;
        srcBltColorKey_ = lpddsd2->ddckCKSrcBlt;
    }
    dirtyGen_.fetch_add(1, std::memory_order_release);
    return kDD_OK;
}

HRESULT STDMETHODCALLTYPE Dx7Surface::SetPrivateData(
    REFGUID guidTag,
    LPVOID lpData,
    DWORD cbSize,
    DWORD dwFlags
) {
    if (!lpData || cbSize == 0u) {
        return kDDERR_INVALIDPARAMS;
    }

    const bool isUnk = (dwFlags & kDDSPD_IUNKNOWNPOINTER) != 0;
    if (isUnk && cbSize != sizeof(IUnknown*)) {
        return kDDERR_INVALIDPARAMS;
    }

    PrivateDataEntry newEntry{};
    newEntry.tag = guidTag;
    newEntry.isIUnknown = isUnk;
    if (isUnk) {
        newEntry.unk = static_cast<IUnknown*>(lpData);
        newEntry.unk->AddRef();
    } else {
        newEntry.bytes.resize(cbSize);
        std::memcpy(newEntry.bytes.data(), lpData, cbSize);
    }

    IUnknown* replacedUnk = nullptr;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        auto it = std::find_if(
            privateData_.begin(),
            privateData_.end(),
            [&guidTag](const PrivateDataEntry& e) { return GuidEquals(e.tag, guidTag); }
        );
        if (it != privateData_.end()) {
            if (it->isIUnknown) replacedUnk = it->unk;
            *it = std::move(newEntry);
        } else {
            privateData_.push_back(std::move(newEntry));
        }
    }

    if (replacedUnk) {
        replacedUnk->Release();
    }
    return kDD_OK;
}

HRESULT STDMETHODCALLTYPE Dx7Surface::GetPrivateData(
    REFGUID guidTag,
    LPVOID lpBuffer,
    LPDWORD lpcbBufferSize
) {
    if (!lpcbBufferSize) return kDDERR_INVALIDPARAMS;

    IUnknown* unkToAddRef = nullptr;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        auto it = std::find_if(
            privateData_.begin(),
            privateData_.end(),
            [&guidTag](const PrivateDataEntry& e) { return GuidEquals(e.tag, guidTag); }
        );
        if (it == privateData_.end()) {
            return kDDERR_NOTFOUND;
        }

        const DWORD required = it->isIUnknown
            ? static_cast<DWORD>(sizeof(IUnknown*))
            : static_cast<DWORD>(it->bytes.size());

        if (!lpBuffer || *lpcbBufferSize < required) {
            *lpcbBufferSize = required;
            return kDDERR_MOREDATA;
        }

        if (it->isIUnknown) {
            *reinterpret_cast<IUnknown**>(lpBuffer) = it->unk;
            unkToAddRef = it->unk;
        } else {
            std::memcpy(lpBuffer, it->bytes.data(), required);
        }
        *lpcbBufferSize = required;
    }

    if (unkToAddRef) {
        unkToAddRef->AddRef();
    }
    return kDD_OK;
}

HRESULT STDMETHODCALLTYPE Dx7Surface::FreePrivateData(REFGUID guidTag) {
    IUnknown* unkToRelease = nullptr;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        auto it = std::find_if(
            privateData_.begin(),
            privateData_.end(),
            [&guidTag](const PrivateDataEntry& e) { return GuidEquals(e.tag, guidTag); }
        );
        if (it == privateData_.end()) {
            return kDDERR_NOTFOUND;
        }
        if (it->isIUnknown) {
            unkToRelease = it->unk;
        }
        privateData_.erase(it);
    }
    if (unkToRelease) {
        unkToRelease->Release();
    }
    return kDD_OK;
}

HRESULT STDMETHODCALLTYPE Dx7Surface::GetUniquenessValue(LPDWORD lpValue) {
    if (!lpValue) return kDDERR_INVALIDPARAMS;
    *lpValue = static_cast<DWORD>(dirtyGen_.load(std::memory_order_acquire));
    return kDD_OK;
}

HRESULT STDMETHODCALLTYPE Dx7Surface::ChangeUniquenessValue() {
    dirtyGen_.fetch_add(1, std::memory_order_release);
    return kDD_OK;
}

HRESULT STDMETHODCALLTYPE Dx7Surface::SetPriority(DWORD dwPriority) {
    std::lock_guard<std::mutex> lock(mutex_);
    priority_ = dwPriority;
    return kDD_OK;
}

HRESULT STDMETHODCALLTYPE Dx7Surface::GetPriority(LPDWORD lpdwPriority) {
    if (!lpdwPriority) return kDDERR_INVALIDPARAMS;
    std::lock_guard<std::mutex> lock(mutex_);
    *lpdwPriority = priority_;
    return kDD_OK;
}

HRESULT STDMETHODCALLTYPE Dx7Surface::SetLOD(DWORD dwMaxLOD) {
    std::lock_guard<std::mutex> lock(mutex_);
    lod_ = dwMaxLOD;
    return kDD_OK;
}

HRESULT STDMETHODCALLTYPE Dx7Surface::GetLOD(LPDWORD lpdwMaxLOD) {
    if (!lpdwMaxLOD) return kDDERR_INVALIDPARAMS;
    std::lock_guard<std::mutex> lock(mutex_);
    *lpdwMaxLOD = lod_;
    return kDD_OK;
}

void Dx7Surface::SetTextureTag(const char* vfsPath) {
    if (!vfsPath || vfsPath[0] == '\0') {
        return;
    }
    std::string norm;
    norm.reserve(64);
    for (size_t i = 0u; vfsPath[i] != '\0' && i < 260u; ++i) {
        unsigned char c = static_cast<unsigned char>(vfsPath[i]);
        if (c == '\\') {
            norm.push_back('/');
        } else if (c >= 'A' && c <= 'Z') {
            norm.push_back(static_cast<char>(c - 'A' + 'a'));
        } else {
            norm.push_back(static_cast<char>(c));
        }
    }
    if (norm.empty()) {
        return;
    }

    const size_t slash = norm.find_last_of('/');
    std::string filename = (slash != std::string::npos) ? norm.substr(slash + 1u) : norm;
    if (filename.empty()) {
        return;
    }

    std::string biome = "temperate";
    if (norm.find("/winter/") != std::string::npos || norm.rfind("winter/", 0) == 0) {
        biome = "winter";
    } else if (norm.find("/wueste/") != std::string::npos || norm.rfind("wueste/", 0) == 0) {
        biome = "wueste";
    }

    {
        std::lock_guard<std::mutex> lock(mutex_);
        textureTagKey_ = std::move(filename);
        textureTagBiome_ = std::move(biome);
    }
    hasTextureTag_.store(true, std::memory_order_release);
}

bool Dx7Surface::GetTextureTag(std::string& outTextureKey, std::string& outBiome) const {
    if (!hasTextureTag_.load(std::memory_order_acquire)) {
        outTextureKey.clear();
        outBiome.clear();
        return false;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    if (textureTagKey_.empty()) {
        outTextureKey.clear();
        outBiome.clear();
        return false;
    }
    outTextureKey = textureTagKey_;
    outBiome = textureTagBiome_;
    return true;
}

// ---------------------------------------------------------------------------
// LegacySurface tear-off (IDirectDrawSurface / 2 / 3)
// ---------------------------------------------------------------------------

HRESULT STDMETHODCALLTYPE Dx7Surface::LegacySurface::QueryInterface(REFIID riid, void** ppvObject) {
    return owner_->QueryInterface(riid, ppvObject);
}

ULONG STDMETHODCALLTYPE Dx7Surface::LegacySurface::AddRef() {
    return owner_->AddRef();
}

ULONG STDMETHODCALLTYPE Dx7Surface::LegacySurface::Release() {
    return owner_->Release();
}

HRESULT STDMETHODCALLTYPE Dx7Surface::LegacySurface::AddAttachedSurface(IDirectDrawSurface* lpDDSAttachedSurface) {
    Dx7Surface* attached = FromLegacyInterface(lpDDSAttachedSurface);
    return owner_->AddAttachedSurface(attached);
}

HRESULT STDMETHODCALLTYPE Dx7Surface::LegacySurface::AddOverlayDirtyRect(LPRECT lpRect) {
    return owner_->AddOverlayDirtyRect(lpRect);
}

HRESULT STDMETHODCALLTYPE Dx7Surface::LegacySurface::Blt(
    LPRECT lpDestRect,
    IDirectDrawSurface* lpDDSrcSurface,
    LPRECT lpSrcRect,
    DWORD dwFlags,
    DDBLTFX* lpDDBltFx
) {
    Dx7Surface* src = lpDDSrcSurface ? FromLegacyInterface(lpDDSrcSurface) : nullptr;
    if (lpDDSrcSurface && !src) return kDDERR_INVALIDPARAMS;
    return owner_->Blt(lpDestRect, src, lpSrcRect, dwFlags, lpDDBltFx);
}

HRESULT STDMETHODCALLTYPE Dx7Surface::LegacySurface::BltBatch(DDBLTBATCH* lpDDBltBatch, DWORD dwCount, DWORD dwFlags) {
    if (!lpDDBltBatch && dwCount > 0) return kDDERR_INVALIDPARAMS;
    for (DWORD i = 0; i < dwCount; ++i) {
        const auto& b = lpDDBltBatch[i];
        const HRESULT hr = Blt(
            b.lprDest,
            static_cast<IDirectDrawSurface*>(b.lpDDSSrc),
            b.lprSrc,
            b.dwFlags,
            b.lpDDBltFx
        );
        if (FAILED(hr)) return hr;
    }
    (void)dwFlags;
    return kDD_OK;
}

HRESULT STDMETHODCALLTYPE Dx7Surface::LegacySurface::BltFast(
    DWORD dwX,
    DWORD dwY,
    IDirectDrawSurface* lpDDSrcSurface,
    LPRECT lpSrcRect,
    DWORD dwTrans
) {
    Dx7Surface* src = FromLegacyInterface(lpDDSrcSurface);
    return owner_->BltFast(dwX, dwY, src, lpSrcRect, dwTrans);
}

HRESULT STDMETHODCALLTYPE Dx7Surface::LegacySurface::DeleteAttachedSurface(
    DWORD dwFlags,
    IDirectDrawSurface* lpDDSAttachedSurface
) {
    Dx7Surface* target = lpDDSAttachedSurface ? FromLegacyInterface(lpDDSAttachedSurface) : nullptr;
    if (lpDDSAttachedSurface && !target) return kDDERR_INVALIDPARAMS;
    return owner_->DeleteAttachedSurface(dwFlags, target);
}

HRESULT STDMETHODCALLTYPE Dx7Surface::LegacySurface::EnumAttachedSurfaces(
    LPVOID lpContext,
    LPDDENUMSURFACESCALLBACK lpEnumSurfacesCallback
) {
    if (!lpEnumSurfacesCallback) return kDDERR_INVALIDPARAMS;
    struct LegacyCtx {
        LPDDENUMSURFACESCALLBACK cb;
        LPVOID userCtx;
    } ctx{lpEnumSurfacesCallback, lpContext};

    auto thunk = [](IDirectDrawSurface7* surf7, DDSURFACEDESC2* desc2, LPVOID raw) -> HRESULT {
        auto* c = static_cast<LegacyCtx*>(raw);
        auto* s = static_cast<Dx7Surface*>(surf7);
        DDSURFACEDESC legacyDesc{};
        ConvertSurfaceDesc2ToLegacy(*desc2, legacyDesc);
        return c->cb(s->GetLegacySurface(), &legacyDesc, c->userCtx);
    };
    return owner_->EnumAttachedSurfaces(&ctx, thunk);
}

HRESULT STDMETHODCALLTYPE Dx7Surface::LegacySurface::EnumOverlayZOrders(
    DWORD,
    LPVOID,
    LPDDENUMSURFACESCALLBACK
) {
    return kDDERR_UNSUPPORTED;
}

HRESULT STDMETHODCALLTYPE Dx7Surface::LegacySurface::Flip(
    IDirectDrawSurface* lpDDSurfaceTargetOverride,
    DWORD dwFlags
) {
    Dx7Surface* target = lpDDSurfaceTargetOverride ? FromLegacyInterface(lpDDSurfaceTargetOverride) : nullptr;
    if (lpDDSurfaceTargetOverride && !target) return kDDERR_INVALIDPARAMS;
    return owner_->Flip(target, dwFlags);
}

HRESULT STDMETHODCALLTYPE Dx7Surface::LegacySurface::GetAttachedSurface(
    DDSCAPS* lpDDSCaps,
    IDirectDrawSurface** lplpDDAttachedSurface
) {
    if (!lpDDSCaps || !lplpDDAttachedSurface) return kDDERR_INVALIDPARAMS;
    *lplpDDAttachedSurface = nullptr;

    DDSCAPS2 caps2{};
    caps2.dwCaps = lpDDSCaps->dwCaps;
    IDirectDrawSurface7* surf7 = nullptr;
    const HRESULT hr = owner_->GetAttachedSurface(&caps2, &surf7);
    if (FAILED(hr)) return hr;

    // Transfer the single AddRef directly to the legacy tear-off pointer.
    *lplpDDAttachedSurface = static_cast<Dx7Surface*>(surf7)->GetLegacySurface();
    return kDD_OK;
}

HRESULT STDMETHODCALLTYPE Dx7Surface::LegacySurface::GetBltStatus(DWORD dwFlags) {
    return owner_->GetBltStatus(dwFlags);
}

HRESULT STDMETHODCALLTYPE Dx7Surface::LegacySurface::GetCaps(DDSCAPS* lpDDSCaps) {
    if (!lpDDSCaps) return kDDERR_INVALIDPARAMS;
    lpDDSCaps->dwCaps = owner_->caps_.dwCaps;
    return kDD_OK;
}

HRESULT STDMETHODCALLTYPE Dx7Surface::LegacySurface::GetClipper(IDirectDrawClipper** lplpDDClipper) {
    return owner_->GetClipper(lplpDDClipper);
}

HRESULT STDMETHODCALLTYPE Dx7Surface::LegacySurface::GetColorKey(DWORD dwFlags, DDCOLORKEY* lpDDColorKey) {
    return owner_->GetColorKey(dwFlags, lpDDColorKey);
}

HRESULT STDMETHODCALLTYPE Dx7Surface::LegacySurface::GetDC(HDC* lphDC) {
    return owner_->GetDC(lphDC);
}

HRESULT STDMETHODCALLTYPE Dx7Surface::LegacySurface::GetFlipStatus(DWORD dwFlags) {
    return owner_->GetFlipStatus(dwFlags);
}

HRESULT STDMETHODCALLTYPE Dx7Surface::LegacySurface::GetOverlayPosition(LPLONG lplX, LPLONG lplY) {
    return owner_->GetOverlayPosition(lplX, lplY);
}

HRESULT STDMETHODCALLTYPE Dx7Surface::LegacySurface::GetPalette(IDirectDrawPalette** lplpDDPalette) {
    return owner_->GetPalette(lplpDDPalette);
}

HRESULT STDMETHODCALLTYPE Dx7Surface::LegacySurface::GetPixelFormat(DDPIXELFORMAT* lpDDPixelFormat) {
    return owner_->GetPixelFormat(lpDDPixelFormat);
}

HRESULT STDMETHODCALLTYPE Dx7Surface::LegacySurface::GetSurfaceDesc(DDSURFACEDESC* lpDDSurfaceDesc) {
    if (!lpDDSurfaceDesc || lpDDSurfaceDesc->dwSize != sizeof(DDSURFACEDESC)) {
        return kDDERR_INVALIDPARAMS;
    }
    DDSURFACEDESC2 desc2{};
    desc2.dwSize = sizeof(DDSURFACEDESC2);
    const HRESULT hr = owner_->GetSurfaceDesc(&desc2);
    if (FAILED(hr)) return hr;
    ConvertSurfaceDesc2ToLegacy(desc2, *lpDDSurfaceDesc);
    return kDD_OK;
}

HRESULT STDMETHODCALLTYPE Dx7Surface::LegacySurface::Initialize(IDirectDraw*, DDSURFACEDESC*) {
    return kDD_OK;
}

HRESULT STDMETHODCALLTYPE Dx7Surface::LegacySurface::IsLost() {
    return owner_->IsLost();
}

HRESULT STDMETHODCALLTYPE Dx7Surface::LegacySurface::Lock(
    LPRECT lpDestRect,
    DDSURFACEDESC* lpDDSurfaceDesc,
    DWORD dwFlags,
    HANDLE hEvent
) {
    if (!lpDDSurfaceDesc || lpDDSurfaceDesc->dwSize != sizeof(DDSURFACEDESC)) {
        return kDDERR_INVALIDPARAMS;
    }
    DDSURFACEDESC2 desc2{};
    desc2.dwSize = sizeof(DDSURFACEDESC2);
    const HRESULT hr = owner_->Lock(lpDestRect, &desc2, dwFlags, hEvent);
    if (FAILED(hr)) return hr;
    ConvertSurfaceDesc2ToLegacy(desc2, *lpDDSurfaceDesc);
    return kDD_OK;
}

HRESULT STDMETHODCALLTYPE Dx7Surface::LegacySurface::ReleaseDC(HDC hDC) {
    return owner_->ReleaseDC(hDC);
}

HRESULT STDMETHODCALLTYPE Dx7Surface::LegacySurface::Restore() {
    return owner_->Restore();
}

HRESULT STDMETHODCALLTYPE Dx7Surface::LegacySurface::SetClipper(IDirectDrawClipper* lpDDClipper) {
    return owner_->SetClipper(lpDDClipper);
}

HRESULT STDMETHODCALLTYPE Dx7Surface::LegacySurface::SetColorKey(DWORD dwFlags, DDCOLORKEY* lpDDColorKey) {
    return owner_->SetColorKey(dwFlags, lpDDColorKey);
}

HRESULT STDMETHODCALLTYPE Dx7Surface::LegacySurface::SetOverlayPosition(LONG lX, LONG lY) {
    return owner_->SetOverlayPosition(lX, lY);
}

HRESULT STDMETHODCALLTYPE Dx7Surface::LegacySurface::SetPalette(IDirectDrawPalette* lpDDPalette) {
    return owner_->SetPalette(lpDDPalette);
}

HRESULT STDMETHODCALLTYPE Dx7Surface::LegacySurface::Unlock(LPVOID) {
    return owner_->Unlock(nullptr);
}

HRESULT STDMETHODCALLTYPE Dx7Surface::LegacySurface::UpdateOverlay(
    LPRECT, IDirectDrawSurface*, LPRECT, DWORD, DDOVERLAYFX*
) {
    return kDDERR_UNSUPPORTED;
}

HRESULT STDMETHODCALLTYPE Dx7Surface::LegacySurface::UpdateOverlayDisplay(DWORD) {
    return kDDERR_UNSUPPORTED;
}

HRESULT STDMETHODCALLTYPE Dx7Surface::LegacySurface::UpdateOverlayZOrder(DWORD, IDirectDrawSurface*) {
    return kDDERR_UNSUPPORTED;
}

HRESULT STDMETHODCALLTYPE Dx7Surface::LegacySurface::GetDDInterface(LPVOID* lplpDD) {
    if (!lplpDD) return kDDERR_INVALIDPARAMS;
    *lplpDD = nullptr;
    IDirectDraw7* dd7 = nullptr;
    const HRESULT hr = owner_->GetDDInterface(reinterpret_cast<LPVOID*>(&dd7));
    if (FAILED(hr)) return hr;
    // Transfer AddRef to IDirectDraw* for legacy callers.
    *lplpDD = static_cast<Dx7DirectDraw*>(dd7)->GetLegacyDirectDraw1();
    return kDD_OK;
}

HRESULT STDMETHODCALLTYPE Dx7Surface::LegacySurface::PageLock(DWORD dwFlags) {
    return owner_->PageLock(dwFlags);
}

HRESULT STDMETHODCALLTYPE Dx7Surface::LegacySurface::PageUnlock(DWORD dwFlags) {
    return owner_->PageUnlock(dwFlags);
}

HRESULT STDMETHODCALLTYPE Dx7Surface::LegacySurface::SetSurfaceDesc(DDSURFACEDESC* lpddsd, DWORD dwFlags) {
    if (!lpddsd || lpddsd->dwSize != sizeof(DDSURFACEDESC)) {
        return kDDERR_INVALIDPARAMS;
    }
    DDSURFACEDESC2 desc2{};
    ConvertLegacySurfaceDescTo2(*lpddsd, desc2);
    return owner_->SetSurfaceDesc(&desc2, dwFlags);
}

} // namespace bw::dx7
