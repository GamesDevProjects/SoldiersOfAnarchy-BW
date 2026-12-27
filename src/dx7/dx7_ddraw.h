#pragma once

#include "dx7/dx7_abi.h"

#include <atomic>
#include <cstdint>
#include <mutex>

namespace bw::dx7 {

// Helper to populate a standard 16-bit (R5G6B5) or 32-bit (X8R8G8B8) DDPIXELFORMAT.
void FillRgbPixelFormat(DDPIXELFORMAT& pf, DWORD bpp) noexcept;

// Minimal IDirectDrawClipper implementation tracking an associated HWND.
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
};

// Minimal legacy probe surface stub used by soa.exe's DirectXVersionCheck
// (IDirectDraw::CreateSurface with DDSURFACEDESC.dwSize == 0x6C + QI for
// IDirectDrawSurface3 / IDirectDrawSurface4). Replaced/backed by full
// dx7_surface in Slice 1 Task 2.
class Dx7LegacyProbeSurface final : public IDirectDrawSurface {
public:
    explicit Dx7LegacyProbeSurface(const DDSURFACEDESC& desc);

    // IUnknown
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppvObject) override;
    ULONG STDMETHODCALLTYPE AddRef() override;
    ULONG STDMETHODCALLTYPE Release() override;

    // IDirectDrawSurface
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

private:
    std::atomic<LONG> refCount_{1};
    DDSURFACEDESC desc_{};
};

// DirectDraw 7 COM object with legacy IDirectDraw and IDirectDraw2 tear-off interfaces.
class Dx7DirectDraw final : public IDirectDraw7 {
public:
    Dx7DirectDraw();
    ~Dx7DirectDraw() = default;

    IDirectDraw* GetLegacyDirectDraw1() noexcept { return &legacy1_; }
    IDirectDraw2* GetLegacyDirectDraw2() noexcept { return &legacy2_; }

    // Diagnostic / unit-test state accessors.
    HWND GetDeviceHwnd() const;
    HWND GetFocusHwnd() const;
    DWORD GetCooperativeFlags() const;
    bool IsExclusiveFullscreen() const;
    DWORD GetDisplayWidth() const;
    DWORD GetDisplayHeight() const;
    DWORD GetDisplayBpp() const;
    DWORD GetDisplayRefresh() const;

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
    HRESULT GetDisplayModeLegacyImpl(DDSURFACEDESC* lpDDSurfaceDesc);
    void QueryActiveDisplayModeLocked(DWORD& width, DWORD& height, DWORD& bpp, DWORD& refresh) const;

    std::atomic<LONG> refCount_{1};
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

    LegacyDirectDraw1 legacy1_;
    LegacyDirectDraw2 legacy2_;
};

// Entry points implementing the exported ddraw.dll functions (testable directly in bw_dx7_tests).
HRESULT CreateDirectDraw(GUID* lpGUID, IDirectDraw** lplpDD, IUnknown* pUnkOuter);
HRESULT CreateDirectDrawEx(GUID* lpGUID, LPVOID* lplpDD, REFIID iid, IUnknown* pUnkOuter);
HRESULT EnumerateDirectDrawExA(LPDDENUMCALLBACKEXA lpCallback, LPVOID lpContext, DWORD dwFlags);

} // namespace bw::dx7
