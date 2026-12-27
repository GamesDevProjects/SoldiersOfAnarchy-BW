#include "common/bw_logger.h"
#include "dx7/dx7_abi.h"
#include "dx7/dx7_config.h"
#include "dx7/dx7_ddraw.h"
#include "dx7/dx7_guids.h"

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

namespace {

int g_failures = 0;

void Expect(bool cond, const char* expr, int line) {
    if (!cond) {
        std::fprintf(stderr, "FAIL line %d: %s\n", line, expr);
        ++g_failures;
    }
}

#define EXPECT(expr) Expect((expr), #expr, __LINE__)

bool ContainsEmDash(const std::string& text) {
    static constexpr const char kUtf8EmDash[] = "\xE2\x80\x94";
    return text.find(kUtf8EmDash) != std::string::npos;
}

std::string ReadTextFile(const std::filesystem::path& path) {
    std::ifstream ifs(path, std::ios::binary);
    std::ostringstream oss;
    oss << ifs.rdbuf();
    return oss.str();
}

std::filesystem::path MakeUniqueTempDir(const wchar_t* tag) {
    const auto base = std::filesystem::temp_directory_path();
    const std::wstring name =
        std::wstring(L"soa_bw_dx7_test_") + tag + L"_" + std::to_wstring(GetCurrentProcessId());
    const auto dir = base / name;
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    std::filesystem::create_directories(dir, ec);
    return dir;
}

// ---------------------------------------------------------------------------
// Compile-time ABI size and layout checks (mirrored from dx7_abi.h)
// ---------------------------------------------------------------------------

static_assert(sizeof(void*) == 4, "bw_dx7_tests must target Win32 x86");
static_assert(sizeof(bw::dx7::DDSURFACEDESC) == 0x6C, "DDSURFACEDESC size");
static_assert(sizeof(bw::dx7::DDSURFACEDESC2) == 0x7C, "DDSURFACEDESC2 size");
static_assert(sizeof(bw::dx7::D3DDEVICEDESC7) == 0xEC, "D3DDEVICEDESC7 size");
static_assert(sizeof(bw::dx7::DDCAPS) == 0x17C, "DDCAPS size");
static_assert(sizeof(bw::dx7::DDDEVICEIDENTIFIER2) == 0x430, "DDDEVICEIDENTIFIER2 size");
static_assert(sizeof(bw::dx7::DDPIXELFORMAT) == 0x20, "DDPIXELFORMAT size");
static_assert(sizeof(bw::dx7::DDSCAPS2) == 0x10, "DDSCAPS2 size");
static_assert(sizeof(bw::dx7::DDBLTFX) == 0x64, "DDBLTFX size");
static_assert(sizeof(bw::dx7::D3DLIGHT7) == 0x68, "D3DLIGHT7 size");
static_assert(sizeof(bw::dx7::D3DMATERIAL7) == 0x44, "D3DMATERIAL7 size");
static_assert(sizeof(bw::dx7::D3DVIEWPORT7) == 0x18, "D3DVIEWPORT7 size");
static_assert(sizeof(bw::dx7::D3DVERTEXBUFFERDESC) == 0x10, "D3DVERTEXBUFFERDESC size");
static_assert(sizeof(bw::dx7::D3DRECT) == 0x10, "D3DRECT size");
static_assert(offsetof(bw::dx7::DDSURFACEDESC, ddsCaps) == 0x68, "DDSURFACEDESC::ddsCaps");
static_assert(offsetof(bw::dx7::DDSURFACEDESC2, dwHeight) == 0x08, "DDSURFACEDESC2::dwHeight");
static_assert(offsetof(bw::dx7::DDSURFACEDESC2, dwWidth) == 0x0C, "DDSURFACEDESC2::dwWidth");
static_assert(offsetof(bw::dx7::DDSURFACEDESC2, ddpfPixelFormat) == 0x48, "DDSURFACEDESC2::ddpfPixelFormat");
static_assert(offsetof(bw::dx7::D3DDEVICEDESC7, deviceGUID) == 0xC4, "D3DDEVICEDESC7::deviceGUID");

// ---------------------------------------------------------------------------
// Runtime COM Vtable Slot Offset Verification
// ---------------------------------------------------------------------------

template <typename FnPtr, typename Obj>
FnPtr GetVtableSlot(Obj* obj, size_t byteOffset) {
    void** vtable = *reinterpret_cast<void***>(obj);
    return reinterpret_cast<FnPtr>(vtable[byteOffset / sizeof(void*)]);
}

struct MockSurface7 final : public bw::dx7::IDirectDrawSurface7 {
    int lastSlot = -1;
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID, void**) override { lastSlot = 0x00; return S_OK; }
    ULONG STDMETHODCALLTYPE AddRef() override { lastSlot = 0x04; return 1; }
    ULONG STDMETHODCALLTYPE Release() override { lastSlot = 0x08; return 1; }
    HRESULT STDMETHODCALLTYPE AddAttachedSurface(IDirectDrawSurface7*) override { lastSlot = 0x0C; return S_OK; }
    HRESULT STDMETHODCALLTYPE AddOverlayDirtyRect(LPRECT) override { lastSlot = 0x10; return S_OK; }
    HRESULT STDMETHODCALLTYPE Blt(LPRECT, IDirectDrawSurface7*, LPRECT, DWORD, bw::dx7::DDBLTFX*) override { lastSlot = 0x14; return S_OK; }
    HRESULT STDMETHODCALLTYPE BltBatch(bw::dx7::DDBLTBATCH*, DWORD, DWORD) override { lastSlot = 0x18; return S_OK; }
    HRESULT STDMETHODCALLTYPE BltFast(DWORD, DWORD, IDirectDrawSurface7*, LPRECT, DWORD) override { lastSlot = 0x1C; return S_OK; }
    HRESULT STDMETHODCALLTYPE DeleteAttachedSurface(DWORD, IDirectDrawSurface7*) override { lastSlot = 0x20; return S_OK; }
    HRESULT STDMETHODCALLTYPE EnumAttachedSurfaces(LPVOID, bw::dx7::LPDDENUMSURFACESCALLBACK7) override { lastSlot = 0x24; return S_OK; }
    HRESULT STDMETHODCALLTYPE EnumOverlayZOrders(DWORD, LPVOID, bw::dx7::LPDDENUMSURFACESCALLBACK7) override { lastSlot = 0x28; return S_OK; }
    HRESULT STDMETHODCALLTYPE Flip(IDirectDrawSurface7*, DWORD) override { lastSlot = 0x2C; return S_OK; }
    HRESULT STDMETHODCALLTYPE GetAttachedSurface(bw::dx7::DDSCAPS2*, IDirectDrawSurface7**) override { lastSlot = 0x30; return S_OK; }
    HRESULT STDMETHODCALLTYPE GetBltStatus(DWORD) override { lastSlot = 0x34; return S_OK; }
    HRESULT STDMETHODCALLTYPE GetCaps(bw::dx7::DDSCAPS2*) override { lastSlot = 0x38; return S_OK; }
    HRESULT STDMETHODCALLTYPE GetClipper(bw::dx7::IDirectDrawClipper**) override { lastSlot = 0x3C; return S_OK; }
    HRESULT STDMETHODCALLTYPE GetColorKey(DWORD, bw::dx7::DDCOLORKEY*) override { lastSlot = 0x40; return S_OK; }
    HRESULT STDMETHODCALLTYPE GetDC(HDC*) override { lastSlot = 0x44; return S_OK; }
    HRESULT STDMETHODCALLTYPE GetFlipStatus(DWORD) override { lastSlot = 0x48; return S_OK; }
    HRESULT STDMETHODCALLTYPE GetOverlayPosition(LPLONG, LPLONG) override { lastSlot = 0x4C; return S_OK; }
    HRESULT STDMETHODCALLTYPE GetPalette(bw::dx7::IDirectDrawPalette**) override { lastSlot = 0x50; return S_OK; }
    HRESULT STDMETHODCALLTYPE GetPixelFormat(bw::dx7::DDPIXELFORMAT*) override { lastSlot = 0x54; return S_OK; }
    HRESULT STDMETHODCALLTYPE GetSurfaceDesc(bw::dx7::DDSURFACEDESC2*) override { lastSlot = 0x58; return S_OK; }
    HRESULT STDMETHODCALLTYPE Initialize(bw::dx7::IDirectDraw*, bw::dx7::DDSURFACEDESC2*) override { lastSlot = 0x5C; return S_OK; }
    HRESULT STDMETHODCALLTYPE IsLost() override { lastSlot = 0x60; return S_OK; }
    HRESULT STDMETHODCALLTYPE Lock(LPRECT, bw::dx7::DDSURFACEDESC2*, DWORD, HANDLE) override { lastSlot = 0x64; return S_OK; }
    HRESULT STDMETHODCALLTYPE ReleaseDC(HDC) override { lastSlot = 0x68; return S_OK; }
    HRESULT STDMETHODCALLTYPE Restore() override { lastSlot = 0x6C; return S_OK; }
    HRESULT STDMETHODCALLTYPE SetClipper(bw::dx7::IDirectDrawClipper*) override { lastSlot = 0x70; return S_OK; }
    HRESULT STDMETHODCALLTYPE SetColorKey(DWORD, bw::dx7::DDCOLORKEY*) override { lastSlot = 0x74; return S_OK; }
    HRESULT STDMETHODCALLTYPE SetOverlayPosition(LONG, LONG) override { lastSlot = 0x78; return S_OK; }
    HRESULT STDMETHODCALLTYPE SetPalette(bw::dx7::IDirectDrawPalette*) override { lastSlot = 0x7C; return S_OK; }
    HRESULT STDMETHODCALLTYPE Unlock(LPRECT) override { lastSlot = 0x80; return S_OK; }
    HRESULT STDMETHODCALLTYPE UpdateOverlay(LPRECT, IDirectDrawSurface7*, LPRECT, DWORD, bw::dx7::DDOVERLAYFX*) override { lastSlot = 0x84; return S_OK; }
    HRESULT STDMETHODCALLTYPE UpdateOverlayDisplay(DWORD) override { lastSlot = 0x88; return S_OK; }
    HRESULT STDMETHODCALLTYPE UpdateOverlayZOrder(DWORD, IDirectDrawSurface7*) override { lastSlot = 0x8C; return S_OK; }
    HRESULT STDMETHODCALLTYPE GetDDInterface(LPVOID*) override { lastSlot = 0x90; return S_OK; }
    HRESULT STDMETHODCALLTYPE PageLock(DWORD) override { lastSlot = 0x94; return S_OK; }
    HRESULT STDMETHODCALLTYPE PageUnlock(DWORD) override { lastSlot = 0x98; return S_OK; }
    HRESULT STDMETHODCALLTYPE SetSurfaceDesc(bw::dx7::DDSURFACEDESC2*, DWORD) override { lastSlot = 0x9C; return S_OK; }
    HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID, LPVOID, DWORD, DWORD) override { lastSlot = 0xA0; return S_OK; }
    HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID, LPVOID, LPDWORD) override { lastSlot = 0xA4; return S_OK; }
    HRESULT STDMETHODCALLTYPE FreePrivateData(REFGUID) override { lastSlot = 0xA8; return S_OK; }
    HRESULT STDMETHODCALLTYPE GetUniquenessValue(LPDWORD) override { lastSlot = 0xAC; return S_OK; }
    HRESULT STDMETHODCALLTYPE ChangeUniquenessValue() override { lastSlot = 0xB0; return S_OK; }
    HRESULT STDMETHODCALLTYPE SetPriority(DWORD) override { lastSlot = 0xB4; return S_OK; }
    HRESULT STDMETHODCALLTYPE GetPriority(LPDWORD) override { lastSlot = 0xB8; return S_OK; }
    HRESULT STDMETHODCALLTYPE SetLOD(DWORD) override { lastSlot = 0xBC; return S_OK; }
    HRESULT STDMETHODCALLTYPE GetLOD(LPDWORD) override { lastSlot = 0xC0; return S_OK; }
};

