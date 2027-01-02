#pragma once

#include "dx7/dx7_abi.h"
#include "dx7/dx7_d3d11.h"
#include "dx7/dx7_surface.h"

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>

namespace bw::dx7 {

// Helper to populate a standard 16-bit (R5G6B5) or 32-bit (X8R8G8B8) DDPIXELFORMAT.
void FillRgbPixelFormat(DDPIXELFORMAT& pf, DWORD bpp) noexcept;

class Dx7Direct3D;

// DirectDraw 7 COM object with legacy IDirectDraw, IDirectDraw2, and IDirect3D7 tear-off interfaces.
class Dx7DirectDraw final : public IDirectDraw7 {
public:
    Dx7DirectDraw();
    ~Dx7DirectDraw();

    IDirectDraw* GetLegacyDirectDraw1() noexcept { return &legacy1_; }
    IDirectDraw2* GetLegacyDirectDraw2() noexcept { return &legacy2_; }
    IDirect3D7* GetDirect3D7() noexcept;
    bool TryAddRef() noexcept;

    // Diagnostic / unit-test state accessors.
    HWND GetDeviceHwnd() const;
    HWND GetFocusHwnd() const;
    DWORD GetCooperativeFlags() const;
    bool IsExclusiveFullscreen() const;
    DWORD GetDisplayWidth() const;
    DWORD GetDisplayHeight() const;
    DWORD GetDisplayBpp() const;
    DWORD GetDisplayRefresh() const;

    // D3D11 backend lifecycle and render-thread presentation hooks.
    void ConfigureD3D11Backend(const D3D11BackendOptions& options);
    std::shared_ptr<D3D11Backend> AcquireD3D11Backend();
    std::shared_ptr<D3D11Backend> TryAcquireD3D11Backend() const;
    D3D11Backend* EnsureD3D11Backend();
    D3D11Backend* GetD3D11Backend() const;
    bool HasPendingBlastMaskSnapshotForTest() const;
    void ReleaseAllSurfaceGpuResources();
    HWND ResolvePresentHwnd(Dx7Surface* primary) const;
    HRESULT PresentFromFlip(Dx7Surface* primary);
    HRESULT PresentFromPrimaryBlt(
        Dx7Surface* primary,
        Dx7Surface* src,
        const RECT* rawDstScreenRect,
        const RECT* rawSrcRect
    );
    bool ReadbackSurfaceMip0ToCpu(Dx7Surface* surface);

    // IUnknown
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppvObject) override;
    ULONG STDMETHODCALLTYPE AddRef() override;
    ULONG STDMETHODCALLTYPE Release() override;