struct MockD3D7 final : public bw::dx7::IDirect3D7 {
    int lastSlot = -1;
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID, void**) override { lastSlot = 0x00; return S_OK; }
    ULONG STDMETHODCALLTYPE AddRef() override { lastSlot = 0x04; return 1; }
    ULONG STDMETHODCALLTYPE Release() override { lastSlot = 0x08; return 1; }
    HRESULT STDMETHODCALLTYPE EnumDevices(bw::dx7::LPD3DENUMDEVICESCALLBACK7, LPVOID) override { lastSlot = 0x0C; return S_OK; }
    HRESULT STDMETHODCALLTYPE CreateDevice(REFCLSID, bw::dx7::IDirectDrawSurface7*, bw::dx7::IDirect3DDevice7**) override { lastSlot = 0x10; return S_OK; }
    HRESULT STDMETHODCALLTYPE CreateVertexBuffer(bw::dx7::D3DVERTEXBUFFERDESC*, bw::dx7::IDirect3DVertexBuffer7**, DWORD) override { lastSlot = 0x14; return S_OK; }
    HRESULT STDMETHODCALLTYPE EnumZBufferFormats(REFCLSID, bw::dx7::LPD3DENUMPIXELFORMATSCALLBACK, LPVOID) override { lastSlot = 0x18; return S_OK; }
    HRESULT STDMETHODCALLTYPE EvictManagedTextures() override { lastSlot = 0x1C; return S_OK; }
};

struct MockD3DDevice7 final : public bw::dx7::IDirect3DDevice7 {
    int lastSlot = -1;
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID, void**) override { lastSlot = 0x00; return S_OK; }
    ULONG STDMETHODCALLTYPE AddRef() override { lastSlot = 0x04; return 1; }
    ULONG STDMETHODCALLTYPE Release() override { lastSlot = 0x08; return 1; }
    HRESULT STDMETHODCALLTYPE GetCaps(bw::dx7::D3DDEVICEDESC7*) override { lastSlot = 0x0C; return S_OK; }
    HRESULT STDMETHODCALLTYPE EnumTextureFormats(bw::dx7::LPD3DENUMPIXELFORMATSCALLBACK, LPVOID) override { lastSlot = 0x10; return S_OK; }
    HRESULT STDMETHODCALLTYPE BeginScene() override { lastSlot = 0x14; return S_OK; }
    HRESULT STDMETHODCALLTYPE EndScene() override { lastSlot = 0x18; return S_OK; }
    HRESULT STDMETHODCALLTYPE GetDirect3D(bw::dx7::IDirect3D7**) override { lastSlot = 0x1C; return S_OK; }
    HRESULT STDMETHODCALLTYPE SetRenderTarget(bw::dx7::IDirectDrawSurface7*, DWORD) override { lastSlot = 0x20; return S_OK; }
    HRESULT STDMETHODCALLTYPE GetRenderTarget(bw::dx7::IDirectDrawSurface7**) override { lastSlot = 0x24; return S_OK; }
    HRESULT STDMETHODCALLTYPE Clear(DWORD, bw::dx7::D3DRECT*, DWORD, DWORD, float, DWORD) override { lastSlot = 0x28; return S_OK; }
    HRESULT STDMETHODCALLTYPE SetTransform(DWORD, bw::dx7::D3DMATRIX*) override { lastSlot = 0x2C; return S_OK; }
    HRESULT STDMETHODCALLTYPE GetTransform(DWORD, bw::dx7::D3DMATRIX*) override { lastSlot = 0x30; return S_OK; }
    HRESULT STDMETHODCALLTYPE SetViewport(bw::dx7::D3DVIEWPORT7*) override { lastSlot = 0x34; return S_OK; }
    HRESULT STDMETHODCALLTYPE MultiplyTransform(DWORD, bw::dx7::D3DMATRIX*) override { lastSlot = 0x38; return S_OK; }
    HRESULT STDMETHODCALLTYPE GetViewport(bw::dx7::D3DVIEWPORT7*) override { lastSlot = 0x3C; return S_OK; }
    HRESULT STDMETHODCALLTYPE SetMaterial(bw::dx7::D3DMATERIAL7*) override { lastSlot = 0x40; return S_OK; }
    HRESULT STDMETHODCALLTYPE GetMaterial(bw::dx7::D3DMATERIAL7*) override { lastSlot = 0x44; return S_OK; }
    HRESULT STDMETHODCALLTYPE SetLight(DWORD, bw::dx7::D3DLIGHT7*) override { lastSlot = 0x48; return S_OK; }
    HRESULT STDMETHODCALLTYPE GetLight(DWORD, bw::dx7::D3DLIGHT7*) override { lastSlot = 0x4C; return S_OK; }
    HRESULT STDMETHODCALLTYPE SetRenderState(DWORD, DWORD) override { lastSlot = 0x50; return S_OK; }
    HRESULT STDMETHODCALLTYPE GetRenderState(DWORD, LPDWORD) override { lastSlot = 0x54; return S_OK; }
    HRESULT STDMETHODCALLTYPE BeginStateBlock() override { lastSlot = 0x58; return S_OK; }
    HRESULT STDMETHODCALLTYPE EndStateBlock(LPDWORD) override { lastSlot = 0x5C; return S_OK; }
    HRESULT STDMETHODCALLTYPE PreLoad(bw::dx7::IDirectDrawSurface7*) override { lastSlot = 0x60; return S_OK; }
    HRESULT STDMETHODCALLTYPE DrawPrimitive(DWORD, DWORD, LPVOID, DWORD, DWORD) override { lastSlot = 0x64; return S_OK; }
    HRESULT STDMETHODCALLTYPE DrawIndexedPrimitive(DWORD, DWORD, LPVOID, DWORD, LPWORD, DWORD, DWORD) override { lastSlot = 0x68; return S_OK; }
    HRESULT STDMETHODCALLTYPE SetClipStatus(bw::dx7::D3DCLIPSTATUS*) override { lastSlot = 0x6C; return S_OK; }
    HRESULT STDMETHODCALLTYPE GetClipStatus(bw::dx7::D3DCLIPSTATUS*) override { lastSlot = 0x70; return S_OK; }
    HRESULT STDMETHODCALLTYPE DrawPrimitiveStrided(DWORD, DWORD, bw::dx7::D3DDRAWPRIMITIVESTRIDEDDATA*, DWORD, DWORD) override { lastSlot = 0x74; return S_OK; }
    HRESULT STDMETHODCALLTYPE DrawIndexedPrimitiveStrided(DWORD, DWORD, bw::dx7::D3DDRAWPRIMITIVESTRIDEDDATA*, DWORD, LPWORD, DWORD, DWORD) override { lastSlot = 0x78; return S_OK; }
    HRESULT STDMETHODCALLTYPE DrawPrimitiveVB(DWORD, bw::dx7::IDirect3DVertexBuffer7*, DWORD, DWORD, DWORD) override { lastSlot = 0x7C; return S_OK; }
    HRESULT STDMETHODCALLTYPE DrawIndexedPrimitiveVB(DWORD, bw::dx7::IDirect3DVertexBuffer7*, DWORD, DWORD, LPWORD, DWORD, DWORD) override { lastSlot = 0x80; return S_OK; }
    HRESULT STDMETHODCALLTYPE ComputeSphereVisibility(bw::dx7::D3DVECTOR*, float*, DWORD, DWORD, LPDWORD) override { lastSlot = 0x84; return S_OK; }
    HRESULT STDMETHODCALLTYPE GetTexture(DWORD, bw::dx7::IDirectDrawSurface7**) override { lastSlot = 0x88; return S_OK; }
    HRESULT STDMETHODCALLTYPE SetTexture(DWORD, bw::dx7::IDirectDrawSurface7*) override { lastSlot = 0x8C; return S_OK; }
    HRESULT STDMETHODCALLTYPE GetTextureStageState(DWORD, DWORD, LPDWORD) override { lastSlot = 0x90; return S_OK; }
    HRESULT STDMETHODCALLTYPE SetTextureStageState(DWORD, DWORD, DWORD) override { lastSlot = 0x94; return S_OK; }
    HRESULT STDMETHODCALLTYPE ValidateDevice(LPDWORD) override { lastSlot = 0x98; return S_OK; }
    HRESULT STDMETHODCALLTYPE ApplyStateBlock(DWORD) override { lastSlot = 0x9C; return S_OK; }
    HRESULT STDMETHODCALLTYPE CaptureStateBlock(DWORD) override { lastSlot = 0xA0; return S_OK; }
    HRESULT STDMETHODCALLTYPE DeleteStateBlock(DWORD) override { lastSlot = 0xA4; return S_OK; }
    HRESULT STDMETHODCALLTYPE CreateStateBlock(DWORD, LPDWORD) override { lastSlot = 0xA8; return S_OK; }
    HRESULT STDMETHODCALLTYPE Load(bw::dx7::IDirectDrawSurface7*, LPPOINT, bw::dx7::IDirectDrawSurface7*, LPRECT, DWORD) override { lastSlot = 0xAC; return S_OK; }
    HRESULT STDMETHODCALLTYPE LightEnable(DWORD, BOOL) override { lastSlot = 0xB0; return S_OK; }
    HRESULT STDMETHODCALLTYPE GetLightEnable(DWORD, BOOL*) override { lastSlot = 0xB4; return S_OK; }
    HRESULT STDMETHODCALLTYPE SetClipPlane(DWORD, float*) override { lastSlot = 0xB8; return S_OK; }
    HRESULT STDMETHODCALLTYPE GetClipPlane(DWORD, float*) override { lastSlot = 0xBC; return S_OK; }
    HRESULT STDMETHODCALLTYPE GetInfo(DWORD, LPVOID, DWORD) override { lastSlot = 0xC0; return S_OK; }
};

struct MockVB7 final : public bw::dx7::IDirect3DVertexBuffer7 {
    int lastSlot = -1;
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID, void**) override { lastSlot = 0x00; return S_OK; }
    ULONG STDMETHODCALLTYPE AddRef() override { lastSlot = 0x04; return 1; }
    ULONG STDMETHODCALLTYPE Release() override { lastSlot = 0x08; return 1; }
    HRESULT STDMETHODCALLTYPE Lock(DWORD, LPVOID*, LPDWORD) override { lastSlot = 0x0C; return S_OK; }
    HRESULT STDMETHODCALLTYPE Unlock() override { lastSlot = 0x10; return S_OK; }
    HRESULT STDMETHODCALLTYPE ProcessVertices(DWORD, DWORD, DWORD, IDirect3DVertexBuffer7*, DWORD, bw::dx7::IDirect3DDevice7*, DWORD) override { lastSlot = 0x14; return S_OK; }
    HRESULT STDMETHODCALLTYPE GetVertexBufferDesc(bw::dx7::D3DVERTEXBUFFERDESC*) override { lastSlot = 0x18; return S_OK; }
    HRESULT STDMETHODCALLTYPE Optimize(bw::dx7::IDirect3DDevice7*, DWORD) override { lastSlot = 0x1C; return S_OK; }
    HRESULT STDMETHODCALLTYPE ProcessVerticesStrided(DWORD, DWORD, DWORD, bw::dx7::D3DDRAWPRIMITIVESTRIDEDDATA*, DWORD, bw::dx7::IDirect3DDevice7*, DWORD) override { lastSlot = 0x20; return S_OK; }
};