    // IDirectDraw7
    HRESULT STDMETHODCALLTYPE Compact() override;
    HRESULT STDMETHODCALLTYPE CreateClipper(DWORD dwFlags, IDirectDrawClipper** lplpDDClipper, IUnknown* pUnkOuter) override;
    HRESULT STDMETHODCALLTYPE CreatePalette(DWORD dwFlags, LPPALETTEENTRY lpDDColorArray, IDirectDrawPalette** lplpDDPalette, IUnknown* pUnkOuter) override;
    HRESULT STDMETHODCALLTYPE CreateSurface(DDSURFACEDESC2* lpDDSurfaceDesc2, IDirectDrawSurface7** lplpDDSurface, IUnknown* pUnkOuter) override;
    HRESULT STDMETHODCALLTYPE DuplicateSurface(IDirectDrawSurface7* lpDDSurface, IDirectDrawSurface7** lplpDupDDSurface) override;
    HRESULT STDMETHODCALLTYPE EnumDisplayModes(DWORD dwFlags, DDSURFACEDESC2* lpDDSurfaceDesc2, LPVOID lpContext, LPDDENUMMODESCALLBACK2 lpEnumModesCallback) override;
    HRESULT STDMETHODCALLTYPE EnumSurfaces(DWORD dwFlags, DDSURFACEDESC2* lpDDSD2, LPVOID lpContext, LPDDENUMSURFACESCALLBACK7 lpEnumSurfacesCallback) override;
    HRESULT STDMETHODCALLTYPE FlipToGDISurface() override;
    HRESULT STDMETHODCALLTYPE GetCaps(DDCAPS* lpDDDriverCaps, DDCAPS* lpDDHELCaps) override;
    HRESULT STDMETHODCALLTYPE GetDisplayMode(DDSURFACEDESC2* lpDDSurfaceDesc2) override;
    HRESULT STDMETHODCALLTYPE GetFourCCCodes(LPDWORD lpNumCodes, LPDWORD lpCodes) override;
    HRESULT STDMETHODCALLTYPE GetGDISurface(IDirectDrawSurface7** lplpGDIDDSSurface) override;
    HRESULT STDMETHODCALLTYPE GetMonitorFrequency(LPDWORD lpdwFrequency) override;
    HRESULT STDMETHODCALLTYPE GetScanLine(LPDWORD lpdwScanLine) override;
    HRESULT STDMETHODCALLTYPE GetVerticalBlankStatus(LPBOOL lpbIsInVB) override;
    HRESULT STDMETHODCALLTYPE Initialize(GUID* lpGUID) override;
    HRESULT STDMETHODCALLTYPE RestoreDisplayMode() override;
    HRESULT STDMETHODCALLTYPE SetCooperativeLevel(HWND hWnd, DWORD dwFlags) override;
    HRESULT STDMETHODCALLTYPE SetDisplayMode(DWORD dwWidth, DWORD dwHeight, DWORD dwBPP, DWORD dwRefreshRate, DWORD dwFlags) override;
    HRESULT STDMETHODCALLTYPE WaitForVerticalBlank(DWORD dwFlags, HANDLE hEvent) override;
    HRESULT STDMETHODCALLTYPE GetAvailableVidMem(DDSCAPS2* lpDDSCaps2, LPDWORD lpdwTotal, LPDWORD lpdwFree) override;
    HRESULT STDMETHODCALLTYPE GetSurfaceFromDC(HDC hdc, IDirectDrawSurface7** lpDDS) override;
    HRESULT STDMETHODCALLTYPE RestoreAllSurfaces() override;
    HRESULT STDMETHODCALLTYPE TestCooperativeLevel() override;
    HRESULT STDMETHODCALLTYPE GetDeviceIdentifier(DDDEVICEIDENTIFIER2* lpdddi, DWORD dwFlags) override;
    HRESULT STDMETHODCALLTYPE StartModeTest(LPSIZE lpModesToTest, DWORD dwNumEntries, DWORD dwFlags) override;
    HRESULT STDMETHODCALLTYPE EvaluateMode(DWORD dwFlags, DWORD* pSecondsUntilTimeout) override;

private:
    class LegacyDirectDraw1 final : public IDirectDraw {
    public:
        explicit LegacyDirectDraw1(Dx7DirectDraw* owner) : owner_(owner) {}

        HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppvObject) override;
        ULONG STDMETHODCALLTYPE AddRef() override;
        ULONG STDMETHODCALLTYPE Release() override;