void TestComVtableLayouts() {
    // Verify IDirectDraw7 critical slots directly on live Dx7DirectDraw instance.
    bw::dx7::IDirectDraw7* dd7 = nullptr;
    EXPECT(SUCCEEDED(bw::dx7::CreateDirectDrawEx(nullptr, reinterpret_cast<void**>(&dd7), bw::dx7::kIID_IDirectDraw7, nullptr)));
    EXPECT(dd7 != nullptr);
    if (dd7) {
        using TestCoopFn = HRESULT(STDMETHODCALLTYPE*)(bw::dx7::IDirectDraw7*);
        using RestoreAllFn = HRESULT(STDMETHODCALLTYPE*)(bw::dx7::IDirectDraw7*);
        using GetDevIdFn = HRESULT(STDMETHODCALLTYPE*)(bw::dx7::IDirectDraw7*, bw::dx7::DDDEVICEIDENTIFIER2*, DWORD);
        using GetDispFn = HRESULT(STDMETHODCALLTYPE*)(bw::dx7::IDirectDraw7*, bw::dx7::DDSURFACEDESC2*);
        using SetCoopFn = HRESULT(STDMETHODCALLTYPE*)(bw::dx7::IDirectDraw7*, HWND, DWORD);

        EXPECT(GetVtableSlot<RestoreAllFn>(dd7, 0x64)(dd7) == bw::dx7::kDD_OK);
        EXPECT(GetVtableSlot<TestCoopFn>(dd7, 0x68)(dd7) == bw::dx7::kDD_OK);

        bw::dx7::DDDEVICEIDENTIFIER2 devId{};
        EXPECT(GetVtableSlot<GetDevIdFn>(dd7, 0x6C)(dd7, &devId, 0) == bw::dx7::kDD_OK);
        EXPECT(std::strcmp(devId.szDriver, "ddraw.dll") == 0);

        bw::dx7::DDSURFACEDESC2 dm{};
        dm.dwSize = sizeof(dm);
        EXPECT(GetVtableSlot<GetDispFn>(dd7, 0x30)(dd7, &dm) == bw::dx7::kDD_OK);
        EXPECT(dm.dwWidth > 0 && dm.dwHeight > 0);

        EXPECT(GetVtableSlot<SetCoopFn>(dd7, 0x50)(dd7, nullptr, bw::dx7::kDDSCL_NORMAL) == bw::dx7::kDD_OK);
        dd7->Release();
    }

    // Verify IDirectDrawClipper::SetHWnd at +0x20.
    bw::dx7::Dx7Clipper* clipper = new bw::dx7::Dx7Clipper();
    bw::dx7::IDirectDrawClipper* clipperIface = clipper;
    using SetHWndFn = HRESULT(STDMETHODCALLTYPE*)(bw::dx7::IDirectDrawClipper*, DWORD, HWND);
    const HWND fakeHwnd = reinterpret_cast<HWND>(static_cast<uintptr_t>(0x12345678u));
    EXPECT(GetVtableSlot<SetHWndFn>(clipperIface, 0x20)(clipperIface, 0, fakeHwnd) == bw::dx7::kDD_OK);
    HWND queriedHwnd = nullptr;
    EXPECT(clipperIface->GetHWnd(&queriedHwnd) == bw::dx7::kDD_OK && queriedHwnd == fakeHwnd);
    clipperIface->Release();

    // Verify IDirectDrawSurface7 vtable offsets (+0x14 Blt, +0x2C Flip, +0x64 Lock, +0x80 Unlock, +0x94 PageLock, +0xA4 GetPrivateData).
    MockSurface7 surf;
    bw::dx7::IDirectDrawSurface7* s = &surf;
    using BltFn = HRESULT(STDMETHODCALLTYPE*)(bw::dx7::IDirectDrawSurface7*, LPRECT, bw::dx7::IDirectDrawSurface7*, LPRECT, DWORD, bw::dx7::DDBLTFX*);
    using FlipFn = HRESULT(STDMETHODCALLTYPE*)(bw::dx7::IDirectDrawSurface7*, bw::dx7::IDirectDrawSurface7*, DWORD);
    using LockFn = HRESULT(STDMETHODCALLTYPE*)(bw::dx7::IDirectDrawSurface7*, LPRECT, bw::dx7::DDSURFACEDESC2*, DWORD, HANDLE);
    using UnlockFn = HRESULT(STDMETHODCALLTYPE*)(bw::dx7::IDirectDrawSurface7*, LPRECT);
    using PageLockFn = HRESULT(STDMETHODCALLTYPE*)(bw::dx7::IDirectDrawSurface7*, DWORD);
    using GetPrivFn = HRESULT(STDMETHODCALLTYPE*)(bw::dx7::IDirectDrawSurface7*, REFGUID, LPVOID, LPDWORD);

    GetVtableSlot<BltFn>(s, 0x14)(s, nullptr, nullptr, nullptr, 0, nullptr);
    EXPECT(surf.lastSlot == 0x14);
    GetVtableSlot<FlipFn>(s, 0x2C)(s, nullptr, 0);
    EXPECT(surf.lastSlot == 0x2C);
    GetVtableSlot<LockFn>(s, 0x64)(s, nullptr, nullptr, 0, nullptr);
    EXPECT(surf.lastSlot == 0x64);
    GetVtableSlot<UnlockFn>(s, 0x80)(s, nullptr);
    EXPECT(surf.lastSlot == 0x80);
    GetVtableSlot<PageLockFn>(s, 0x94)(s, 0);
    EXPECT(surf.lastSlot == 0x94);
    GetVtableSlot<GetPrivFn>(s, 0xA4)(s, bw::dx7::kIID_IUnknown, nullptr, nullptr);
    EXPECT(surf.lastSlot == 0xA4);

    // Verify IDirect3D7 vtable offsets (+0x0C EnumDevices, +0x14 CreateVertexBuffer, +0x1C EvictManagedTextures).
    MockD3D7 d3d;
    bw::dx7::IDirect3D7* d3dPtr = &d3d;
    using EnumDevFn = HRESULT(STDMETHODCALLTYPE*)(bw::dx7::IDirect3D7*, bw::dx7::LPD3DENUMDEVICESCALLBACK7, LPVOID);
    using CreateVbFn = HRESULT(STDMETHODCALLTYPE*)(bw::dx7::IDirect3D7*, bw::dx7::D3DVERTEXBUFFERDESC*, bw::dx7::IDirect3DVertexBuffer7**, DWORD);
    using EvictFn = HRESULT(STDMETHODCALLTYPE*)(bw::dx7::IDirect3D7*);
    GetVtableSlot<EnumDevFn>(d3dPtr, 0x0C)(d3dPtr, nullptr, nullptr);
    EXPECT(d3d.lastSlot == 0x0C);
    GetVtableSlot<CreateVbFn>(d3dPtr, 0x14)(d3dPtr, nullptr, nullptr, 0);
    EXPECT(d3d.lastSlot == 0x14);
    GetVtableSlot<EvictFn>(d3dPtr, 0x1C)(d3dPtr);
    EXPECT(d3d.lastSlot == 0x1C);

    // Verify IDirect3DDevice7 vtable offsets (+0x14 BeginScene, +0x20 SetRenderTarget, +0x50 SetRenderState, +0x80 DrawIndexedPrimitiveVB, +0x9C ApplyStateBlock, +0xB0 LightEnable).
    MockD3DDevice7 dev;
    bw::dx7::IDirect3DDevice7* devPtr = &dev;
    using VoidDevFn = HRESULT(STDMETHODCALLTYPE*)(bw::dx7::IDirect3DDevice7*);
    using SetRtFn = HRESULT(STDMETHODCALLTYPE*)(bw::dx7::IDirect3DDevice7*, bw::dx7::IDirectDrawSurface7*, DWORD);
    using SetRsFn = HRESULT(STDMETHODCALLTYPE*)(bw::dx7::IDirect3DDevice7*, DWORD, DWORD);
    using DipVbFn = HRESULT(STDMETHODCALLTYPE*)(bw::dx7::IDirect3DDevice7*, DWORD, bw::dx7::IDirect3DVertexBuffer7*, DWORD, DWORD, LPWORD, DWORD, DWORD);
    using ApplySbFn = HRESULT(STDMETHODCALLTYPE*)(bw::dx7::IDirect3DDevice7*, DWORD);
    using LightEnFn = HRESULT(STDMETHODCALLTYPE*)(bw::dx7::IDirect3DDevice7*, DWORD, BOOL);

    GetVtableSlot<VoidDevFn>(devPtr, 0x14)(devPtr);
    EXPECT(dev.lastSlot == 0x14);
    GetVtableSlot<SetRtFn>(devPtr, 0x20)(devPtr, nullptr, 0);
    EXPECT(dev.lastSlot == 0x20);
    GetVtableSlot<SetRsFn>(devPtr, 0x50)(devPtr, 0, 0);
    EXPECT(dev.lastSlot == 0x50);
    GetVtableSlot<DipVbFn>(devPtr, 0x80)(devPtr, 0, nullptr, 0, 0, nullptr, 0, 0);
    EXPECT(dev.lastSlot == 0x80);
    GetVtableSlot<ApplySbFn>(devPtr, 0x9C)(devPtr, 0);
    EXPECT(dev.lastSlot == 0x9C);
    GetVtableSlot<LightEnFn>(devPtr, 0xB0)(devPtr, 0, TRUE);
    EXPECT(dev.lastSlot == 0xB0);

    // Verify IDirect3DVertexBuffer7 vtable offsets (+0x0C Lock, +0x10 Unlock, +0x14 ProcessVertices).
    MockVB7 vb;
    bw::dx7::IDirect3DVertexBuffer7* vbPtr = &vb;
    using VbLockFn = HRESULT(STDMETHODCALLTYPE*)(bw::dx7::IDirect3DVertexBuffer7*, DWORD, LPVOID*, LPDWORD);
    using VbUnlockFn = HRESULT(STDMETHODCALLTYPE*)(bw::dx7::IDirect3DVertexBuffer7*);
    using VbProcFn = HRESULT(STDMETHODCALLTYPE*)(bw::dx7::IDirect3DVertexBuffer7*, DWORD, DWORD, DWORD, bw::dx7::IDirect3DVertexBuffer7*, DWORD, bw::dx7::IDirect3DDevice7*, DWORD);

    GetVtableSlot<VbLockFn>(vbPtr, 0x0C)(vbPtr, 0, nullptr, nullptr);
    EXPECT(vb.lastSlot == 0x0C);
    GetVtableSlot<VbUnlockFn>(vbPtr, 0x10)(vbPtr);
    EXPECT(vb.lastSlot == 0x10);
    GetVtableSlot<VbProcFn>(vbPtr, 0x14)(vbPtr, 0, 0, 0, nullptr, 0, nullptr, 0);
    EXPECT(vb.lastSlot == 0x14);
}