        HRESULT STDMETHODCALLTYPE Compact() override;
        HRESULT STDMETHODCALLTYPE CreateClipper(DWORD dwFlags, IDirectDrawClipper** lplpDDClipper, IUnknown* pUnkOuter) override;
        HRESULT STDMETHODCALLTYPE CreatePalette(DWORD dwFlags, LPPALETTEENTRY lpDDColorArray, IDirectDrawPalette** lplpDDPalette, IUnknown* pUnkOuter) override;
        HRESULT STDMETHODCALLTYPE CreateSurface(DDSURFACEDESC* lpDDSurfaceDesc, IDirectDrawSurface** lplpDDSurface, IUnknown* pUnkOuter) override;
        HRESULT STDMETHODCALLTYPE DuplicateSurface(IDirectDrawSurface* lpDDSurface, IDirectDrawSurface** lplpDupDDSurface) override;
        HRESULT STDMETHODCALLTYPE EnumDisplayModes(DWORD dwFlags, DDSURFACEDESC* lpDDSurfaceDesc, LPVOID lpContext, LPDDENUMMODESCALLBACK lpEnumModesCallback) override;
        HRESULT STDMETHODCALLTYPE EnumSurfaces(DWORD dwFlags, DDSURFACEDESC* lpDDSD, LPVOID lpContext, LPDDENUMSURFACESCALLBACK lpEnumSurfacesCallback) override;
        HRESULT STDMETHODCALLTYPE FlipToGDISurface() override;
        HRESULT STDMETHODCALLTYPE GetCaps(DDCAPS* lpDDDriverCaps, DDCAPS* lpDDHELCaps) override;
        HRESULT STDMETHODCALLTYPE GetDisplayMode(DDSURFACEDESC* lpDDSurfaceDesc) override;
        HRESULT STDMETHODCALLTYPE GetFourCCCodes(LPDWORD lpNumCodes, LPDWORD lpCodes) override;
        HRESULT STDMETHODCALLTYPE GetGDISurface(IDirectDrawSurface** lplpGDIDDSSurface) override;
        HRESULT STDMETHODCALLTYPE GetMonitorFrequency(LPDWORD lpdwFrequency) override;
        HRESULT STDMETHODCALLTYPE GetScanLine(LPDWORD lpdwScanLine) override;
        HRESULT STDMETHODCALLTYPE GetVerticalBlankStatus(LPBOOL lpbIsInVB) override;
        HRESULT STDMETHODCALLTYPE Initialize(GUID* lpGUID) override;
        HRESULT STDMETHODCALLTYPE RestoreDisplayMode() override;
        HRESULT STDMETHODCALLTYPE SetCooperativeLevel(HWND hWnd, DWORD dwFlags) override;
        HRESULT STDMETHODCALLTYPE SetDisplayMode(DWORD dwWidth, DWORD dwHeight, DWORD dwBPP) override;
        HRESULT STDMETHODCALLTYPE WaitForVerticalBlank(DWORD dwFlags, HANDLE hEvent) override;