// ---------------------------------------------------------------------------
// DirectXVersionCheck Probe Sequence (soa.exe 0x64EC9D..0x64EF3D)
// ---------------------------------------------------------------------------

void TestDirectXVersionCheckSequence() {
    bw::dx7::IDirectDraw* dd1 = nullptr;
    EXPECT(bw::dx7::CreateDirectDraw(nullptr, &dd1, nullptr) == bw::dx7::kDD_OK);
    EXPECT(dd1 != nullptr);
    if (!dd1) return;

    // Step 1: QI for IDirectDraw2 (0x64ED2F -> DX2).
    bw::dx7::IDirectDraw2* dd2 = nullptr;
    EXPECT(dd1->QueryInterface(bw::dx7::kIID_IDirectDraw2, reinterpret_cast<void**>(&dd2)) == bw::dx7::kDD_OK);
    EXPECT(dd2 != nullptr);

    // COM identity rule: QI(IUnknown) from both interfaces yields the same canonical pointer.
    IUnknown* unk1 = nullptr;
    IUnknown* unk2 = nullptr;
    EXPECT(dd1->QueryInterface(bw::dx7::kIID_IUnknown, reinterpret_cast<void**>(&unk1)) == S_OK);
    EXPECT(dd2->QueryInterface(bw::dx7::kIID_IUnknown, reinterpret_cast<void**>(&unk2)) == S_OK);
    EXPECT(unk1 != nullptr && unk1 == unk2);
    if (unk1) unk1->Release();
    if (unk2) unk2->Release();

    // Step 2: SetCooperativeLevel(NULL, DDSCL_NORMAL) (0x64EDD7).
    EXPECT(dd1->SetCooperativeLevel(nullptr, bw::dx7::kDDSCL_NORMAL) == bw::dx7::kDD_OK);

    // Step 3: Legacy CreateSurface with DDSURFACEDESC.dwSize == 0x6C (0x64EE33).
    bw::dx7::DDSURFACEDESC badDesc{};
    badDesc.dwSize = sizeof(bw::dx7::DDSURFACEDESC2); // Wrong size for legacy DD1
    bw::dx7::IDirectDrawSurface* badSurf = nullptr;
    EXPECT(dd1->CreateSurface(&badDesc, &badSurf, nullptr) == bw::dx7::kDDERR_INVALIDPARAMS);
    EXPECT(badSurf == nullptr);

    bw::dx7::DDSURFACEDESC ddsd{};
    ddsd.dwSize = sizeof(bw::dx7::DDSURFACEDESC);
    ddsd.dwFlags = bw::dx7::kDDSD_CAPS;
    ddsd.ddsCaps.dwCaps = bw::dx7::kDDSCAPS_PRIMARYSURFACE;
    bw::dx7::IDirectDrawSurface* surf1 = nullptr;
    EXPECT(dd1->CreateSurface(&ddsd, &surf1, nullptr) == bw::dx7::kDD_OK);
    EXPECT(surf1 != nullptr);

    if (surf1) {
        // Step 4: QI returned legacy surface for IDirectDrawSurface3 (DX5) and IDirectDrawSurface4 (DX6).
        IUnknown* surf3 = nullptr;
        IUnknown* surf4 = nullptr;
        EXPECT(surf1->QueryInterface(bw::dx7::kIID_IDirectDrawSurface3, reinterpret_cast<void**>(&surf3)) == bw::dx7::kDD_OK);
        EXPECT(surf3 != nullptr);
        EXPECT(surf1->QueryInterface(bw::dx7::kIID_IDirectDrawSurface4, reinterpret_cast<void**>(&surf4)) == bw::dx7::kDD_OK);
        EXPECT(surf4 != nullptr);

        // Verify GetSurfaceDesc round-trip on probe surface.
        bw::dx7::DDSURFACEDESC queried{};
        queried.dwSize = sizeof(queried);
        EXPECT(surf1->GetSurfaceDesc(&queried) == bw::dx7::kDD_OK);
        EXPECT(queried.ddsCaps.dwCaps == bw::dx7::kDDSCAPS_PRIMARYSURFACE);

        if (surf4) EXPECT(surf4->Release() == 2);
        if (surf3) EXPECT(surf3->Release() == 1);
        EXPECT(surf1->Release() == 0);
    }

    if (dd2) EXPECT(dd2->Release() == 1);
    EXPECT(dd1->Release() == 0);

    // Step 5: DirectDrawCreateEx(NULL, &dd7, IID_IDirectDraw7, NULL) (0x64EF35 -> DX7 = 0x700).
    void* badDd7 = nullptr;
    EXPECT(bw::dx7::CreateDirectDrawEx(nullptr, &badDd7, bw::dx7::kIID_IDirectDraw2, nullptr) == bw::dx7::kDDERR_INVALIDPARAMS);
    EXPECT(badDd7 == nullptr);

    bw::dx7::IDirectDraw7* dd7 = nullptr;
    EXPECT(bw::dx7::CreateDirectDrawEx(nullptr, reinterpret_cast<void**>(&dd7), bw::dx7::kIID_IDirectDraw7, nullptr) == bw::dx7::kDD_OK);
    EXPECT(dd7 != nullptr);
    if (dd7) {
        // Multimedia/Bink path (0x6CFC7E): QI(IDirectDraw) from IDirectDraw7.
        bw::dx7::IDirectDraw* binkDd1 = nullptr;
        EXPECT(dd7->QueryInterface(bw::dx7::kIID_IDirectDraw, reinterpret_cast<void**>(&binkDd1)) == bw::dx7::kDD_OK);
        EXPECT(binkDd1 != nullptr);
        if (binkDd1) EXPECT(binkDd1->Release() == 1);
        EXPECT(dd7->Release() == 0);
    }
}

// ---------------------------------------------------------------------------
// DirectDrawEnumerateExA
// ---------------------------------------------------------------------------

struct EnumDeviceCapture {
    int count = 0;
    bool sawNullPrimaryGuid = false;
    std::string description;
    std::string driverName;
};

BOOL WINAPI CaptureDeviceCallback(
    GUID* lpGUID,
    LPSTR lpDriverDescription,
    LPSTR lpDriverName,
    LPVOID lpContext,
    HMONITOR /*hm*/
) {
    auto* cap = static_cast<EnumDeviceCapture*>(lpContext);
    ++cap->count;
    if (lpGUID == nullptr) {
        cap->sawNullPrimaryGuid = true;
    }
    if (lpDriverDescription) cap->description = lpDriverDescription;
    if (lpDriverName) cap->driverName = lpDriverName;
    return static_cast<BOOL>(bw::dx7::kDDENUMRET_OK);
}

void TestDirectDrawEnumerateExA() {
    EXPECT(bw::dx7::EnumerateDirectDrawExA(nullptr, nullptr, 7) == bw::dx7::kDDERR_INVALIDPARAMS);

    EnumDeviceCapture cap{};
    EXPECT(bw::dx7::EnumerateDirectDrawExA(&CaptureDeviceCallback, &cap, 7) == bw::dx7::kDD_OK);
    EXPECT(cap.count >= 1);
    EXPECT(cap.sawNullPrimaryGuid);
    EXPECT(!cap.description.empty());
    EXPECT(!cap.driverName.empty());
    EXPECT(!ContainsEmDash(cap.description));
    EXPECT(!ContainsEmDash(cap.driverName));
}

// ---------------------------------------------------------------------------
// EnumDisplayModes, GetCaps, GetDisplayMode, GetDeviceIdentifier,
// GetAvailableVidMem, SetDisplayMode, SetCooperativeLevel, CreateClipper
// ---------------------------------------------------------------------------

struct ModeCapture {
    std::vector<bw::dx7::DDSURFACEDESC2> modes;
    int cancelAfter = 0;
};

HRESULT WINAPI CaptureModeCallback2(bw::dx7::DDSURFACEDESC2* desc, LPVOID ctx) {
    auto* cap = static_cast<ModeCapture*>(ctx);
    cap->modes.push_back(*desc);
    if (cap->cancelAfter > 0 && static_cast<int>(cap->modes.size()) >= cap->cancelAfter) {
        return static_cast<HRESULT>(bw::dx7::kDDENUMRET_CANCEL);
    }
    return static_cast<HRESULT>(bw::dx7::kDDENUMRET_OK);
}

HRESULT WINAPI CaptureModeCallbackLegacy(bw::dx7::DDSURFACEDESC* desc, LPVOID ctx) {
    auto* count = static_cast<int*>(ctx);
    if (desc && desc->dwSize == sizeof(bw::dx7::DDSURFACEDESC)) {
        ++(*count);
    }
    return static_cast<HRESULT>(bw::dx7::kDDENUMRET_OK);
}

bool HasMode(const std::vector<bw::dx7::DDSURFACEDESC2>& modes, DWORD w, DWORD h, DWORD bpp) {
    return std::any_of(modes.begin(), modes.end(), [&](const bw::dx7::DDSURFACEDESC2& m) {
        return m.dwWidth == w && m.dwHeight == h && m.ddpfPixelFormat.dwRGBBitCount == bpp;
    });
}

void TestDirectDraw7Methods() {
    bw::dx7::IDirectDraw7* dd7 = nullptr;
    EXPECT(bw::dx7::CreateDirectDrawEx(nullptr, reinterpret_cast<void**>(&dd7), bw::dx7::kIID_IDirectDraw7, nullptr) == bw::dx7::kDD_OK);
    if (!dd7) return;

    // 1. EnumDisplayModes validation + full set (4:3, 16:9, 16:10, 21:9 in 16-bit and 32-bit).
    EXPECT(dd7->EnumDisplayModes(0, nullptr, nullptr, nullptr) == bw::dx7::kDDERR_INVALIDPARAMS);
    bw::dx7::DDSURFACEDESC2 badFilter{};
    badFilter.dwSize = 16;
    ModeCapture cap{};
    EXPECT(dd7->EnumDisplayModes(0, &badFilter, &cap, &CaptureModeCallback2) == bw::dx7::kDDERR_INVALIDPARAMS);

    EXPECT(dd7->EnumDisplayModes(0, nullptr, &cap, &CaptureModeCallback2) == bw::dx7::kDD_OK);
    EXPECT(HasMode(cap.modes, 800, 600, 16));
    EXPECT(HasMode(cap.modes, 800, 600, 32));
    EXPECT(HasMode(cap.modes, 1024, 768, 16));
    EXPECT(HasMode(cap.modes, 1024, 768, 32));
    EXPECT(HasMode(cap.modes, 1920, 1080, 16));
    EXPECT(HasMode(cap.modes, 1920, 1080, 32));
    EXPECT(HasMode(cap.modes, 1920, 1200, 32));
    EXPECT(HasMode(cap.modes, 2560, 1080, 32));

    // Refresh-rate enumeration.
    ModeCapture refreshCap{};
    EXPECT(dd7->EnumDisplayModes(bw::dx7::kDDEDM_REFRESHRATES, nullptr, &refreshCap, &CaptureModeCallback2) == bw::dx7::kDD_OK);
    EXPECT(!refreshCap.modes.empty());
    if (!refreshCap.modes.empty()) {
        EXPECT((refreshCap.modes[0].dwFlags & bw::dx7::kDDSD_REFRESHRATE) != 0);
        EXPECT(refreshCap.modes[0].dwRefreshRate >= 50u);
    }

    // Filtered enumeration.
    bw::dx7::DDSURFACEDESC2 filter{};
    filter.dwSize = sizeof(filter);
    filter.dwFlags = bw::dx7::kDDSD_WIDTH | bw::dx7::kDDSD_HEIGHT | bw::dx7::kDDSD_PIXELFORMAT;
    filter.dwWidth = 1920;
    filter.dwHeight = 1080;
    filter.ddpfPixelFormat.dwSize = sizeof(bw::dx7::DDPIXELFORMAT);
    filter.ddpfPixelFormat.dwRGBBitCount = 32;
    ModeCapture filtered{};
    EXPECT(dd7->EnumDisplayModes(0, &filter, &filtered, &CaptureModeCallback2) == bw::dx7::kDD_OK);
    EXPECT(filtered.modes.size() == 1);
    if (!filtered.modes.empty()) {
        EXPECT(filtered.modes[0].lPitch == 1920 * 4);
        EXPECT(filtered.modes[0].ddpfPixelFormat.dwRBitMask == 0x00FF0000u);
    }

    // Early cancel.
    ModeCapture cancelCap{};
    cancelCap.cancelAfter = 2;
    EXPECT(dd7->EnumDisplayModes(0, nullptr, &cancelCap, &CaptureModeCallback2) == bw::dx7::kDD_OK);
    EXPECT(cancelCap.modes.size() == 2);

    // Legacy IDirectDraw::EnumDisplayModes.
    bw::dx7::IDirectDraw* dd1 = nullptr;
    EXPECT(dd7->QueryInterface(bw::dx7::kIID_IDirectDraw, reinterpret_cast<void**>(&dd1)) == bw::dx7::kDD_OK);
    if (dd1) {
        int legacyCount = 0;
        EXPECT(dd1->EnumDisplayModes(0, nullptr, &legacyCount, &CaptureModeCallbackLegacy) == bw::dx7::kDD_OK);
        EXPECT(legacyCount >= 20);
        dd1->Release();
    }

    // 2. GetCaps (HAL + HEL).
    EXPECT(dd7->GetCaps(nullptr, nullptr) == bw::dx7::kDDERR_INVALIDPARAMS);
    bw::dx7::DDCAPS hal{};
    bw::dx7::DDCAPS hel{};
    hal.dwSize = sizeof(hal);
    hel.dwSize = sizeof(hel);
    EXPECT(dd7->GetCaps(&hal, &hel) == bw::dx7::kDD_OK);
    EXPECT((hal.dwCaps & bw::dx7::kDDCAPS_3D) != 0);
    EXPECT((hal.ddsCaps.dwCaps & bw::dx7::kDDSCAPS_3DDEVICE) != 0);
    EXPECT((hal.dwZBufferBitDepths & (bw::dx7::kDDBD_16 | bw::dx7::kDDBD_24 | bw::dx7::kDDBD_32)) != 0);
    EXPECT(static_cast<int32_t>(hal.dwVidMemTotal) > 0);
    EXPECT((hel.dwCaps & bw::dx7::kDDCAPS_BLT) != 0);

    // 3. GetDisplayMode + SetDisplayMode + RestoreDisplayMode.
    bw::dx7::DDSURFACEDESC2 mode{};
    mode.dwSize = sizeof(mode);
    EXPECT(dd7->GetDisplayMode(&mode) == bw::dx7::kDD_OK);
    EXPECT(mode.dwWidth > 0 && mode.dwHeight > 0);
    EXPECT(mode.ddpfPixelFormat.dwRGBBitCount == 16 || mode.ddpfPixelFormat.dwRGBBitCount == 32);

    EXPECT(dd7->SetDisplayMode(0, 0, 32, 60, 0) == bw::dx7::kDDERR_INVALIDMODE);
    EXPECT(dd7->SetDisplayMode(800, 600, 7, 60, 0) == bw::dx7::kDDERR_INVALIDMODE);
    EXPECT(dd7->SetDisplayMode(1920, 1080, 32, 60, 0) == bw::dx7::kDD_OK);
    mode = {};
    mode.dwSize = sizeof(mode);
    EXPECT(dd7->GetDisplayMode(&mode) == bw::dx7::kDD_OK);
    EXPECT(mode.dwWidth == 1920 && mode.dwHeight == 1080 && mode.lPitch == 1920 * 4);
    EXPECT(mode.ddpfPixelFormat.dwRGBBitCount == 32 && mode.ddpfPixelFormat.dwRBitMask == 0x00FF0000u);

    EXPECT(dd7->SetDisplayMode(800, 600, 16, 0, 0) == bw::dx7::kDD_OK);
    mode = {};
    mode.dwSize = sizeof(mode);
    EXPECT(dd7->GetDisplayMode(&mode) == bw::dx7::kDD_OK);
    EXPECT(mode.dwWidth == 800 && mode.dwHeight == 600 && mode.lPitch == 800 * 2);
    EXPECT(mode.ddpfPixelFormat.dwRGBBitCount == 16 && mode.ddpfPixelFormat.dwRBitMask == 0xF800u);
    EXPECT(dd7->RestoreDisplayMode() == bw::dx7::kDD_OK);

    // 4. GetDeviceIdentifier.
    EXPECT(dd7->GetDeviceIdentifier(nullptr, 0) == bw::dx7::kDDERR_INVALIDPARAMS);
    bw::dx7::DDDEVICEIDENTIFIER2 devId{};
    EXPECT(dd7->GetDeviceIdentifier(&devId, 0) == bw::dx7::kDD_OK);
    EXPECT(std::strcmp(devId.szDriver, "ddraw.dll") == 0);
    EXPECT(std::strlen(devId.szDescription) > 0);
    EXPECT(!ContainsEmDash(devId.szDescription));
    EXPECT(bw::dx7::GuidEquals(devId.guidDeviceIdentifier, bw::dx7::kBwPrimaryAdapterGuid));
    EXPECT(devId.liDriverVersion.QuadPart > 0);

    // 5. GetAvailableVidMem (matching soa.exe 0x61CFBE / 0x61CFFE).
    bw::dx7::DDSCAPS2 primaryCaps{};
    primaryCaps.dwCaps = bw::dx7::kDDSCAPS_PRIMARYSURFACE;
    DWORD total = 0, freeMem = 0;
    EXPECT(dd7->GetAvailableVidMem(nullptr, &total, &freeMem) == bw::dx7::kDDERR_INVALIDPARAMS);
    EXPECT(dd7->GetAvailableVidMem(&primaryCaps, &total, &freeMem) == bw::dx7::kDD_OK);
    EXPECT(total > 0 && freeMem > 0 && total >= freeMem);
    // Verify adding 4K 32-bit frame bytes never overflows signed 32-bit math (0x61D03A..0x61D05F).
    const int64_t combined = static_cast<int64_t>(total) + static_cast<int64_t>(3840 * 2160 * 4);
    EXPECT(combined < INT32_MAX);

    bw::dx7::DDSCAPS2 texCaps{};
    texCaps.dwCaps = bw::dx7::kDDSCAPS_TEXTURE;
    DWORD texTotal = 0;
    EXPECT(dd7->GetAvailableVidMem(&texCaps, &texTotal, nullptr) == bw::dx7::kDD_OK);
    EXPECT(texTotal > 0);

    // 6. SetCooperativeLevel (soa.exe observed flags: 0x80, 0x808, 0xD53).
    const HWND fakeHwnd = reinterpret_cast<HWND>(static_cast<uintptr_t>(0x00120034u));
    EXPECT(dd7->SetCooperativeLevel(fakeHwnd, 0x0000u) == bw::dx7::kDDERR_INVALIDPARAMS);
    EXPECT(dd7->SetCooperativeLevel(fakeHwnd, bw::dx7::kDDSCL_NORMAL | bw::dx7::kDDSCL_EXCLUSIVE) == bw::dx7::kDDERR_INVALIDPARAMS);
    EXPECT(dd7->SetCooperativeLevel(fakeHwnd, bw::dx7::kDDSCL_FULLSCREEN) == bw::dx7::kDDERR_INVALIDPARAMS);
    EXPECT(dd7->SetCooperativeLevel(nullptr, 0x0D53u) == bw::dx7::kDDERR_INVALIDPARAMS);

    EXPECT(dd7->SetCooperativeLevel(fakeHwnd, 0x0080u) == bw::dx7::kDD_OK);
    EXPECT(dd7->SetCooperativeLevel(fakeHwnd, 0x0808u) == bw::dx7::kDD_OK);
    EXPECT(dd7->SetCooperativeLevel(fakeHwnd, 0x0D53u) == bw::dx7::kDD_OK);

    // 7. CreateClipper, TestCooperativeLevel, RestoreAllSurfaces, FlipToGDISurface.
    bw::dx7::IDirectDrawClipper* clipper = nullptr;
    EXPECT(dd7->CreateClipper(0, &clipper, nullptr) == bw::dx7::kDD_OK);
    EXPECT(clipper != nullptr);
    if (clipper) {
        EXPECT(clipper->SetHWnd(0, fakeHwnd) == bw::dx7::kDD_OK);
        HWND got = nullptr;
        EXPECT(clipper->GetHWnd(&got) == bw::dx7::kDD_OK && got == fakeHwnd);
        EXPECT(clipper->Release() == 0);
    }

    EXPECT(dd7->TestCooperativeLevel() == bw::dx7::kDD_OK);
    EXPECT(dd7->RestoreAllSurfaces() == bw::dx7::kDD_OK);
    EXPECT(dd7->FlipToGDISurface() == bw::dx7::kDD_OK);

    EXPECT(dd7->Release() == 0);
}