    private:
        Dx7DirectDraw* owner_;
    };

    class LegacyDirectDraw2 final : public IDirectDraw2 {
    public:
        explicit LegacyDirectDraw2(Dx7DirectDraw* owner) : owner_(owner) {}

        HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppvObject) override;
        ULONG STDMETHODCALLTYPE AddRef() override;
        ULONG STDMETHODCALLTYPE Release() override;

        HRESULT STDMETHODCALLTYPE Compact() override;
        HRESULT STDMETHODCALLTYPE CreateClipper(DWORD dwFlags, IDirectDrawClipper** lplpDDClipper, IUnknown* pUnkOuter) override;
        HRESULT STDMETHODCALLTYPE CreatePalette(DWORD dwFlags, LPPALETTEENTRY lpDDColorArray, IDirectDrawPalette** lplpDDPalette, IUnknown* pUnkOuter) override;
        HRESULT STDMETHODCALLTYPE CreateSurface(DDSURFACEDESC* lpDDSurfaceDesc, IDirectDrawSurface** lplpDDSurface, IUnknown* pUnkOuter) override;
        HRESULT STDMETHODCALLTYPE DuplicateSurface(IDirectDrawSurface* lpDDSurface, IDirectDrawSurface** lplpDupDDSurface) override;
        HRESULT STDMETHODCALLTYPE EnumDisplayModes(DWORD dwFlags, DDSURFACEDESC* lpDDSurfaceDesc, LPVOID lpContext, LPDDENUMMODESCALLBACK lpEnumModesCallback) override;
        HRESULT STDMETHODCALLTYPE EnumSurfaces(DWORD dwFlags, DDSURFACEDESC* lpDDSD, LPVOID lpContext, LPDDENUMSURFACESCALLBACK lpEnumSurfacesCallback) override;
        HRESULT STDMETHODCALLTYPE FlipToGDISurface() override;
        HRESULT STDMETHODCALLTYPE GetCaps(DDCAPS* lpDDDriverCaps, DDCAPS* lpDDHELCaps) override;
        HRESULT STDMETHODCALLTYPE GetDisplayMode(DDSURFACEDESC* lpDDSurfaceDesc) override;
        HRESULT STDMETHODCALLTYPE GetFourCCCodes(LPDWORD lpNumCodes, LPDWORD lpCodes) override;
        HRESULT STDMETHODCALLTYPE GetGDISurface(IDirectDrawSurface** lplpGDIDDSSurface) override;
        HRESULT STDMETHODCALLTYPE GetMonitorFrequency(LPDWORD lpdwFrequency) override;
        HRESULT STDMETHODCALLTYPE GetScanLine(LPDWORD lpdwScanLine) override;
        HRESULT STDMETHODCALLTYPE GetVerticalBlankStatus(LPBOOL lpbIsInVB) override;
        HRESULT STDMETHODCALLTYPE Initialize(GUID* lpGUID) override;
        HRESULT STDMETHODCALLTYPE RestoreDisplayMode() override;
        HRESULT STDMETHODCALLTYPE SetCooperativeLevel(HWND hWnd, DWORD dwFlags) override;
        HRESULT STDMETHODCALLTYPE SetDisplayMode(DWORD dwWidth, DWORD dwHeight, DWORD dwBPP, DWORD dwRefreshRate, DWORD dwFlags) override;
        HRESULT STDMETHODCALLTYPE WaitForVerticalBlank(DWORD dwFlags, HANDLE hEvent) override;
        HRESULT STDMETHODCALLTYPE GetAvailableVidMem(DDSCAPS* lpDDSCaps, LPDWORD lpdwTotal, LPDWORD lpdwFree) override;

    private:
        Dx7DirectDraw* owner_;
    };

    HRESULT CreateLegacySurfaceImpl(DDSURFACEDESC* lpDDSurfaceDesc, IDirectDrawSurface** lplpDDSurface, IUnknown* pUnkOuter);
    HRESULT EnumDisplayModesLegacyImpl(DWORD dwFlags, DDSURFACEDESC* lpDDSurfaceDesc, LPVOID lpContext, LPDDENUMMODESCALLBACK lpEnumModesCallback);
    HRESULT EnumSurfacesLegacyImpl(DWORD dwFlags, DDSURFACEDESC* lpDDSD, LPVOID lpContext, LPDDENUMSURFACESCALLBACK lpEnumSurfacesCallback);
    HRESULT GetDisplayModeLegacyImpl(DDSURFACEDESC* lpDDSurfaceDesc);
    HRESULT GetGDISurfaceLegacyImpl(IDirectDrawSurface** lplpGDIDDSSurface);
    void QueryActiveDisplayModeLocked(DWORD& width, DWORD& height, DWORD& bpp, DWORD& refresh) const;
    std::shared_ptr<D3D11Backend> EnsureD3D11BackendLocked(bool* outOutOfMemory = nullptr) noexcept;

    std::atomic<LONG> refCount_{1};
    // Lock ordering: backendMutex_ -> stateMutex_ (never lock backendMutex_ while holding stateMutex_).
    mutable std::mutex backendMutex_;
    mutable std::mutex stateMutex_;

    HWND focusHwnd_ = nullptr;
    HWND deviceHwnd_ = nullptr;
    DWORD coopFlags_ = 0;
    bool exclusiveFullscreen_ = false;

    bool displayModeSet_ = false;
    DWORD displayWidth_ = 0;
    DWORD displayHeight_ = 0;
    DWORD displayBpp_ = 32;
    DWORD displayRefresh_ = 60;

    std::shared_ptr<SurfaceRegistry> surfaceRegistry_;

    D3D11BackendOptions d3d11Options_{};
    bool d3d11OptionsConfigured_ = false;
    std::shared_ptr<D3D11Backend> d3d11Backend_;
    BlastMaskCpuSnapshot pendingBlastMaskSnapshot_{};
    bool backendRecoveryPending_ = false;

    LegacyDirectDraw1 legacy1_;
    LegacyDirectDraw2 legacy2_;
    std::unique_ptr<Dx7Direct3D> d3d_;
};

// Entry points implementing the exported ddraw.dll functions (testable directly in bw_dx7_tests).
HRESULT CreateDirectDraw(GUID* lpGUID, IDirectDraw** lplpDD, IUnknown* pUnkOuter);
HRESULT CreateDirectDrawEx(GUID* lpGUID, LPVOID* lplpDD, REFIID iid, IUnknown* pUnkOuter);
HRESULT EnumerateDirectDrawExA(LPDDENUMCALLBACKEXA lpCallback, LPVOID lpContext, DWORD dwFlags);

} // namespace bw::dx7