// ---------------------------------------------------------------------------
// dx7_config INI Parsing & Logging
// ---------------------------------------------------------------------------

void TestDx7ConfigAndLogging() {
    // Defaults from empty text.
    const bw::dx7::Dx7Config def = bw::dx7::ParseDx7ConfigText("");
    EXPECT(def.renderer.anisotropy == 16u);
    EXPECT(def.renderer.vsync == true);
    EXPECT(def.renderer.debugLayer == false);
    EXPECT(def.shadows.enabled == true);
    EXPECT(def.shadows.resolution == 2048u);
    EXPECT(std::fabs(def.shadows.cascade0Distance - 40.0f) < 0.001f);
    EXPECT(std::fabs(def.shadows.cascade1Distance - 140.0f) < 0.001f);
    EXPECT(std::fabs(def.shadows.softness - 1.0f) < 0.001f);
    EXPECT(std::fabs(def.shadows.strength - 0.65f) < 0.001f);
    EXPECT(def.shadows.skipStockShadowRtt == true);
    EXPECT(def.terrain.microDetail == true);
    EXPECT(std::fabs(def.terrain.microDetailStrength - 0.22f) < 0.001f);
    EXPECT(std::fabs(def.terrain.microNormalStrength - 0.18f) < 0.001f);
    EXPECT(std::fabs(def.terrain.microDetailScale - 1.6f) < 0.001f);
    EXPECT(std::fabs(def.terrain.microDetailFadeStart - 35.0f) < 0.001f);
    EXPECT(std::fabs(def.terrain.microDetailFadeEnd - 95.0f) < 0.001f);

    // Custom values across [Renderer], [Shadows], [Terrain] alongside Stage 1 sections.
    const std::string iniText =
        "\xEF\xBB\xBF"
        "; Shared soa_bw.ini test\n"
        "[General]\n"
        "Enabled=1\n"
        "[Renderer]\n"
        "Anisotropy = 8 ; comment\n"
        "VSync = off\n"
        "DebugLayer = true # inline hash comment\n"
        "[Shadows]\n"
        "Enabled = no\n"
        "Resolution = 4096\n"
        "Cascade0Distance = 55.5\n"
        "Cascade1Distance = 180.25\n"
        "Softness = 1.5\n"
        "Strength = 0.8\n"
        "SkipStockShadowRtt = 0\n"
        "[Terrain]\n"
        "MicroDetail = false\n"
        "MicroDetailStrength = 0.35\n"
        "MicroNormalStrength = 0.25\n"
        "MicroDetailScale = 2.4\n"
        "MicroDetailFadeStart = 45.0\n"
        "MicroDetailFadeEnd = 120.0\n";

    const bw::dx7::Dx7Config custom = bw::dx7::ParseDx7ConfigText(iniText);
    EXPECT(custom.renderer.anisotropy == 8u);
    EXPECT(custom.renderer.vsync == false);
    EXPECT(custom.renderer.debugLayer == true);
    EXPECT(custom.shadows.enabled == false);
    EXPECT(custom.shadows.resolution == 4096u);
    EXPECT(std::fabs(custom.shadows.cascade0Distance - 55.5f) < 0.001f);
    EXPECT(std::fabs(custom.shadows.cascade1Distance - 180.25f) < 0.001f);
    EXPECT(std::fabs(custom.shadows.softness - 1.5f) < 0.001f);
    EXPECT(std::fabs(custom.shadows.strength - 0.8f) < 0.001f);
    EXPECT(custom.shadows.skipStockShadowRtt == false);
    EXPECT(custom.terrain.microDetail == false);
    EXPECT(std::fabs(custom.terrain.microDetailStrength - 0.35f) < 0.001f);
    EXPECT(std::fabs(custom.terrain.microNormalStrength - 0.25f) < 0.001f);
    EXPECT(std::fabs(custom.terrain.microDetailScale - 2.4f) < 0.001f);
    EXPECT(std::fabs(custom.terrain.microDetailFadeStart - 45.0f) < 0.001f);
    EXPECT(std::fabs(custom.terrain.microDetailFadeEnd - 120.0f) < 0.001f);

    // Out-of-range clamping, snapping, and invalid token resilience.
    const std::string badText =
        "[Renderer]\n"
        "Anisotropy=12\n"
        "VSync=maybe\n"
        "[Shadows]\n"
        "Resolution=512\n"
        "Cascade0Distance=80.0\n"
        "Cascade1Distance=30.0\n"
        "Softness=nan\n"
        "Strength=9.9\n"
        "[Terrain]\n"
        "MicroDetailStrength=-5.0\n"
        "MicroDetailScale=inf\n"
        "MicroDetailFadeStart=100.0\n"
        "MicroDetailFadeEnd=50.0\n";

    const bw::dx7::Dx7Config clamped = bw::dx7::ParseDx7ConfigText(badText);
    EXPECT(clamped.renderer.anisotropy == 16u);
    EXPECT(clamped.renderer.vsync == true);
    EXPECT(clamped.shadows.resolution == 1024u);
    EXPECT(std::fabs(clamped.shadows.cascade0Distance - 80.0f) < 0.001f);
    EXPECT(clamped.shadows.cascade1Distance >= clamped.shadows.cascade0Distance + 10.0f);
    EXPECT(std::fabs(clamped.shadows.softness - 1.0f) < 0.001f);
    EXPECT(std::fabs(clamped.shadows.strength - 1.0f) < 0.001f);
    EXPECT(std::fabs(clamped.terrain.microDetailStrength - 0.0f) < 0.001f);
    EXPECT(std::fabs(clamped.terrain.microDetailScale - 1.6f) < 0.001f);
    EXPECT(clamped.terrain.microDetailFadeEnd >= clamped.terrain.microDetailFadeStart + 1.0f);

    // Missing INI must return defaults without creating a partial file.
    const auto tempDir = MakeUniqueTempDir(L"config");
    const auto missingIni = tempDir / L"soa_bw.ini";
    const bw::dx7::Dx7Config missingCfg = bw::dx7::LoadDx7Config(missingIni.wstring());
    EXPECT(missingCfg.renderer.anisotropy == 16u);
    EXPECT(!std::filesystem::exists(missingIni));

    // Existing INI on disk + log output without em dashes.
    {
        std::ofstream ofs(missingIni, std::ios::binary);
        ofs << iniText;
    }
    const bw::dx7::Dx7Config diskCfg = bw::dx7::LoadDx7Config(missingIni.wstring());
    EXPECT(diskCfg.renderer.anisotropy == 8u);
    EXPECT(diskCfg.shadows.resolution == 4096u);

    const auto logPath = tempDir / L"soa_bw_dx7.log";
    bw::Logger::Init(logPath.wstring());
    bw::dx7::LogDx7ConfigSummary(diskCfg);
    bw::Logger::Shutdown();

    const std::string logContent = ReadTextFile(logPath);
    EXPECT(logContent.find("DX7 config:") != std::string::npos);
    EXPECT(logContent.find("Anisotropy=8") != std::string::npos);
    EXPECT(logContent.find("Res=4096") != std::string::npos);
    EXPECT(!ContainsEmDash(logContent));
    EXPECT(!ContainsEmDash(bw::dx7::FormatDx7ConfigSummary(diskCfg)));

    std::error_code ec;
    std::filesystem::remove_all(tempDir, ec);
}

// ---------------------------------------------------------------------------
// Dynamic ddraw.dll Export Verification (undecorated WINAPI exports)
// ---------------------------------------------------------------------------

void TestDdrawDllExports() {
    const std::wstring exeDir = bw::dx7::ResolveDx7BaseDirectory(nullptr);
    const std::filesystem::path dllPath = std::filesystem::path(exeDir) / L"ddraw.dll";
    EXPECT(std::filesystem::exists(dllPath));
    if (!std::filesystem::exists(dllPath)) return;

    HMODULE mod = LoadLibraryW(dllPath.c_str());
    EXPECT(mod != nullptr);
    if (!mod) return;

    // Inspect PE export directory to verify exact undecorated names.
    const auto base = reinterpret_cast<uintptr_t>(mod);
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS32*>(base + dos->e_lfanew);
    const auto& expDir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT];
    EXPECT(expDir.VirtualAddress != 0);

    bool foundCreate = false;
    bool foundCreateEx = false;
    bool foundEnumExA = false;
    if (expDir.VirtualAddress != 0) {
        const auto* exports = reinterpret_cast<const IMAGE_EXPORT_DIRECTORY*>(base + expDir.VirtualAddress);
        const auto* nameRvas = reinterpret_cast<const DWORD*>(base + exports->AddressOfNames);
        for (DWORD i = 0; i < exports->NumberOfNames; ++i) {
            const char* name = reinterpret_cast<const char*>(base + nameRvas[i]);
            if (std::strcmp(name, "DirectDrawCreate") == 0) foundCreate = true;
            if (std::strcmp(name, "DirectDrawCreateEx") == 0) foundCreateEx = true;
            if (std::strcmp(name, "DirectDrawEnumerateExA") == 0) foundEnumExA = true;
        }
    }
    EXPECT(foundCreate);
    EXPECT(foundCreateEx);
    EXPECT(foundEnumExA);

    using DirectDrawCreateFn = HRESULT(WINAPI*)(GUID*, bw::dx7::IDirectDraw**, IUnknown*);
    using DirectDrawCreateExFn = HRESULT(WINAPI*)(GUID*, LPVOID*, REFIID, IUnknown*);
    using DirectDrawEnumExAFn = HRESULT(WINAPI*)(bw::dx7::LPDDENUMCALLBACKEXA, LPVOID, DWORD);

    const auto pCreate = reinterpret_cast<DirectDrawCreateFn>(GetProcAddress(mod, "DirectDrawCreate"));
    const auto pCreateEx = reinterpret_cast<DirectDrawCreateExFn>(GetProcAddress(mod, "DirectDrawCreateEx"));
    const auto pEnumExA = reinterpret_cast<DirectDrawEnumExAFn>(GetProcAddress(mod, "DirectDrawEnumerateExA"));
    EXPECT(pCreate != nullptr);
    EXPECT(pCreateEx != nullptr);
    EXPECT(pEnumExA != nullptr);

    if (pEnumExA && pCreate && pCreateEx) {
        EnumDeviceCapture cap{};
        EXPECT(pEnumExA(&CaptureDeviceCallback, &cap, 7) == bw::dx7::kDD_OK);
        EXPECT(cap.count >= 1);

        bw::dx7::IDirectDraw* dd1 = nullptr;
        EXPECT(pCreate(nullptr, &dd1, nullptr) == bw::dx7::kDD_OK);
        if (dd1) dd1->Release();

        bw::dx7::IDirectDraw7* dd7 = nullptr;
        EXPECT(pCreateEx(nullptr, reinterpret_cast<void**>(&dd7), bw::dx7::kIID_IDirectDraw7, nullptr) == bw::dx7::kDD_OK);
        if (dd7) dd7->Release();
    }

    FreeLibrary(mod);

    // Verify soa_bw_dx7.log created by ddraw.dll contains no em dashes, then clean up test log artifact.
    const std::filesystem::path dx7Log = std::filesystem::path(exeDir) / L"soa_bw_dx7.log";
    if (std::filesystem::exists(dx7Log)) {
        const std::string logText = ReadTextFile(dx7Log);
        EXPECT(!logText.empty());
        EXPECT(!ContainsEmDash(logText));
        std::error_code ec;
        std::filesystem::remove(dx7Log, ec);
    }
}

} // namespace

int main() {
    TestComVtableLayouts();
    TestDirectXVersionCheckSequence();
    TestDirectDrawEnumerateExA();
    TestDirectDraw7Methods();
    TestDx7ConfigAndLogging();
    TestDdrawDllExports();

    if (g_failures != 0) {
        std::fprintf(stderr, "bw_dx7_tests FAILED with %d failure(s)\n", g_failures);
        return 1;
    }
    std::printf("bw_dx7_tests PASSED\n");
    return 0;
}
